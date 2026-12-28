/* Every system call that touches the disk goes through this file, which is
 * what makes crash points, removed-sync builds and injected errors possible.
 * Functions return 0 or a negative errno unless noted. */
#ifndef CP_IO_H
#define CP_IO_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* One id per place that needs a sync. Building with -DCP_MUTANT=<id> removes
 * exactly that one, and the torture run must then find a loss. */
enum io_site {
    SITE_WAL_DATA = 1,
    SITE_WAL_DIR = 2,
    SITE_SST_DATA = 3,
    SITE_SST_DIR = 4,
    SITE_MANIFEST_DATA = 5,
    SITE_MANIFEST_DIR = 6,
    SITE_PARENT_DIR = 7,
};

/* Logic mutants: not removed syncs, but classic durability mistakes. */
#define MUTANT_ACK_EARLY 101    /* confirm before the log is synced */
#define MUTANT_DELETE_EARLY 102 /* delete the old log before the manifest */
#define MUTANT_BATCH_SPLIT 103  /* log a batch as separate records */
#define MUTANT_NO_CRC 104       /* accept log records without checking them */

#ifndef CP_MUTANT
#define CP_MUTANT 0
#endif

int io_create(const char *dir, const char *name, int *fd);
int io_open_read(const char *dir, const char *name, int *fd, uint64_t *size);
int io_close(int fd);
int io_write_at(int fd, const void *p, size_t n, uint64_t off);
/* Fails with -EIO if fewer than n bytes are there. */
int io_read_at(int fd, void *p, size_t n, uint64_t off);
int io_truncate(int fd, uint64_t len);
int io_sync_data(int fd, enum io_site site); /* fdatasync */
int io_sync_file(int fd, enum io_site site); /* fsync */
int io_sync_dir(const char *dir, enum io_site site);
int io_sync_parent(const char *dir, enum io_site site);
int io_rename(const char *dir, const char *from, const char *to);
int io_unlink(const char *dir, const char *name);
int io_mkdir(const char *dir); /* 0 if it already exists */
int io_lock(const char *dir, const char *name, int *fd);
int io_list(const char *dir, int (*cb)(const char *name, void *arg), void *arg);

#ifdef CP_HOOKS
/* Shared with the torture driver, so it outlives a killed process. */
typedef struct {
    _Atomic uint64_t points; /* crash points passed so far */
    _Atomic uint64_t trace;  /* running hash of the calls made */
} io_shared;

/* Reads CP_CRASH_AT, CP_DIRLOG and CP_GRAVE from the environment. */
void io_hooks_init(io_shared *shared);

enum io_kind { IO_WRITE = 1, IO_SYNC, IO_RENAME, IO_CREATE, IO_TRUNCATE };
/* Make the nth call of this kind from now fail. A failing write first writes
 * half of its bytes, as a full disk can. nth = 0 turns it off. */
void io_fail(enum io_kind kind, int nth, int err, int repeat);
#endif
#endif
