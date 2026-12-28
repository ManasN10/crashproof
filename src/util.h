#ifndef CP_UTIL_H
#define CP_UTIL_H

#include <stdint.h>
#include <string.h>

#include "crashproof.h"

/* Allocation failure ends the process. For this store that is a safe exit:
 * it is one more crash, and every confirmed write is already on disk. */
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);

void buf_reserve(buf *b, size_t extra);
void buf_add(buf *b, const void *p, size_t n);
void buf_u8(buf *b, uint8_t v);
void buf_u32(buf *b, uint32_t v);
void buf_u64(buf *b, uint64_t v);

/* All numbers on disk are little endian. */
static inline void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static inline void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static inline uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint64_t get64(const uint8_t *p) {
    return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

/* A bounds-checked reader for bytes that may be damaged. */
typedef struct {
    const uint8_t *p, *end;
    bool bad;
} reader;

const uint8_t *rd_bytes(reader *r, size_t n);
uint8_t rd_u8(reader *r);
uint32_t rd_u32(reader *r);
uint64_t rd_u64(reader *r);

static inline int slice_cmp(slice a, slice b) {
    size_t n = a.len < b.len ? a.len : b.len;
    int c = n ? memcmp(a.data, b.data, n) : 0;
    return c ? c : (a.len > b.len) - (a.len < b.len);
}

uint32_t crc32c(uint32_t crc, const void *p, size_t n);

/* Turns a negative errno from io.h into a public error code. */
int cp_error(int io_rc);

#endif
