/* A tiny append-only log behind the same API as the real store. It exists to
 * test the harness: the correct build must survive every crash, and the build
 * with its one data sync removed must be caught. */
#include <stdlib.h>
#include <string.h>

#include "crashproof.h"
#include "io.h"
#include "sync.h"

struct db {
    char *dir;
    int fd;
    uint64_t end;
    uint8_t *log; /* the whole log, kept in memory */
    cp_mutex mu;
};

typedef struct {
    uint32_t sum, klen, vlen, del;
} rec;

static uint32_t sum_of(const rec *r, const uint8_t *body) {
    uint32_t h = 2166136261u ^ r->klen ^ (r->vlen << 8) ^ (r->del << 30);
    for (size_t i = 0; i < (size_t)r->klen + r->vlen; i++) h = (h ^ body[i]) * 16777619u;
    return h;
}

int db_open(db_t **out, const char *dir, const db_opts *o) {
    (void)o;
    db_t *d = calloc(1, sizeof *d);
    uint64_t size = 0;
    cp_mutex_init(&d->mu);
    d->dir = strdup(dir);
    if (io_mkdir(dir) || io_sync_parent(dir, SITE_PARENT_DIR)) return CP_ERR_IO;
    if (io_open_read(dir, "log", &d->fd, &size) == 0) {
        d->log = malloc(size + 1);
        if (io_read_at(d->fd, d->log, size, 0)) return CP_ERR_IO;
        io_close(d->fd);
    }
    rec r;
    while (d->end + sizeof r <= size) {
        memcpy(&r, d->log + d->end, sizeof r);
        if ((uint64_t)r.klen + r.vlen > size - d->end - sizeof r) break;
        if (sum_of(&r, d->log + d->end + sizeof r) != r.sum) break;
        d->end += sizeof r + r.klen + r.vlen;
    }
    /* Start from a clean copy: a torn tail must not sit under new records. */
    if (io_create(dir, "tmp", &d->fd) || io_write_at(d->fd, d->log, d->end, 0) ||
        io_sync_file(d->fd, SITE_SST_DATA) || io_rename(dir, "tmp", "log") ||
        io_sync_dir(dir, SITE_WAL_DIR))
        return CP_ERR_IO;
    *out = d;
    return CP_OK;
}

static int append(db_t *d, const op *ops) {
    rec r = {0, (uint32_t)ops->key.len, (uint32_t)ops->val.len, ops->is_delete};
    size_t len = sizeof r + r.klen + r.vlen;
    d->log = realloc(d->log, d->end + len);
    uint8_t *p = d->log + d->end;
    memcpy(p + sizeof r, ops->key.data, r.klen);
    if (r.vlen) memcpy(p + sizeof r + r.klen, ops->val.data, r.vlen);
    r.sum = sum_of(&r, p + sizeof r);
    memcpy(p, &r, sizeof r);
    if (io_write_at(d->fd, p, len, d->end)) return CP_ERR_IO;
    if (io_sync_data(d->fd, SITE_WAL_DATA)) return CP_ERR_IO;
    d->end += len;
    return CP_OK;
}

int db_batch(db_t *d, const op *ops, size_t n) {
    if (n != 1) return CP_INVALID;
    cp_lock(&d->mu);
    int rc = append(d, ops);
    cp_unlock(&d->mu);
    return rc;
}

static int newest(db_t *d, uint64_t at, const rec *r) {
    const uint8_t *key = d->log + at + sizeof *r;
    for (uint64_t p = at + sizeof *r + r->klen + r->vlen; p < d->end;) {
        rec s;
        memcpy(&s, d->log + p, sizeof s);
        if (s.klen == r->klen && !memcmp(d->log + p + sizeof s, key, s.klen)) return 0;
        p += sizeof s + s.klen + s.vlen;
    }
    return 1;
}

int db_scan(db_t *d, slice from, slice to, scan_cb cb, void *arg) {
    (void)from, (void)to;
    rec r;
    for (uint64_t p = 0; p < d->end; p += sizeof r + r.klen + r.vlen) {
        memcpy(&r, d->log + p, sizeof r);
        if (r.del || !newest(d, p, &r)) continue;
        const uint8_t *k = d->log + p + sizeof r;
        if (cb((slice){k, r.klen}, (slice){k + r.klen, r.vlen}, arg)) break;
    }
    return CP_OK;
}

int db_get(db_t *d, slice key, buf *out) { return (void)d, (void)key, (void)out, CP_INVALID; }

int db_close(db_t *d) {
    io_close(d->fd);
    free(d->log), free(d->dir), free(d);
    return CP_OK;
}

const char *db_strerror(int code) { return code ? "error" : "ok"; }
void buf_free(buf *b) { free(b->data); }
