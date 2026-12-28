#include "bloom.h"

#define BITS_PER_KEY 10
#define PROBES 7

uint64_t bloom_hash(slice key) {
    const uint8_t *p = key.data;
    uint64_t h = 0xcbf29ce484222325ull ^ key.len;
    for (size_t i = 0; i < key.len; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    return h ^ h >> 33;
}

void bloom_build(buf *out, const uint64_t *hashes, size_t n) {
    size_t bytes = (n * BITS_PER_KEY + 7) / 8;
    if (bytes < 8) bytes = 8;
    buf_u8(out, PROBES);
    buf_reserve(out, bytes);
    uint8_t *bits = out->data + out->len;
    memset(bits, 0, bytes);
    out->len += bytes;
    for (size_t i = 0; i < n; i++) {
        uint64_t h = hashes[i], step = h >> 32 | 1;
        for (int k = 0; k < PROBES; k++, h += step)
            bits[h % (bytes * 8) / 8] |= 1 << h % (bytes * 8) % 8;
    }
}

bool bloom_maybe(const uint8_t *filter, size_t len, uint64_t h) {
    if (len < 2) return true;
    uint64_t step = h >> 32 | 1, bits = (uint64_t)(len - 1) * 8;
    for (int k = 0; k < filter[0]; k++, h += step)
        if (!(filter[1 + h % bits / 8] & 1 << h % bits % 8)) return false;
    return true;
}
