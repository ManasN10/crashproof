/* Any bytes at all, read as a manifest. What decodes must encode back the same. */
#include "manifest.h"

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n) {
    buf b = {0}, again = {0};
    manifest m;
    if (n < 5) return 0;
    buf_add(&b, p + 1, n - 1);
    if (p[0] & 1) put32(b.data + b.len - 4, crc32c(0, b.data, b.len - 4));
    if (manifest_decode(b.data, b.len, &m) == CP_OK) {
        manifest_encode(&again, &m);
        if (again.len != b.len || memcmp(again.data, b.data, b.len) != 0) __builtin_trap();
        manifest_free(&m);
    }
    buf_free(&b);
    buf_free(&again);
    return 0;
}
