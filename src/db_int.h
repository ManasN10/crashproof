#ifndef CP_DB_INT_H
#define CP_DB_INT_H

#include "manifest.h"
#include "sync.h"
#include "wal.h"

#define LOCK_NAME "LOCK"
#define L0_STALL 12

/* An unchanging view of the live files, shared by readers and replaced whole.
 * Level 0 comes first, newest first; then level 1, sorted and not overlapping. */
typedef struct {
    _Atomic int refs;
    size_t n, n0;
    sst *files[];
} version;

typedef struct writer {
    const op *ops;
    size_t n, bytes;
    int status;
    bool done;
    cp_cond cv;
    struct writer *next;
} writer;

struct db {
    char *dir;
    db_opts opt;
    int lock_fd;

    /* mu guards everything below except where noted. */
    cp_mutex mu;
    cp_cond work, idle; /* for the background thread, and for those waiting on it */
    cp_thread thread;
    bool has_thread, closing;
    int read_only;  /* set once a sync fails, never cleared */
    int work_error; /* the last background failure that may pass, such as a full disk */

    memtable *mem, *imm;  /* imm is full and waiting to be written out */
    uint64_t imm_log_end; /* logs below this number are covered once imm is on disk */
    uint64_t imm_next_seq;
    version *ver;
    uint64_t next_file, flushed_seq, log_floor;

    writer *head, *tail;
    /* Only the writer at the head of the queue touches these. */
    int wal_fd;
    uint64_t wal_number, wal_end, next_seq;
    buf wal_buf;
    _Atomic uint64_t visible_seq; /* readers see entries up to this one */
};

void wal_name(char out[32], uint64_t number);
/* Creates a log and makes its name durable. Needs mu or sole ownership. */
int new_log(db_t *db);
void go_read_only(db_t *db);

version *version_new(size_t n);
void version_unref(version *);

/* Do one flush or merge if one is due. Called and returns with mu held. */
bool work_due(const db_t *db);
int do_work(db_t *db);
void *work_thread(void *arg);

/* Writes a memtable to a new level 0 file and makes its name durable. */
int write_memtable(db_t *db, memtable *m, uint64_t number, sst **out);
int save_manifest(db_t *db, const version *v, uint64_t next_seq, uint64_t log_floor);
void delete_logs_below(db_t *db, uint64_t floor);

int recover(db_t *db);

#endif
