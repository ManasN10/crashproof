#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "bloom.h"
#include "db_int.h"
#include "io.h"

void wal_name(char out[32], uint64_t number) {
    snprintf(out, 32, "%06llu.wal", (unsigned long long)number);
}

int new_log(db_t *db) {
    char name[32];
    int fd;
    uint64_t number = db->next_file;
    wal_name(name, number);
    int rc = io_create(db->dir, name, &fd);
    if (rc) return cp_error(rc);
    if (io_sync_dir(db->dir, SITE_WAL_DIR)) {
        io_close(fd);
        go_read_only(db);
        return CP_READONLY;
    }
    db->next_file++;
    db->wal_fd = fd;
    db->wal_number = number;
    db->wal_end = 0;
    return CP_OK;
}

void go_read_only(db_t *db) {
    db->read_only = 1;
    cp_broadcast(&db->idle);
}

static void destroy(db_t *db) {
    if (db->wal_fd >= 0) io_close(db->wal_fd);
    version_unref(db->ver);
    mem_unref(db->mem);
    mem_unref(db->imm);
    buf_free(&db->wal_buf);
    if (db->lock_fd >= 0) io_close(db->lock_fd);
    cp_mutex_destroy(&db->mu);
    cp_cond_destroy(&db->work);
    cp_cond_destroy(&db->idle);
    free(db->dir);
    free(db);
}

int db_open(db_t **out, const char *dir, const db_opts *o) {
    if (!out || !dir || !*dir) return CP_INVALID;
    db_t *db = xcalloc(1, sizeof *db);
    if (o) db->opt = *o;
    if (!db->opt.memtable_bytes) db->opt.memtable_bytes = 4u << 20;
    if (!db->opt.file_bytes) db->opt.file_bytes = 4u << 20;
    if (db->opt.l0_trigger <= 0) db->opt.l0_trigger = 4;
    if (db->opt.l0_trigger > L0_STALL) db->opt.l0_trigger = L0_STALL;
    db->dir = xstrdup(dir);
    db->wal_fd = db->lock_fd = -1;
    cp_mutex_init(&db->mu);
    cp_cond_init(&db->work);
    cp_cond_init(&db->idle);
    db->mem = mem_new();

    /* The parent is synced even if the folder was already there: an earlier
     * process may have been killed right after creating it. */
    int rc = cp_error(io_mkdir(dir));
    if (!rc) rc = cp_error(io_sync_parent(dir, SITE_PARENT_DIR));
    if (!rc) {
        int e = io_lock(dir, LOCK_NAME, &db->lock_fd);
        if (e) db->lock_fd = -1;
        rc = e == -EWOULDBLOCK ? CP_LOCKED : cp_error(e);
    }
    if (!rc) rc = recover(db);
    if (rc == CP_READONLY) rc = CP_ERR_IO;
    if (!rc && !db->opt.inline_work) {
        if (cp_thread_start(&db->thread, work_thread, db)) rc = CP_ERR_IO;
        else db->has_thread = true;
    }
    if (rc) {
        destroy(db);
        return rc;
    }
    *out = db;
    return CP_OK;
}

int db_close(db_t *db) {
    if (!db) return CP_INVALID;
    cp_lock(&db->mu);
    db->closing = true;
    cp_signal(&db->work);
    cp_unlock(&db->mu);
    if (db->has_thread) cp_thread_join(db->thread);
    destroy(db); /* every confirmed write is already in the log or a file */
    return CP_OK;
}

/* ---- reading ---- */

typedef struct {
    memtable *mem, *imm;
    version *ver;
    uint64_t seq;
} view;

static view take_view(db_t *db) {
    cp_lock(&db->mu);
    view v = {db->mem, db->imm, db->ver, db->visible_seq};
    mem_ref(v.mem);
    if (v.imm) mem_ref(v.imm);
    atomic_fetch_add(&v.ver->refs, 1);
    cp_unlock(&db->mu);
    return v;
}

static void drop_view(view *v) {
    mem_unref(v->mem);
    mem_unref(v->imm);
    version_unref(v->ver);
}

int db_get(db_t *db, slice key, buf *out) {
    if (!db || !out || !key.len || key.len > CP_MAX_KEY) return CP_INVALID;
    view v = take_view(db);
    entry e;
    buf block = {0};
    int rc = CP_OK;
    bool found = mem_get(v.mem, key, v.seq, &e) || (v.imm && mem_get(v.imm, key, v.seq, &e));
    uint64_t hash = bloom_hash(key);
    /* Level 0 is newest first, so the first hit is the current value. */
    for (size_t i = 0; i < v.ver->n && !found && !rc; i++)
        rc = sst_get(v.ver->files[i], key, hash, &block, &e, &found);
    if (!rc && (!found || e.type == REC_DELETE)) rc = CP_NOTFOUND;
    out->len = 0;
    if (!rc) buf_add(out, e.val.data, e.val.len);
    buf_free(&block);
    drop_view(&v);
    return rc;
}

/* One sorted input to a scan: a memtable, or one or more files in key order. */
typedef struct {
    const mem_node *node;
    sst **files;
    size_t n_files, file, next_block, at;
    buf block;
    entry e;
    bool valid;
} source;

static int source_next(source *s, uint64_t seq) {
    if (!s->files) {
        while (s->node && mem_entry(s->node)->seq > seq) s->node = mem_next(s->node);
        s->valid = s->node != NULL;
        if (s->valid) {
            s->e = *mem_entry(s->node);
            s->node = mem_next(s->node);
        }
        return CP_OK;
    }
    s->valid = false;
    while (s->at == s->block.len) {
        if (s->file == s->n_files) return CP_OK;
        sst *f = s->files[s->file];
        if (s->next_block == f->n_blocks) {
            s->file++;
            s->next_block = 0;
            continue;
        }
        int rc = sst_block(f, s->next_block++, &s->block);
        if (rc) return rc;
        s->at = 0;
    }
    s->valid = sst_next(&s->block, &s->at, &s->e);
    return s->valid ? CP_OK : CP_CORRUPT;
}

int db_scan(db_t *db, slice from, slice to, scan_cb cb, void *arg) {
    if (!db || !cb) return CP_INVALID;
    view v = take_view(db);
    size_t n = 0, n0 = v.ver->n0;
    source *src = xcalloc(n0 + 3, sizeof *src);
    src[n++].node = mem_seek(v.mem, from);
    if (v.imm) src[n++].node = mem_seek(v.imm, from);
    for (size_t i = 0; i < n0; i++) {
        src[n].files = &v.ver->files[i];
        src[n++].n_files = 1;
    }
    if (v.ver->n > n0) {
        src[n].files = &v.ver->files[n0];
        src[n++].n_files = v.ver->n - n0;
    }
    int rc = CP_OK;
    for (size_t i = 0; i < n && !rc; i++) {
        source *s = &src[i];
        if (s->files && from.len) {
            while (s->file < s->n_files && slice_cmp(s->files[s->file]->meta.largest, from) < 0)
                s->file++;
            if (s->file < s->n_files) s->next_block = sst_find_block(s->files[s->file], from);
        }
        do rc = source_next(s, v.seq);
        while (!rc && s->valid && slice_cmp(s->e.key, from) < 0);
    }
    buf last = {0};
    while (!rc) {
        source *min = NULL;
        for (size_t i = 0; i < n; i++) {
            if (!src[i].valid) continue;
            int c = min ? slice_cmp(src[i].e.key, min->e.key) : -1;
            if (c < 0 || (c == 0 && src[i].e.seq > min->e.seq)) min = &src[i];
        }
        if (!min || (to.len && slice_cmp(min->e.key, to) >= 0)) break;
        if (!last.len || slice_cmp(min->e.key, (slice){last.data, last.len}) != 0) {
            last.len = 0;
            buf_add(&last, min->e.key.data, min->e.key.len);
            if (min->e.type == REC_PUT && cb(min->e.key, min->e.val, arg)) break;
        }
        rc = source_next(min, v.seq);
    }
    buf_free(&last);
    for (size_t i = 0; i < n; i++) buf_free(&src[i].block);
    free(src);
    drop_view(&v);
    return rc;
}

/* ---- offline check ---- */

static int check_file(const char *dir, const file_meta *m, uint64_t *records) {
    sst *s;
    int rc = sst_open(&s, dir, m);
    if (rc) return rc;
    buf block = {0}, last = {0};
    uint64_t n = 0;
    for (size_t i = 0; i < s->n_blocks && !rc; i++) {
        rc = sst_block(s, i, &block);
        entry e;
        for (size_t at = 0; at < block.len && !rc; n++) {
            if (!sst_next(&block, &at, &e)) rc = CP_CORRUPT;
            else if (last.len && slice_cmp((slice){last.data, last.len}, e.key) >= 0)
                rc = CP_CORRUPT;
            else if (!bloom_maybe(s->filter.data, s->filter.len, bloom_hash(e.key)))
                rc = CP_CORRUPT;
            else last.len = 0, buf_add(&last, e.key.data, e.key.len);
        }
    }
    if (!rc && n != s->n_entries) rc = CP_CORRUPT;
    *records += n;
    buf_free(&block), buf_free(&last);
    sst_unref(s);
    return rc;
}

typedef struct {
    uint64_t floor, *numbers;
    size_t n;
} live_logs;

static int see_log(const char *name, void *arg) {
    live_logs *l = arg;
    unsigned long long number;
    int end = 0;
    if (sscanf(name, "%llu.wal%n", &number, &end) == 1 && end && !name[end] && number >= l->floor) {
        l->numbers = xrealloc(l->numbers, (l->n + 1) * sizeof *l->numbers);
        size_t i = l->n++;
        for (; i && l->numbers[i - 1] > number; i--) l->numbers[i] = l->numbers[i - 1];
        l->numbers[i] = number;
    }
    return 0;
}

int db_check(const char *dir, uint64_t *n_files, uint64_t *n_records) {
    manifest m;
    int rc = manifest_read(dir, &m);
    if (rc) return rc;
    uint64_t files = 1, records = 0;
    for (size_t i = 0; i < m.n_files && !rc; i++, files++)
        rc = check_file(dir, &m.files[i], &records);
    live_logs l = {.floor = m.log_floor};
    if (!rc) rc = cp_error(io_list(dir, see_log, &l));
    wal_replay_result res = {.next_seq = m.next_seq};
    buf b = {0};
    bool torn = false;
    for (size_t i = 0; i < l.n && !rc; i++, files++) {
        char name[32];
        wal_name(name, l.numbers[i]);
        if (torn) rc = CP_CORRUPT;
        else if (!(rc = cp_error(read_file(dir, name, &b))))
            rc = wal_replay(b.data, b.len, &res, NULL, NULL);
        torn = res.torn;
        records += res.records;
    }
    buf_free(&b);
    free(l.numbers);
    manifest_free(&m);
    if (n_files) *n_files = files;
    if (n_records) *n_records = records;
    return rc;
}
