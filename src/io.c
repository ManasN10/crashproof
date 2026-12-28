#include "io.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef CP_HOOKS
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "sync.h"

static io_shared local_shared;
static io_shared *shared = &local_shared;
static uint64_t crash_at, crash_rename; /* the nth call, or the nth rename */
static int dirlog_fd = -1;
static const char *grave_dir;
static _Atomic uint64_t next_id = 1;

static struct {
    _Atomic int kind, nth, err, repeat;
} failure;

void io_hooks_init(io_shared *s) {
    if (s) shared = s;
    const char *e = getenv("CP_CRASH_AT");
    crash_at = e ? strtoull(e, NULL, 10) : 0;
    e = getenv("CP_CRASH_RENAME");
    crash_rename = e ? strtoull(e, NULL, 10) : 0;
    grave_dir = getenv("CP_GRAVE");
    e = getenv("CP_DIRLOG");
    if (e) dirlog_fd = open(e, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (e && dirlog_fd < 0) abort();
}

void io_fail(enum io_kind kind, int nth, int err, int repeat) {
    failure.kind = (int)kind;
    failure.err = err;
    failure.repeat = repeat;
    failure.nth = nth;
}

static int should_fail(enum io_kind kind) {
    if (failure.nth <= 0 || failure.kind != (int)kind) return 0;
    if (atomic_fetch_sub(&failure.nth, 1) != 1) return 0;
    if (failure.repeat) failure.nth = 1;
    return failure.err;
}

#define AFTER_RENAME 14

static void crash_point(uint64_t what) {
    uint64_t h = atomic_load(&shared->trace);
    atomic_store(&shared->trace, (h ^ what) * 0x100000001b3ull + 0x9e37);
    sched_yield_point();
    static _Atomic uint64_t renames;
    uint64_t n = atomic_fetch_add(&shared->points, 1) + 1;
    if (n == crash_at) kill(getpid(), SIGKILL);
    if (what == AFTER_RENAME && atomic_fetch_add(&renames, 1) + 1 == crash_rename)
        kill(getpid(), SIGKILL);
}

/* The directory log records names being made, moved and removed, and when a
 * directory sync covered them. After a simulated power cut the driver uses it
 * to take back changes that no sync covered. "B" lines go before the call and
 * "E" lines after it, so a kill in between is visible. */
static uint64_t dirlog_begin(char kind, const char *a, const char *b) {
    if (dirlog_fd < 0) return 0;
    uint64_t id = atomic_fetch_add(&next_id, 1);
    char line[PATH_MAX];
    int n = snprintf(line, sizeof line, "B %d.%llu %c %s %s\n", (int)getpid(),
                     (unsigned long long)id, kind, a, b ? b : "-");
    if (write(dirlog_fd, line, (size_t)n) != n) abort();
    return id;
}

static void dirlog_end(uint64_t id) {
    if (dirlog_fd < 0) return;
    char line[64];
    int n = snprintf(line, sizeof line, "E %d.%llu\n", (int)getpid(), (unsigned long long)id);
    if (write(dirlog_fd, line, (size_t)n) != n) abort();
}

/* Keep a second name for each new file, outside the database folder, so its
 * contents can be put back if a removal is taken back. */
static void keep_in_grave(uint64_t id, const char *name) {
    if (dirlog_fd < 0 || !grave_dir) return;
    char from[PATH_MAX], to[PATH_MAX];
    snprintf(from, sizeof from, "%s/../db/%s", grave_dir, name);
    snprintf(to, sizeof to, "%s/%d.%llu", grave_dir, (int)getpid(), (unsigned long long)id);
    if (link(from, to) != 0) abort();
}
#else
#define AFTER_RENAME 14
#define should_fail(kind) 0
#define crash_point(what) ((void)0)
#define dirlog_begin(k, a, b) 0
#define dirlog_end(id) ((void)(id))
#define keep_in_grave(id, name) ((void)0)
#endif

static int join(char out[PATH_MAX], const char *dir, const char *name) {
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return n < 0 || n >= PATH_MAX ? -ENAMETOOLONG : 0;
}

int io_create(const char *dir, const char *name, int *fd) {
    char path[PATH_MAX];
    int rc = join(path, dir, name);
    if (rc) return rc;
    if ((rc = should_fail(IO_CREATE))) return -rc;
    crash_point(1);
    for (;;) {
        uint64_t id = dirlog_begin('C', name, NULL);
        *fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (*fd >= 0) {
            keep_in_grave(id, name);
            dirlog_end(id);
            break;
        }
        if (errno != EEXIST) return -errno;
        if ((rc = io_unlink(dir, name))) return rc;
    }
    crash_point(2);
    return 0;
}

int io_open_read(const char *dir, const char *name, int *fd, uint64_t *size) {
    char path[PATH_MAX];
    int rc = join(path, dir, name);
    if (rc) return rc;
    *fd = open(path, O_RDONLY | O_CLOEXEC);
    if (*fd < 0) return -errno;
    struct stat st;
    if (fstat(*fd, &st) != 0) {
        rc = -errno;
        close(*fd);
        return rc;
    }
    *size = (uint64_t)st.st_size;
    return 0;
}

int io_close(int fd) { return close(fd) == 0 ? 0 : -errno; }

int io_write_at(int fd, const void *p, size_t n, uint64_t off) {
    crash_point(3 + n * 16);
    const uint8_t *b = p;
    int fail = should_fail(IO_WRITE);
    if (fail) n /= 2;
    while (n > 0) {
        ssize_t w = pwrite(fd, b, n, (off_t)off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (w == 0) return -EIO;
        b += w;
        off += (uint64_t)w;
        n -= (size_t)w;
    }
    crash_point(4);
    return -fail;
}

int io_read_at(int fd, void *p, size_t n, uint64_t off) {
    uint8_t *b = p;
    while (n > 0) {
        ssize_t r = pread(fd, b, n, (off_t)off);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (r == 0) return -EIO;
        b += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return 0;
}

int io_truncate(int fd, uint64_t len) {
    crash_point(5);
    int fail = should_fail(IO_TRUNCATE);
    if (fail) return -fail;
    if (ftruncate(fd, (off_t)len) != 0) return -errno;
    crash_point(6);
    return 0;
}

/* A failed sync is never retried here or by any caller: the kernel may have
 * dropped the pages, so a second call can succeed without the data. */
int io_sync_data(int fd, enum io_site site) {
    crash_point(7 + 16 * (uint64_t)site);
    int fail = should_fail(IO_SYNC);
    if (fail) return -fail;
    if (site != CP_MUTANT && fdatasync(fd) != 0) return -errno;
    crash_point(8);
    return 0;
}

int io_sync_file(int fd, enum io_site site) {
    crash_point(9 + 16 * (uint64_t)site);
    int fail = should_fail(IO_SYNC);
    if (fail) return -fail;
    if (site != CP_MUTANT && fsync(fd) != 0) return -errno;
    crash_point(10);
    return 0;
}

static int sync_folder(const char *path, enum io_site site) {
    crash_point(11 + 16 * (uint64_t)site);
    int fail = should_fail(IO_SYNC);
    if (fail) return -fail;
    if (site != CP_MUTANT) {
        int rc = 0;
        int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return -errno;
        uint64_t id = dirlog_begin(site == SITE_PARENT_DIR ? 'P' : 'D', ".", NULL);
        if (fsync(fd) != 0) rc = -errno;
        close(fd);
        if (rc) return rc;
        dirlog_end(id);
    }
    crash_point(12);
    return 0;
}

int io_sync_dir(const char *dir, enum io_site site) { return sync_folder(dir, site); }

int io_sync_parent(const char *dir, enum io_site site) {
    char path[PATH_MAX];
    int rc = join(path, dir, "..");
    return rc ? rc : sync_folder(path, site);
}

int io_rename(const char *dir, const char *from, const char *to) {
    char a[PATH_MAX], b[PATH_MAX];
    int rc = join(a, dir, from);
    if (!rc) rc = join(b, dir, to);
    if (rc) return rc;
    crash_point(13);
    if ((rc = should_fail(IO_RENAME))) return -rc;
    uint64_t id = dirlog_begin('R', from, to);
    if (rename(a, b) != 0) return -errno;
    dirlog_end(id);
    crash_point(AFTER_RENAME);
    return 0;
}

int io_unlink(const char *dir, const char *name) {
    char path[PATH_MAX];
    int rc = join(path, dir, name);
    if (rc) return rc;
    crash_point(15);
    uint64_t id = dirlog_begin('U', name, NULL);
    if (unlink(path) != 0) return -errno;
    dirlog_end(id);
    crash_point(16);
    return 0;
}

int io_mkdir(const char *dir) {
    crash_point(17);
    uint64_t id = dirlog_begin('M', ".", NULL);
    if (mkdir(dir, 0755) != 0) return errno == EEXIST ? 0 : -errno;
    dirlog_end(id);
    crash_point(18);
    return 0;
}

int io_lock(const char *dir, const char *name, int *fd) {
    char path[PATH_MAX];
    int rc = join(path, dir, name);
    if (rc) return rc;
    *fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (*fd < 0) return -errno;
    if (flock(*fd, LOCK_EX | LOCK_NB) != 0) {
        rc = -errno;
        close(*fd);
        return rc;
    }
    return 0;
}

int io_list(const char *dir, int (*cb)(const char *name, void *arg), void *arg) {
    DIR *d = opendir(dir);
    if (!d) return -errno;
    int rc = 0;
    struct dirent *e;
    errno = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        rc = cb(e->d_name, arg);
        errno = 0;
    }
    if (rc == 0 && errno) rc = -errno;
    closedir(d);
    return rc;
}
