/* Crash-Proof Store: a small key-value database that confirms a write only
 * after it is on disk. See docs/durability.md for the exact promises. */
#ifndef CRASHPROOF_H
#define CRASHPROOF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CP_OK = 0,
    CP_NOTFOUND = 1,
    CP_ERR_IO = -1,   /* a system call failed */
    CP_CORRUPT = -2,  /* a checksum, order or format rule is broken */
    CP_READONLY = -3, /* an earlier sync failed; reopen to write again */
    CP_LOCKED = -4,   /* another handle has this folder open */
    CP_NOSPACE = -5,  /* disk full; nothing was confirmed */
    CP_INVALID = -6,  /* bad argument */
};

#define CP_MAX_KEY 65535u
#define CP_MAX_VALUE (64u << 20)
#define CP_MAX_BATCH 65535u

typedef struct {
    const void *data;
    size_t len;
} slice;

/* Owned by the caller; release with buf_free. */
typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} buf;

typedef struct db db_t;

/* Zero in any field means the default. */
typedef struct {
    size_t memtable_bytes; /* flush after this much data; default 4 MB */
    int l0_trigger;        /* merge after this many flushed files; default 4 */
    size_t file_bytes;     /* split merged files at this size; default 4 MB */
    bool no_group_commit;  /* one sync per writer, for comparison */
    bool inline_work;      /* flush and merge in the calling thread */
    bool unsafe_no_sync;   /* benchmarks only: skips the log sync */
} db_opts;

typedef struct {
    bool is_delete;
    slice key;
    slice val;
} op;

/* Return non-zero to stop the scan. */
typedef int (*scan_cb)(slice key, slice val, void *arg);

int db_open(db_t **out, const char *dir, const db_opts *o);
int db_put(db_t *, slice key, slice val); /* returns after the write is durable */
int db_get(db_t *, slice key, buf *out);  /* CP_NOTFOUND if absent */
int db_delete(db_t *, slice key);
int db_batch(db_t *, const op *ops, size_t n); /* all or nothing */
/* Keys in [from, to) as of the call. An empty `to` means no upper limit. */
int db_scan(db_t *, slice from, slice to, scan_cb, void *arg);
int db_close(db_t *);

/* Verify every checksum without changing anything. Counts may be NULL. */
int db_check(const char *dir, uint64_t *n_files, uint64_t *n_records);

const char *db_strerror(int code);
void buf_free(buf *);

#ifdef __cplusplus
}
#endif
#endif
