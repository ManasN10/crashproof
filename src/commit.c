/* Group commit. Writers queue up; the first one writes the log for as many as
 * it can, syncs once, and wakes the rest. Nothing is confirmed, or visible to
 * readers, before that sync returns. */
#include <errno.h>

#include "db_int.h"
#include "io.h"

#define GROUP_BYTES (1u << 20)

/* Called with mu held, as the head of the queue. */
static int make_room(db_t *db) {
    for (;;) {
        if (db->read_only) return CP_READONLY;
        if (mem_bytes(db->mem) < db->opt.memtable_bytes) return CP_OK;
        if (db->imm || db->ver->n0 >= L0_STALL) {
            if (db->opt.inline_work) {
                int rc = do_work(db);
                if (rc) return rc;
                continue;
            }
            if (db->work_error) {
                int rc = db->work_error;
                db->work_error = 0; /* let the background thread try again */
                cp_signal(&db->work);
                return rc;
            }
            cp_wait(&db->idle, &db->mu);
            continue;
        }
        int old_fd = db->wal_fd;
        int rc = new_log(db);
        if (rc) return rc;
        io_close(old_fd);
        db->imm = db->mem;
        db->imm_log_end = db->wal_number;
        db->imm_next_seq = db->next_seq;
        db->mem = mem_new();
        if (db->opt.inline_work) {
            while (work_due(db)) {
                rc = do_work(db);
                if (rc) break; /* the data is safe in the log; writes may go on */
            }
        } else {
            cp_signal(&db->work);
        }
    }
}

static void insert(db_t *db, const op *ops, size_t n, uint64_t seq) {
    for (size_t i = 0; i < n; i++) {
        entry e = {ops[i].key, ops[i].val, seq + i, ops[i].is_delete ? REC_DELETE : REC_PUT};
        if (ops[i].is_delete) e.val = (slice){NULL, 0};
        mem_add(db->mem, &e);
    }
}

static int append(db_t *db) {
    int rc = io_write_at(db->wal_fd, db->wal_buf.data, db->wal_buf.len, db->wal_end);
    if (rc) {
        /* Remove the partial record. If that fails, later records could end up
         * behind garbage, so no more writes are allowed. */
        if (io_truncate(db->wal_fd, db->wal_end)) return CP_READONLY;
        return cp_error(rc);
    }
    if (db->opt.unsafe_no_sync) return CP_OK;
#if CP_MUTANT == MUTANT_ACK_EARLY
    return CP_OK;
#endif
    return io_sync_data(db->wal_fd, SITE_WAL_DATA) ? CP_READONLY : CP_OK;
}

static int commit(db_t *db, writer *w) {
    cp_lock(&db->mu);
    if (db->tail) db->tail->next = w;
    else db->head = w;
    db->tail = w;
    while (!w->done && db->head != w) cp_wait(&w->cv, &db->mu);
    if (w->done) {
        cp_unlock(&db->mu);
        return w->status;
    }

    int rc = make_room(db);
    writer *last = w;
    if (!rc) {
        uint64_t seq = db->next_seq;
        size_t bytes = 0;
        db->wal_buf.len = 0;
        for (writer *x = w; x; x = x->next) {
            if (x != w && (db->opt.no_group_commit || bytes + x->bytes > GROUP_BYTES)) break;
            wal_encode(&db->wal_buf, seq, x->ops, x->n, x == w);
            bytes += x->bytes;
            seq += x->n;
            last = x;
        }
        cp_unlock(&db->mu);
        rc = append(db);
        if (!rc) {
            uint64_t s = db->next_seq;
            for (writer *x = w;; x = x->next) {
                insert(db, x->ops, x->n, s);
                s += x->n;
                if (x == last) break;
            }
            db->wal_end += db->wal_buf.len;
        }
        cp_lock(&db->mu);
        if (!rc) {
            db->next_seq = seq;
            db->visible_seq = seq - 1;
        } else if (rc == CP_READONLY) {
            go_read_only(db);
            rc = CP_ERR_IO; /* this write failed; later ones are refused */
        }
    }
    for (writer *x = w;; x = db->head) {
        db->head = x->next;
        if (x != w) {
            x->status = rc;
            x->done = true;
            cp_signal(&x->cv);
        }
        if (x == last) break;
    }
    if (db->head) cp_signal(&db->head->cv);
    else db->tail = NULL;
    cp_unlock(&db->mu);
    return rc;
}

int db_batch(db_t *db, const op *ops, size_t n) {
    if (!db || !ops || n == 0 || n > CP_MAX_BATCH) return CP_INVALID;
    size_t bytes = 0;
    for (size_t i = 0; i < n; i++) {
        size_t vlen = ops[i].is_delete ? 0 : ops[i].val.len;
        if (!ops[i].key.len || ops[i].key.len > CP_MAX_KEY || vlen > CP_MAX_VALUE)
            return CP_INVALID;
        bytes += ops[i].key.len + vlen + 9;
    }
    if (bytes > UINT32_MAX / 2) return CP_INVALID;
    writer w = {.ops = ops, .n = n, .bytes = bytes};
    cp_cond_init(&w.cv);
    int rc = commit(db, &w);
    cp_cond_destroy(&w.cv);
    return rc;
}

int db_put(db_t *db, slice key, slice val) {
    op o = {false, key, val};
    return db_batch(db, &o, 1);
}

int db_delete(db_t *db, slice key) {
    op o = {true, key, {NULL, 0}};
    return db_batch(db, &o, 1);
}
