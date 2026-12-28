#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

static void *checked(void *p) {
    if (!p) {
        fputs("crashproof: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xmalloc(size_t n) { return checked(malloc(n ? n : 1)); }
void *xcalloc(size_t n, size_t size) { return checked(calloc(n ? n : 1, size)); }
void *xrealloc(void *p, size_t n) { return checked(realloc(p, n ? n : 1)); }
char *xstrdup(const char *s) { return checked(strdup(s)); }

void buf_reserve(buf *b, size_t extra) {
    if (b->cap - b->len >= extra) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap - b->len < extra) cap *= 2;
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
}

void buf_add(buf *b, const void *p, size_t n) {
    buf_reserve(b, n);
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
}

void buf_u8(buf *b, uint8_t v) { buf_add(b, &v, 1); }

void buf_u32(buf *b, uint32_t v) {
    uint8_t t[4];
    put32(t, v);
    buf_add(b, t, sizeof t);
}

void buf_u64(buf *b, uint64_t v) {
    uint8_t t[8];
    put64(t, v);
    buf_add(b, t, sizeof t);
}

void buf_free(buf *b) {
    free(b->data);
    *b = (buf){0};
}

const uint8_t *rd_bytes(reader *r, size_t n) {
    if (r->bad || (size_t)(r->end - r->p) < n) {
        r->bad = true;
        return NULL;
    }
    const uint8_t *p = r->p;
    r->p += n;
    return p;
}

uint8_t rd_u8(reader *r) {
    const uint8_t *p = rd_bytes(r, 1);
    return p ? *p : 0;
}

uint32_t rd_u32(reader *r) {
    const uint8_t *p = rd_bytes(r, 4);
    return p ? get32(p) : 0;
}

uint64_t rd_u64(reader *r) {
    const uint8_t *p = rd_bytes(r, 8);
    return p ? get64(p) : 0;
}

int cp_error(int io_rc) {
    if (io_rc == 0) return CP_OK;
    if (io_rc == -ENOSPC || io_rc == -EDQUOT || io_rc == -EFBIG) return CP_NOSPACE;
    return CP_ERR_IO;
}

const char *db_strerror(int code) {
    switch (code) {
    case CP_OK: return "ok";
    case CP_NOTFOUND: return "key not found";
    case CP_ERR_IO: return "a disk operation failed";
    case CP_CORRUPT: return "the data on disk is corrupt";
    case CP_READONLY: return "read-only after a failed sync; reopen the store";
    case CP_LOCKED: return "the folder is open in another process";
    case CP_NOSPACE: return "no space left on the disk";
    case CP_INVALID: return "invalid argument";
    default: return "unknown error";
    }
}
