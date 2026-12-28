/* Any bytes at all, read as a log file. */
#include "wal.h"

static int see(const entry *e, void *arg) {
    uint32_t *sum = arg; /* touch every byte, so a bad length is noticed */
    *sum = crc32c(*sum, e->key.data, e->key.len);
    *sum = crc32c(*sum, e->val.data, e->val.len);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n) {
    uint32_t sum = 0;
    if (n < 9) return 0;
    wal_replay_result r = {.next_seq = get64(p)};
    bool fix = p[8] & 1;
    p += 9, n -= 9;
    buf b = {0};
    buf_add(&b, p, n);
    /* Half the time, repair the checksums so the fuzzer gets past them. */
    for (size_t at = 0; fix && b.len - at >= WAL_HEADER;) {
        size_t len = get32(b.data + at + 4);
        if (len > b.len - at - WAL_HEADER) break;
        put32(b.data + at, crc32c(0, b.data + at + 4, WAL_HEADER - 4 + len));
        at += WAL_HEADER + len;
    }
    wal_replay(b.data, b.len, &r, see, &sum);
    if (r.good_bytes > b.len) __builtin_trap();
    buf_free(&b);
    return 0;
}
