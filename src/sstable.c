#include "sstable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "bloom.h"
#include "io.h"

#define WRITE_CHUNK (64u << 10)

struct sst_builder {
    char *dir;
    int fd, level;
    uint64_t number, written, n_entries;
    buf out, block, index, last, first;
    uint64_t *hashes;
    size_t hash_cap;
};

void sst_name(char out[32], uint64_t number) {
    snprintf(out, 32, "%06llu.sst", (unsigned long long)number);
}

void meta_set_keys(file_meta *m, slice a, slice b) {
    m->keys = xmalloc(a.len + b.len);
    if (a.len) memcpy(m->keys, a.data, a.len);
    if (b.len) memcpy(m->keys + a.len, b.data, b.len);
    m->smallest = (slice){m->keys, a.len};
    m->largest = (slice){m->keys + a.len, b.len};
}

/* ---- writing ---- */

int sst_begin(sst_builder **out, const char *dir, uint64_t number, int level) {
    char name[32];
    sst_name(name, number);
    int fd, rc = io_create(dir, name, &fd);
    if (rc) return rc;
    sst_builder *b = xcalloc(1, sizeof *b);
    b->dir = xstrdup(dir);
    b->fd = fd;
    b->number = number;
    b->level = level;
    *out = b;
    return 0;
}

static int write_out(sst_builder *b, size_t at_least) {
    if (b->out.len < at_least || !b->out.len) return 0;
    int rc = io_write_at(b->fd, b->out.data, b->out.len, b->written);
    b->written += b->out.len;
    b->out.len = 0;
    return rc;
}

static int end_block(sst_builder *b) {
    if (!b->block.len) return 0;
    buf_u64(&b->index, b->written + b->out.len);
    buf_u32(&b->index, (uint32_t)b->block.len);
    buf_u32(&b->index, (uint32_t)b->last.len);
    buf_add(&b->index, b->last.data, b->last.len);
    buf_u32(&b->block, crc32c(0, b->block.data, b->block.len));
    buf_add(&b->out, b->block.data, b->block.len);
    b->block.len = 0;
    return write_out(b, WRITE_CHUNK);
}

int sst_add(sst_builder *b, const entry *e) {
    size_t need = SST_ENTRY + e->key.len + e->val.len;
    if (b->block.len && b->block.len + need > SST_BLOCK) {
        int rc = end_block(b);
        if (rc) return rc;
    }
    if (!b->n_entries) buf_add(&b->first, e->key.data, e->key.len);
    buf_u32(&b->block, (uint32_t)e->key.len);
    buf_u32(&b->block, (uint32_t)e->val.len);
    buf_u64(&b->block, e->seq);
    buf_u8(&b->block, e->type);
    buf_add(&b->block, e->key.data, e->key.len);
    buf_add(&b->block, e->val.data, e->val.len);
    b->last.len = 0;
    buf_add(&b->last, e->key.data, e->key.len);
    if (b->n_entries == b->hash_cap) {
        b->hash_cap = b->hash_cap ? b->hash_cap * 2 : 256;
        b->hashes = xrealloc(b->hashes, b->hash_cap * sizeof *b->hashes);
    }
    b->hashes[b->n_entries++] = bloom_hash(e->key);
    return 0;
}

uint64_t sst_builder_bytes(const sst_builder *b) { return b->written + b->out.len + b->block.len; }

static void free_builder(sst_builder *b) {
    buf_free(&b->out), buf_free(&b->block), buf_free(&b->index);
    buf_free(&b->last), buf_free(&b->first);
    free(b->hashes), free(b->dir), free(b);
}

int sst_finish(sst_builder *b, file_meta *out) {
    int rc = end_block(b);
    if (rc) goto fail;
    uint64_t filter_at = b->written + b->out.len;
    size_t start = b->out.len;
    bloom_build(&b->out, b->hashes, b->n_entries);
    buf_u32(&b->out, crc32c(0, b->out.data + start, b->out.len - start));
    uint32_t filter_len = (uint32_t)(b->out.len - start);
    uint64_t index_at = b->written + b->out.len;
    buf_u32(&b->index, crc32c(0, b->index.data, b->index.len));
    buf_add(&b->out, b->index.data, b->index.len);
    start = b->out.len;
    buf_u64(&b->out, filter_at);
    buf_u32(&b->out, filter_len);
    buf_u64(&b->out, index_at);
    buf_u32(&b->out, (uint32_t)b->index.len);
    buf_u64(&b->out, b->n_entries);
    buf_u32(&b->out, SST_VERSION);
    buf_u32(&b->out, crc32c(0, b->out.data + start, b->out.len - start));
    buf_u64(&b->out, SST_MAGIC);
    if ((rc = write_out(b, 0))) goto fail;
    if (io_sync_file(b->fd, SITE_SST_DATA)) {
        rc = -EIO; /* whatever the reason, a failed sync ends all writing */
        goto fail;
    }
    io_close(b->fd);
    *out = (file_meta){.number = b->number, .size = b->written, .level = b->level};
    meta_set_keys(out, (slice){b->first.data, b->first.len}, (slice){b->last.data, b->last.len});
    free_builder(b);
    return 0;
fail:
    sst_abandon(b);
    return rc;
}

void sst_abandon(sst_builder *b) {
    char name[32];
    sst_name(name, b->number);
    io_close(b->fd);
    io_unlink(b->dir, name);
    free_builder(b);
}

/* ---- reading ---- */

/* Reads n bytes whose last four are their checksum, and drops those four. */
static int read_checked(int fd, buf *out, size_t n, uint64_t off) {
    if (n < 4) return CP_CORRUPT;
    out->len = 0;
    buf_reserve(out, n);
    int rc = io_read_at(fd, out->data, n, off);
    if (rc) return cp_error(rc);
    out->len = n - 4;
    return get32(out->data + n - 4) == crc32c(0, out->data, n - 4) ? CP_OK : CP_CORRUPT;
}

static int load_index(sst *s) {
    size_t cap = 0;
    uint64_t next = 0;
    reader r = {s->index.data, s->index.data + s->index.len, false};
    while (r.p < r.end) {
        block_ref b = {.offset = rd_u64(&r), .length = rd_u32(&r)};
        b.last.len = rd_u32(&r);
        b.last.data = rd_bytes(&r, b.last.len);
        if (r.bad || !b.last.len || b.length < SST_ENTRY || b.offset != next) return CP_CORRUPT;
        if (s->n_blocks && slice_cmp(s->blocks[s->n_blocks - 1].last, b.last) >= 0)
            return CP_CORRUPT;
        next = b.offset + b.length + 4;
        if (s->n_blocks == cap) {
            cap = cap ? cap * 2 : 16;
            s->blocks = xrealloc(s->blocks, cap * sizeof *s->blocks);
        }
        s->blocks[s->n_blocks++] = b;
    }
    return s->n_blocks ? CP_OK : CP_CORRUPT;
}

int sst_open(sst **out, const char *dir, const file_meta *meta) {
    char name[32];
    uint64_t size;
    uint8_t f[SST_FOOTER];
    int fd;
    sst_name(name, meta->number);
    if (io_open_read(dir, name, &fd, &size)) return CP_CORRUPT; /* listed, so it must be here */
    sst *s = xcalloc(1, sizeof *s);
    s->refs = 1;
    s->fd = fd;
    s->dir = xstrdup(dir);
    s->meta = *meta;
    meta_set_keys(&s->meta, meta->smallest, meta->largest);
    int rc = CP_CORRUPT;
    if (size != meta->size || size < SST_FOOTER) goto fail;
    if ((rc = cp_error(io_read_at(fd, f, sizeof f, size - SST_FOOTER)))) goto fail;
    uint64_t filter_at = get64(f), index_at = get64(f + 12);
    uint32_t filter_len = get32(f + 8), index_len = get32(f + 20);
    s->n_entries = get64(f + 24);
    rc = CP_CORRUPT;
    if (get64(f + 40) != SST_MAGIC || get32(f + 36) != crc32c(0, f, 36)) goto fail;
    if (get32(f + 32) != SST_VERSION) goto fail;
    if (filter_at > size || index_at != filter_at + filter_len) goto fail;
    if (index_at + index_len != size - SST_FOOTER) goto fail;
    if ((rc = read_checked(fd, &s->filter, filter_len, filter_at))) goto fail;
    if ((rc = read_checked(fd, &s->index, index_len, index_at))) goto fail;
    if ((rc = load_index(s))) goto fail;
    block_ref *last = &s->blocks[s->n_blocks - 1];
    rc = CP_CORRUPT;
    if (last->offset + last->length + 4 != filter_at) goto fail;
    if (slice_cmp(last->last, s->meta.largest) != 0) goto fail;
    *out = s;
    return CP_OK;
fail:
    sst_unref(s);
    return rc;
}

void sst_ref(sst *s) { atomic_fetch_add(&s->refs, 1); }

void sst_unref(sst *s) {
    if (!s || atomic_fetch_sub(&s->refs, 1) != 1) return;
    io_close(s->fd);
    if (s->obsolete) {
        char name[32];
        sst_name(name, s->meta.number);
        io_unlink(s->dir, name); /* if this fails, the next open removes it */
    }
    buf_free(&s->filter), buf_free(&s->index);
    free(s->blocks), free(s->meta.keys), free(s->dir), free(s);
}

int sst_block(const sst *s, size_t i, buf *out) {
    return read_checked(s->fd, out, (size_t)s->blocks[i].length + 4, s->blocks[i].offset);
}

bool sst_next(const buf *block, size_t *at, entry *out) {
    reader r = {block->data + *at, block->data + block->len, false};
    uint32_t klen = rd_u32(&r), vlen = rd_u32(&r);
    out->seq = rd_u64(&r);
    out->type = rd_u8(&r);
    out->key = (slice){rd_bytes(&r, klen), klen};
    out->val = (slice){rd_bytes(&r, vlen), vlen};
    if (r.bad || !klen || (out->type != REC_PUT && out->type != REC_DELETE)) return false;
    *at = (size_t)(r.p - block->data);
    return true;
}

size_t sst_find_block(const sst *s, slice key) {
    size_t lo = 0, hi = s->n_blocks;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (slice_cmp(s->blocks[mid].last, key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int sst_get(sst *s, slice key, uint64_t hash, buf *block, entry *out, bool *found) {
    *found = false;
    if (slice_cmp(key, s->meta.smallest) < 0 || slice_cmp(key, s->meta.largest) > 0) return CP_OK;
    if (!bloom_maybe(s->filter.data, s->filter.len, hash)) return CP_OK;
    size_t i = sst_find_block(s, key);
    if (i == s->n_blocks) return CP_OK;
    int rc = sst_block(s, i, block);
    if (rc) return rc;
    for (size_t at = 0; at < block->len;) {
        if (!sst_next(block, &at, out)) return CP_CORRUPT;
        int c = slice_cmp(out->key, key);
        if (c == 0) *found = true;
        if (c >= 0) break;
    }
    return CP_OK;
}
