#ifndef CP_BLOOM_H
#define CP_BLOOM_H

#include "util.h"

uint64_t bloom_hash(slice key);
/* Appends: probes u8 | bits... Ten bits per key gives about 1% false hits. */
void bloom_build(buf *out, const uint64_t *hashes, size_t n);
/* False means the key is certainly absent. Damaged filters answer true. */
bool bloom_maybe(const uint8_t *filter, size_t len, uint64_t hash);

#endif
