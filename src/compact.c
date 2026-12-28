/* Background work: writing a full memtable to a file, and merging files.
 *
 * The order is what keeps data safe. New files and their names are synced
 * first, then the manifest that lists them, and only then is anything deleted. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "db_int.h"
#include "io.h"

version *version_new(size_t n) {
    version *v = xcalloc(1, sizeof *v + n * sizeof v->files[0]);
    v->refs = 1;
    return v;
}

void version_unref(version *v) {
    if (!v || atomic_fetch_sub(&v->refs, 1) != 1) return;
    for (size_t i = 0; i < v->n; i++) sst_unref(v->files[i]);
    free(v);
}

static void version_add(version *v, sst *s) {
    assert(s);
    v->files[v->n++] = s;
    if (s->meta.level == 0) v->n0++;
}

int save_manifest(db_t *db, const version *v, uint64_t next_seq, uint64_t log_floor) {
    cp_lock(&db->mu);
    manifest m = {next_seq, db->next_file, log_floor, NULL, v->n};
    cp_unlock(&db->mu);
    m.files = xcalloc(v->n, sizeof *m.files);
    for (size_t i = 0; i < v->n; i++) m.files[i] = v->files[i]->meta;
    bool sync_failed;
    int rc = manifest_write(db->dir, &m, &sync_failed);
    free(m.files);
    return sync_failed ? CP_READONLY : cp_error(rc);
}

typedef struct {
    db_t *db;
    uint64_t floor;
    uint64_t *numbers;
    size_t n;
} log_list;

static int collect_log(const char *name, void *arg) {
    log_list *l = arg;
    unsigned long long number;
    char end;
    if (sscanf(name, "%llu.wa%c", &number, &end) == 2 && end == 'l' && number < l->floor) {
        l->numbers = xrealloc(l->numbers, (l->n + 1) * sizeof *l->numbers);
        l->numbers[l->n++] = number;
    }
    return 0;
}

void delete_logs_below(db_t *db, uint64_t floor) {
    log_list l = {db, floor, NULL, 0};
    io_list(db->dir, collect_log, &l);
    for (size_t i = 0; i < l.n; i++) {
        char name[32];
        wal_name(name, l.numbers[i]);
        io_unlink(db->dir, name); /* if this fails, the next open tries again */
    }
    free(l.numbers);
}

static int sync_new_names(db_t *db) {
    return io_sync_dir(db->dir, SITE_SST_DIR) ? CP_READONLY : CP_OK;
}

/* A failed sync of a file's contents also comes back as a plain error, so any
 * failure that is not a full disk counts as one. */
static int file_error(int rc) {
    int e = cp_error(rc);
    return e == CP_ERR_IO ? CP_READONLY : e;
}

int write_memtable(db_t *db, memtable *m, uint64_t number, sst **out) {
    sst_builder *b;
    int rc = sst_begin(&b, db->dir, number, 0);
    if (rc) return file_error(rc);
    slice last = {NULL, 0};
    for (const mem_node *n = mem_seek(m, last); n; n = mem_next(n)) {
        const entry *e = mem_entry(n);
        if (last.data && slice_cmp(e->key, last) == 0) continue; /* an older version */
        last = e->key;
        if ((rc = sst_add(b, e))) {
            sst_abandon(b);
            return file_error(rc);
        }
    }
    file_meta meta;
    if ((rc = sst_finish(b, &meta))) return file_error(rc);
    rc = sync_new_names(db);
    if (!rc) rc = sst_open(out, db->dir, &meta);
    free(meta.keys);
    return rc;
}

static int flush(db_t *db) {
    memtable *imm = db->imm;
    version *old = db->ver;
    uint64_t number = db->next_file++;
    uint64_t next_seq = db->imm_next_seq, floor = db->imm_log_end;
    cp_unlock(&db->mu);

    sst *s = NULL;
    int rc = write_memtable(db, imm, number, &s);
    version *v = NULL;
    if (!rc) {
#if CP_MUTANT == MUTANT_DELETE_EARLY
        delete_logs_below(db, floor);
#endif
        v = version_new(old->n + 1);
        version_add(v, s);
        for (size_t i = 0; i < old->n; i++) {
            sst_ref(old->files[i]);
            version_add(v, old->files[i]);
        }
        rc = save_manifest(db, v, next_seq, floor);
        if (!rc) {
            delete_logs_below(db, floor);
        } else {
            if (rc != CP_READONLY) s->obsolete = true;
            version_unref(v);
        }
    }

    cp_lock(&db->mu);
    if (rc) return rc;
    db->ver = v;
    db->flushed_seq = next_seq;
    db->log_floor = floor;
    db->imm = NULL;
    version_unref(old);
    mem_unref(imm);
    return CP_OK;
}

/* ---- merging ---- */

typedef struct {
    sst *s;
    size_t next_block, at;
    buf block;
    entry e;
    bool valid;
} cursor;

static int advance(cursor *c) {
    if (c->at == c->block.len) {
        c->valid = false;
        if (c->next_block == c->s->n_blocks) return CP_OK;
        int rc = sst_block(c->s, c->next_block++, &c->block);
        if (rc) return rc;
        c->at = 0;
    }
    c->valid = sst_next(&c->block, &c->at, &c->e);
    return c->valid ? CP_OK : CP_CORRUPT;
}

typedef struct {
    db_t *db;
    sst_builder *b;
    sst **files;
    size_t n;
} merge_out;

static int close_output(merge_out *o) {
    file_meta meta;
    int rc = sst_finish(o->b, &meta);
    o->b = NULL;
    if (rc) return file_error(rc);
    sst *s;
    rc = sst_open(&s, o->db->dir, &meta);
    free(meta.keys);
    if (rc) return rc;
    o->files = xrealloc(o->files, (o->n + 1) * sizeof *o->files);
    o->files[o->n++] = s;
    return CP_OK;
}

static int merge(cursor *in, size_t n, merge_out *o) {
    buf last = {0};
    int rc = CP_OK;
    for (;;) {
        cursor *min = NULL;
        for (size_t i = 0; i < n; i++) {
            if (!in[i].valid) continue;
            int c = min ? slice_cmp(in[i].e.key, min->e.key) : -1;
            if (c < 0 || (c == 0 && in[i].e.seq > min->e.seq)) min = &in[i];
        }
        if (!min) break;
        bool older = last.len && slice_cmp(min->e.key, (slice){last.data, last.len}) == 0;
        if (!older) {
            last.len = 0;
            buf_add(&last, min->e.key.data, min->e.key.len);
            /* Everything older than a removal is part of this merge, so both can go. */
            if (min->e.type == REC_PUT) {
                if (!o->b) {
                    cp_lock(&o->db->mu);
                    uint64_t number = o->db->next_file++;
                    cp_unlock(&o->db->mu);
                    if ((rc = file_error(sst_begin(&o->b, o->db->dir, number, 1)))) break;
                }
                if ((rc = file_error(sst_add(o->b, &min->e)))) break;
                if (sst_builder_bytes(o->b) >= o->db->opt.file_bytes && (rc = close_output(o)))
                    break;
            }
        }
        if ((rc = advance(min))) break;
    }
    if (!rc && o->b) rc = close_output(o);
    if (o->b) sst_abandon(o->b);
    buf_free(&last);
    return rc;
}

/* Merge all of level 0 with the level 1 files it overlaps. */
static int compact(db_t *db) {
    version *old = db->ver;
    cp_unlock(&db->mu);
    slice lo = old->files[0]->meta.smallest, hi = old->files[0]->meta.largest;
    for (size_t i = 1; i < old->n0; i++) {
        const file_meta *m = &old->files[i]->meta;
        if (slice_cmp(m->smallest, lo) < 0) lo = m->smallest;
        if (slice_cmp(m->largest, hi) > 0) hi = m->largest;
    }
    cursor *in = xcalloc(old->n, sizeof *in);
    bool *used = xcalloc(old->n, sizeof *used);
    size_t n_in = 0;
    int rc = CP_OK;
    for (size_t i = 0; i < old->n; i++) {
        const file_meta *m = &old->files[i]->meta;
        used[i] =
            i < old->n0 || (slice_cmp(m->largest, lo) >= 0 && slice_cmp(m->smallest, hi) <= 0);
        if (!used[i]) continue;
        in[n_in].s = old->files[i];
        if (!rc) rc = advance(&in[n_in]);
        n_in++;
    }
    merge_out o = {.db = db};
    if (!rc) rc = merge(in, n_in, &o);
    if (!rc && o.n) rc = sync_new_names(db);

    version *v = version_new(old->n + o.n);
    if (!rc) {
        size_t i = old->n0, j = 0;
        while (i < old->n || j < o.n) {
            if (i < old->n && used[i]) {
                i++;
            } else if (j == o.n || (i < old->n && slice_cmp(old->files[i]->meta.smallest,
                                                            o.files[j]->meta.smallest) < 0)) {
                sst_ref(old->files[i]);
                version_add(v, old->files[i++]);
            } else {
                version_add(v, o.files[j++]);
            }
        }
        rc = save_manifest(db, v, db->flushed_seq, db->log_floor);
        if (!rc)
            for (i = 0; i < old->n; i++)
                if (used[i]) old->files[i]->obsolete = true;
        if (rc && rc != CP_READONLY)
            for (j = 0; j < o.n; j++) o.files[j]->obsolete = true;
    } else {
        for (size_t j = 0; j < o.n; j++) {
            o.files[j]->obsolete = true; /* never listed anywhere */
            sst_unref(o.files[j]);
        }
    }
    if (rc) version_unref(v);
    for (size_t i = 0; i < n_in; i++) buf_free(&in[i].block);
    free(in), free(used), free(o.files);

    cp_lock(&db->mu);
    if (rc) return rc;
    db->ver = v;
    cp_unlock(&db->mu);
    version_unref(old); /* may delete files, so not under the lock */
    cp_lock(&db->mu);
    return CP_OK;
}

bool work_due(const db_t *db) {
    return !db->read_only && (db->imm || (int)db->ver->n0 >= db->opt.l0_trigger);
}

int do_work(db_t *db) {
    int rc = db->imm ? flush(db) : compact(db);
    if (rc == CP_READONLY || rc == CP_CORRUPT || rc == CP_ERR_IO) go_read_only(db);
    return rc;
}

void *work_thread(void *arg) {
    db_t *db = arg;
    cp_lock(&db->mu);
    while (!db->closing) {
        if (!work_due(db) || db->work_error) {
            cp_wait(&db->work, &db->mu);
            continue;
        }
        db->work_error = do_work(db);
        cp_broadcast(&db->idle);
    }
    cp_unlock(&db->mu);
    return NULL;
}
