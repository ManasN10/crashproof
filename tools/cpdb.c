/* cpdb: use a store from the command line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crashproof.h"
#include "wal.h"

static int usage(void) {
    fputs("usage: cpdb put DIR KEY VALUE\n"
          "       cpdb get DIR KEY\n"
          "       cpdb del DIR KEY\n"
          "       cpdb scan DIR [FROM [TO]]\n"
          "       cpdb check DIR        verify every checksum, change nothing\n"
          "       cpdb dump-wal FILE    list the records in one log file\n",
          stderr);
    return 2;
}

static int fail(int rc) {
    fprintf(stderr, "cpdb: %s\n", db_strerror(rc));
    return 1;
}

static slice S(const char *s) { return (slice){s, strlen(s)}; }

static void show(slice s) {
    const uint8_t *p = s.data;
    for (size_t i = 0; i < s.len; i++) {
        if (p[i] >= 32 && p[i] < 127 && p[i] != '\\') putchar(p[i]);
        else printf("\\x%02x", p[i]);
    }
}

static int print_pair(slice k, slice v, void *arg) {
    (void)arg;
    show(k), putchar('\t'), show(v), putchar('\n');
    return 0;
}

static int print_entry(const entry *e, void *arg) {
    (void)arg;
    printf("%llu %s ", (unsigned long long)e->seq, e->type == REC_DELETE ? "delete" : "put");
    show(e->key);
    if (e->type == REC_PUT) printf(" (%zu bytes)", e->val.len);
    putchar('\n');
    return 0;
}

static int dump_wal(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 1;
    }
    buf b = {0};
    uint8_t chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof chunk, f)) > 0;) {
        uint8_t *p = realloc(b.data, b.len + n);
        if (!p) abort();
        memcpy(p + b.len, chunk, n);
        b.data = p;
        b.len += n;
    }
    fclose(f);
    wal_record first;
    wal_replay_result r = {0};
    if (wal_decode(b.data, b.len, &first)) r.next_seq = first.seq;
    int rc = wal_replay(b.data, b.len, &r, print_entry, NULL);
    printf("%llu records, %zu of %zu bytes intact%s\n", (unsigned long long)r.records, r.good_bytes,
           b.len, r.torn ? ", torn tail" : "");
    buf_free(&b);
    return rc ? fail(rc) : 0;
}

int main(int argc, char **argv) {
    if (argc < 3) return usage();
    const char *cmd = argv[1], *dir = argv[2];
    if (!strcmp(cmd, "dump-wal")) return dump_wal(dir);
    if (!strcmp(cmd, "check")) {
        uint64_t files = 0, records = 0;
        int rc = db_check(dir, &files, &records);
        if (rc) return fail(rc);
        printf("ok: %llu files, %llu records\n", (unsigned long long)files,
               (unsigned long long)records);
        return 0;
    }
    int put = !strcmp(cmd, "put") && argc == 5, get = !strcmp(cmd, "get") && argc == 4;
    int del = !strcmp(cmd, "del") && argc == 4, scan = !strcmp(cmd, "scan") && argc <= 5;
    if (!put && !get && !del && !scan) return usage();
    db_t *db;
    int rc = db_open(&db, dir, NULL);
    if (rc) return fail(rc);
    if (put) rc = db_put(db, S(argv[3]), S(argv[4]));
    if (del) rc = db_delete(db, S(argv[3]));
    if (get) {
        buf b = {0};
        rc = db_get(db, S(argv[3]), &b);
        if (!rc) fwrite(b.data, 1, b.len, stdout), putchar('\n');
        buf_free(&b);
    }
    if (scan)
        rc = db_scan(db, S(argc > 3 ? argv[3] : ""), S(argc > 4 ? argv[4] : ""), print_pair, NULL);
    int closed = db_close(db);
    return rc || closed ? fail(rc ? rc : closed) : 0;
}
