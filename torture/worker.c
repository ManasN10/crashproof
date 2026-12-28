/* The process that gets killed. It runs a plan against the store and records,
 * in shared memory or on a virtual serial port, when each write was sent and
 * when it was confirmed.
 *
 *   worker run  DIR PLAN STATE [options]   run the plan
 *   worker dump DIR OUT STATE [options]    open, read everything back, write OUT
 *
 * Plan (little endian):  u32 n_threads | u32 n_txns | txns...
 *   txn: u8 thread | u16 n_ops | ops...      op: u8 delete | u16 klen | u32 vlen | key | value
 * State: header below, then {u64 sent, u64 confirmed} per txn. Times are
 * tickets from one shared counter, so any two can be ordered. */
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "crashproof.h"
#include "io.h"
#include "sync.h"

typedef struct {
    _Atomic uint64_t points, trace; /* same layout as io_shared */
    _Atomic uint64_t ticket;
    _Atomic uint64_t opened;
    struct {
        _Atomic uint64_t sent, confirmed;
    } txn[];
} state;

typedef struct {
    uint8_t thread;
    uint32_t n;
    op *ops;
} txn;

static state *st;
static txn *txns;
static uint32_t n_txns, n_threads;
static db_t *db;
static int port = -1;
static pthread_mutex_t port_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int failed;

static void die(const char *what) {
    perror(what);
    exit(20);
}

/* On the port, position in the stream is the ticket. */
static void note(uint32_t i, char what) {
    if (port >= 0) {
        char line[32];
        int n = snprintf(line, sizeof line, "%c%u\n", what, i);
        pthread_mutex_lock(&port_mu);
        if (write(port, line, (size_t)n) != n) die("port");
        pthread_mutex_unlock(&port_mu);
        return;
    }
    uint64_t t = atomic_fetch_add(&st->ticket, 1) + 1;
    if (what == 'S') st->txn[i].sent = t;
    else st->txn[i].confirmed = t;
}

static void *run_thread(void *arg) {
    uint32_t me = (uint32_t)(uintptr_t)arg;
    for (uint32_t i = 0; i < n_txns && !failed; i++) {
        if (txns[i].thread != me) continue;
        note(i, 'S');
        int rc = db_batch(db, txns[i].ops, txns[i].n);
        if (rc) {
            fprintf(stderr, "txn %u: %s\n", i, db_strerror(rc));
            failed = 1;
            break;
        }
        note(i, 'C');
    }
    return NULL;
}

static uint8_t *read_all(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    struct stat s;
    if (fd < 0 || fstat(fd, &s)) die(path);
    uint8_t *p = malloc((size_t)s.st_size + 1);
    for (*len = 0; *len < (size_t)s.st_size;) {
        ssize_t r = read(fd, p + *len, (size_t)s.st_size - *len);
        if (r <= 0) die(path);
        *len += (size_t)r;
    }
    close(fd);
    return p;
}

static void load_plan(const char *path) {
    size_t len;
    uint8_t *p = read_all(path, &len);
#define TAKE(v) (memcpy(&(v), p, sizeof(v)), p += sizeof(v))
    TAKE(n_threads);
    TAKE(n_txns);
    txns = calloc(n_txns, sizeof *txns);
    for (uint32_t i = 0; i < n_txns; i++) {
        uint16_t n;
        TAKE(txns[i].thread);
        TAKE(n);
        txns[i].n = n;
        txns[i].ops = calloc(n, sizeof(op));
        for (uint16_t j = 0; j < n; j++) {
            uint8_t del;
            uint16_t klen;
            uint32_t vlen;
            TAKE(del);
            TAKE(klen);
            TAKE(vlen);
            txns[i].ops[j] = (op){del, {p, klen}, {p + klen, vlen}};
            p += klen + vlen;
        }
    }
}

typedef struct {
    FILE *f;
    int check_get;
} dump_arg;

static int dump_one(slice k, slice v, void *arg) {
    dump_arg *a = arg;
    uint32_t h[2] = {(uint32_t)k.len, (uint32_t)v.len};
    fwrite(h, sizeof h, 1, a->f);
    fwrite(k.data, 1, k.len, a->f);
    fwrite(v.data, 1, v.len, a->f);
    if (a->check_get) {
        buf b = {0};
        int rc = db_get(db, k, &b);
        if (rc || b.len != v.len || (v.len && memcmp(b.data, v.data, v.len))) {
            fprintf(stderr, "get and scan disagree: %s\n", db_strerror(rc));
            exit(21);
        }
        buf_free(&b);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 5) return 2;
    db_opts o = {0};
    uint64_t sched = 0;
    for (int i = 5; i < argc; i++) {
        if (!strcmp(argv[i], "--mem")) o.memtable_bytes = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--file")) o.file_bytes = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--l0")) o.l0_trigger = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--inline")) o.inline_work = true;
        else if (!strcmp(argv[i], "--no-group")) o.no_group_commit = true;
        else if (!strcmp(argv[i], "--sched")) sched = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--port")) port = open(argv[++i], O_WRONLY);
        else return 2;
    }
    bool run = !strcmp(argv[1], "run");
    if (run) load_plan(argv[3]);
    if (port < 0) {
        int fd = open(argv[4], O_RDWR | O_CREAT, 0644);
        size_t size = sizeof(state) + (run ? n_txns : 0) * sizeof st->txn[0];
        struct stat s;
        if (fd < 0 || fstat(fd, &s)) die(argv[4]);
        if ((size_t)s.st_size < size && ftruncate(fd, (off_t)size)) die(argv[4]);
        st = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (st == MAP_FAILED) die("mmap");
    }
#ifdef CP_HOOKS
    io_hooks_init(st ? (io_shared *)st : NULL);
    if (sched) sched_on(sched);
#else
    if (sched) return 2;
#endif
    int rc = db_open(&db, argv[2], &o);
    if (rc) {
        fprintf(stderr, "open: %s\n", db_strerror(rc));
        return rc == CP_CORRUPT ? 10 : 11;
    }
    if (st) st->opened = 1;
    if (run) {
        cp_thread t[256];
        for (uint32_t i = 0; i < n_threads; i++)
            if (cp_thread_start(&t[i], run_thread, (void *)(uintptr_t)i)) die("thread");
        for (uint32_t i = 0; i < n_threads; i++) cp_thread_join(t[i]);
        if (failed) _exit(12);
    } else {
        dump_arg a = {fopen(argv[3], "wb"), 0};
#ifndef TOYLOG
        a.check_get = 1;
#endif
        if (!a.f) die(argv[3]);
        rc = db_scan(db, (slice){"", 0}, (slice){"", 0}, dump_one, &a);
        if (rc || fclose(a.f)) {
            fprintf(stderr, "scan: %s\n", db_strerror(rc));
            return 13;
        }
    }
    rc = db_close(db);
    return rc ? 14 : 0;
}
