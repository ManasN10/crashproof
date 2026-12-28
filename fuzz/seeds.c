/* Writes a small valid input for each fuzz target, as a place to start. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crashproof.h"
#include "manifest.h"
#include "wal.h"

static void save(const char *dir, const char *target, const buf *b) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s/seed", dir, target);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(b->data, 1, b->len, f) != b->len || fclose(f)) {
        perror(path);
        exit(1);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    buf b = {0};
    op ops[3] = {
        {false, {"a", 1}, {"one", 3}}, {true, {"b", 1}, {"", 0}}, {false, {"c", 1}, {"", 0}}};
    buf_u64(&b, 5);
    buf_u8(&b, 0);
    wal_encode(&b, 5, ops, 3, true);
    wal_encode(&b, 8, ops, 1, false);
    wal_encode(&b, 9, ops + 1, 1, true);
    save(argv[1], "wal", &b);

    file_meta f[3] = {{.number = 9, .size = 100},
                      {.number = 4, .size = 9, .level = 1},
                      {.number = 5, .size = 9, .level = 1}};
    meta_set_keys(&f[0], (slice){"a", 1}, (slice){"z", 1});
    meta_set_keys(&f[1], (slice){"a", 1}, (slice){"c", 1});
    meta_set_keys(&f[2], (slice){"d", 1}, (slice){"e", 1});
    manifest m = {10, 11, 10, f, 3};
    b.len = 0;
    buf_u8(&b, 0);
    buf one = {0};
    manifest_encode(&one, &m);
    buf_add(&b, one.data, one.len);
    save(argv[1], "manifest", &b);

    char dir[600];
    snprintf(dir, sizeof dir, "%s/sstable", argv[1]);
    sst_builder *w;
    if (sst_begin(&w, dir, 1, 0)) return 1;
    char k[8], v[900];
    memset(v, 'v', sizeof v);
    for (int i = 0; i < 9; i++) {
        snprintf(k, sizeof k, "k%d", i);
        entry e = {{k, 2}, {v, sizeof v}, (uint64_t)i + 1, REC_PUT};
        if (sst_add(w, &e)) return 1;
    }
    file_meta meta;
    if (sst_finish(w, &meta)) return 1;
    b.len = 0;
    buf_u8(&b, 0), buf_u8(&b, 1), buf_add(&b, "k8", 2);
    if (read_file(dir, "000001.sst", &one)) return 1;
    buf_add(&b, one.data, one.len);
    save(argv[1], "sstable", &b);
    return 0;
}
