/* Any bytes at all, opened and read as a sorted file. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "bloom.h"
#include "sstable.h"

static char dir[64], path[96];

static void clean(void) {
    unlink(path);
    rmdir(dir);
}

static void fix(uint8_t *p, size_t from, size_t len, size_t limit) {
    if (len >= 4 && from <= limit && len <= limit - from)
        put32(p + from + len - 4, crc32c(0, p + from, len - 4));
}

/* Repair every checksum the footer and index point at. */
static void repair(uint8_t *p, size_t n) {
    uint8_t *f = p + n - SST_FOOTER;
    put32(f + 32, SST_VERSION);
    put64(f + 40, SST_MAGIC);
    size_t index_at = get64(f + 12), index_len = get32(f + 20);
    if (index_at <= n && index_len <= n - index_at && index_len > 4) {
        reader r = {p + index_at, p + index_at + index_len - 4, false};
        while (r.p < r.end && !r.bad) {
            uint64_t at = rd_u64(&r);
            size_t len = rd_u32(&r);
            rd_bytes(&r, rd_u32(&r));
            if (!r.bad && at <= n) fix(p, at, len + 4, n);
        }
        fix(p, index_at, index_len, n);
    }
    fix(p, get64(f), get32(f + 8), n);
    put32(f + 36, crc32c(0, f, 36));
}

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n) {
    if (!dir[0]) {
        snprintf(dir, sizeof dir, "%s/cp-fuzz-XXXXXX",
                 access("/dev/shm", W_OK) ? "/tmp" : "/dev/shm");
        if (!mkdtemp(dir)) abort();
        snprintf(path, sizeof path, "%s/000001.sst", dir);
        atexit(clean);
    }
    if (n < 2) return 0;
    size_t key_len = p[1] % 8 + 1;
    if (n < 2 + key_len) return 0;
    slice largest = {p + 2, key_len};
    buf b = {0};
    buf_add(&b, p + 2 + key_len, n - 2 - key_len);
    if ((p[0] & 1) && b.len >= SST_FOOTER) repair(b.data, b.len);
    FILE *out = fopen(path, "wb");
    if (!out || (b.len && fwrite(b.data, 1, b.len, out) != b.len) || fclose(out)) abort();
    file_meta m = {.number = 1, .size = b.len};
    meta_set_keys(&m, (slice){"", 0}, largest);
    sst *s;
    if (sst_open(&s, dir, &m) == CP_OK) {
        buf block = {0};
        entry e;
        bool found;
        for (size_t i = 0; i < s->n_blocks; i++)
            if (sst_block(s, i, &block) == CP_OK)
                for (size_t at = 0; at < block.len && sst_next(&block, &at, &e);)
                    if (crc32c(0, e.key.data, e.key.len) + crc32c(0, e.val.data, e.val.len) == 1)
                        putchar(0);
        sst_get(s, largest, bloom_hash(largest), &block, &e, &found);
        buf_free(&block);
        sst_unref(s);
    }
    free(m.keys);
    buf_free(&b);
    return 0;
}
