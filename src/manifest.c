#include "manifest.h"

#include <errno.h>
#include <stdlib.h>

#include "io.h"

#define MANIFEST_MAGIC 0x464d5043u
#define MANIFEST_VERSION 1u

void manifest_encode(buf *out, const manifest *m) {
    buf_u32(out, MANIFEST_MAGIC);
    buf_u32(out, MANIFEST_VERSION);
    buf_u64(out, m->next_seq);
    buf_u64(out, m->next_file);
    buf_u64(out, m->log_floor);
    buf_u32(out, (uint32_t)m->n_files);
    for (size_t i = 0; i < m->n_files; i++) {
        const file_meta *f = &m->files[i];
        buf_u64(out, f->number);
        buf_u8(out, (uint8_t)f->level);
        buf_u64(out, f->size);
        buf_u32(out, (uint32_t)f->smallest.len);
        buf_add(out, f->smallest.data, f->smallest.len);
        buf_u32(out, (uint32_t)f->largest.len);
        buf_add(out, f->largest.data, f->largest.len);
    }
    buf_u32(out, crc32c(0, out->data, out->len));
}

int manifest_decode(const uint8_t *p, size_t len, manifest *m) {
    *m = (manifest){0};
    if (len < 40 || get32(p + len - 4) != crc32c(0, p, len - 4)) return CP_CORRUPT;
    reader r = {p, p + len - 4, false};
    if (rd_u32(&r) != MANIFEST_MAGIC || rd_u32(&r) != MANIFEST_VERSION) return CP_CORRUPT;
    m->next_seq = rd_u64(&r);
    m->next_file = rd_u64(&r);
    m->log_floor = rd_u64(&r);
    uint32_t n = rd_u32(&r);
    if (n > (size_t)(r.end - r.p) / 25) return CP_CORRUPT;
    m->files = xcalloc(n, sizeof *m->files);
    for (uint32_t i = 0; i < n; i++) {
        file_meta *f = &m->files[i];
        f->number = rd_u64(&r);
        f->level = rd_u8(&r);
        f->size = rd_u64(&r);
        slice a, b;
        a.len = rd_u32(&r), a.data = rd_bytes(&r, a.len);
        b.len = rd_u32(&r), b.data = rd_bytes(&r, b.len);
        if (r.bad || f->level > 1 || !a.len || slice_cmp(a, b) > 0 || f->number >= m->next_file)
            goto corrupt;
        meta_set_keys(f, a, b);
        m->n_files++;
        /* Newest first in level 0; sorted and apart in level 1. */
        if (i && f->level < f[-1].level) goto corrupt;
        if (i && f->level == 0 && f->number >= f[-1].number) goto corrupt;
        if (i && f->level == 1 && f[-1].level == 1 && slice_cmp(f[-1].largest, f->smallest) >= 0)
            goto corrupt;
    }
    if (r.p == r.end) return CP_OK;
corrupt:
    manifest_free(m);
    return CP_CORRUPT;
}

void manifest_free(manifest *m) {
    for (size_t i = 0; i < m->n_files; i++) free(m->files[i].keys);
    free(m->files);
    *m = (manifest){0};
}

int manifest_write(const char *dir, const manifest *m, bool *sync_failed) {
    buf b = {0};
    int fd;
    *sync_failed = false;
    manifest_encode(&b, m);
    int rc = io_create(dir, MANIFEST_TMP, &fd);
    if (!rc) {
        rc = io_write_at(fd, b.data, b.len, 0);
        if (!rc && (rc = io_sync_file(fd, SITE_MANIFEST_DATA))) *sync_failed = true;
        io_close(fd);
    }
    buf_free(&b);
    if (rc) return rc;
    /* From here on, failure leaves it unclear which manifest is on disk. */
    rc = io_rename(dir, MANIFEST_TMP, MANIFEST_NAME);
    if (!rc) rc = io_sync_dir(dir, SITE_MANIFEST_DIR);
    if (rc) *sync_failed = true;
    return rc;
}

int read_file(const char *dir, const char *name, buf *out) {
    int fd;
    uint64_t size;
    int rc = io_open_read(dir, name, &fd, &size);
    if (rc) return rc;
    out->len = 0;
    buf_reserve(out, size + 1);
    rc = io_read_at(fd, out->data, size, 0);
    out->len = size;
    io_close(fd);
    return rc;
}

int manifest_read(const char *dir, manifest *out) {
    buf b = {0};
    int rc = read_file(dir, MANIFEST_NAME, &b);
    if (rc == -ENOENT) return CP_NOTFOUND;
    rc = rc ? cp_error(rc) : manifest_decode(b.data, b.len, out);
    buf_free(&b);
    return rc;
}
