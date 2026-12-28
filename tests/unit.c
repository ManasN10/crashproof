/* Unit and recovery tests. Built with the test hooks so io_fail can make
 * chosen system calls fail. Usage: unit [quick|threads] */
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "bloom.h"
#include "crashproof.h"
#include "io.h"
#include "manifest.h"
#include "sync.h"
#include "wal.h"

#define CHECK(x)                                                            \
    do {                                                                    \
        if (!(x)) {                                                         \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
            abort();                                                        \
        }                                                                   \
    } while (0)

static char base[64];
static int quick;

static slice S(const char *s) { return (slice){s, strlen(s)}; }

static void wipe(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (e->d_name[0] != '.') unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

static const char *fresh(const char *name) {
    static char dir[128];
    snprintf(dir, sizeof dir, "%s/%s", base, name);
    wipe(dir);
    return dir;
}

static void write_file(const char *dir, const char *name, const void *p, size_t n) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    CHECK(f && (!n || fwrite(p, 1, n, f) == n) && fclose(f) == 0);
}

static void copy_dir(const char *from, const char *to) {
    wipe(to);
    CHECK(mkdir(to, 0755) == 0);
    DIR *d = opendir(from);
    CHECK(d);
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] == '.') continue;
        buf b = {0};
        CHECK(read_file(from, e->d_name, &b) == 0);
        write_file(to, e->d_name, b.data, b.len);
        buf_free(&b);
    }
    closedir(d);
}

static int find_file(const char *dir, const char *suffix, char out[64]) {
    DIR *d = opendir(dir);
    int n = 0;
    CHECK(d);
    for (struct dirent *e; (e = readdir(d));) {
        size_t len = strlen(e->d_name), s = strlen(suffix);
        if (len < s || len >= 64 || strcmp(e->d_name + len - s, suffix) != 0) continue;
        memcpy(out, e->d_name, len + 1);
        n++;
    }
    closedir(d);
    return n;
}

static void expect(db_t *db, const char *key, const char *want) {
    buf b = {0};
    int rc = db_get(db, S(key), &b);
    if (!want) CHECK(rc == CP_NOTFOUND);
    else CHECK(rc == CP_OK && b.len == strlen(want) && (!b.len || !memcmp(b.data, want, b.len)));
    buf_free(&b);
}

static int count_cb(slice k, slice v, void *arg) {
    (void)k, (void)v;
    ++*(int *)arg;
    return 0;
}

static int count(db_t *db) {
    int n = 0;
    CHECK(db_scan(db, S(""), S(""), count_cb, &n) == CP_OK);
    return n;
}

/* ---- parts ---- */

static void test_crc(void) {
    CHECK(crc32c(0, "123456789", 9) == 0xe3069283u); /* the published check value */
    uint8_t zero[32] = {0};
    CHECK(crc32c(0, zero, 32) == 0x8a9136aau); /* RFC 3720 */
    CHECK(crc32c(crc32c(0, "1234", 4), "56789", 5) == 0xe3069283u);
}

static int count_entry(const entry *e, void *arg) {
    (void)e;
    ++*(int *)arg;
    return 0;
}

static int replay(const uint8_t *p, size_t n, uint64_t first, wal_replay_result *r, int *seen) {
    *r = (wal_replay_result){.next_seq = first};
    *seen = 0;
    return wal_replay(p, n, r, count_entry, seen);
}

static void test_wal(void) {
    buf b = {0};
    size_t end[4] = {0};
    op one = {false, S("alpha"), S("one")};
    op del = {true, S("alpha"), S("ignored")};
    op many[3] = {{false, S("a"), S("1")}, {true, S("b"), S("")}, {false, S("c"), S("")}};
    wal_encode(&b, 7, &one, 1, true);
    end[1] = b.len;
    wal_encode(&b, 8, &del, 1, false);
    end[2] = b.len;
    wal_encode(&b, 9, many, 3, true);
    end[3] = b.len;
    wal_replay_result r;
    int seen;
    CHECK(replay(b.data, b.len, 7, &r, &seen) == CP_OK && seen == 5 && r.next_seq == 12 && !r.torn);
    CHECK(replay(b.data, b.len, 6, &r, &seen) == CP_CORRUPT); /* a gap in the sequence */
    /* Every length a crash could leave: whole records before the cut, no more. */
    for (size_t n = 0; n < b.len; n++) {
        int whole = n >= end[2] ? 2 : n >= end[1] ? 1 : 0;
        CHECK(replay(b.data, n, 7, &r, &seen) == CP_OK);
        CHECK(seen == whole && r.good_bytes == end[whole] && r.torn == (n != end[whole]));
    }
    /* A damaged byte: the first group has a later group behind it, so that is
     * corruption. In the last group it cannot be told from a torn write. */
    for (size_t i = 0; i < b.len; i++) {
        b.data[i] ^= 0x41;
        int rc = replay(b.data, b.len, 7, &r, &seen);
        if (i < end[2]) CHECK(rc == CP_CORRUPT);
        else CHECK(rc == CP_OK && seen == 2 && r.torn);
        b.data[i] ^= 0x41;
    }
    buf_free(&b);
}

static void test_memtable(void) {
    memtable *m = mem_new();
    char k[16];
    for (int i = 0; i < 2000; i++) {
        snprintf(k, sizeof k, "%04d", i * 7919 % 1000);
        entry e = {S(k), S(k), (uint64_t)i + 1, REC_PUT};
        mem_add(m, &e);
    }
    CHECK(mem_count(m) == 2000);
    const mem_node *prev = NULL;
    for (const mem_node *n = mem_seek(m, S("")); n; prev = n, n = mem_next(n)) {
        if (!prev) continue;
        int c = slice_cmp(mem_entry(prev)->key, mem_entry(n)->key);
        CHECK(c < 0 || (c == 0 && mem_entry(prev)->seq > mem_entry(n)->seq));
    }
    entry e;
    CHECK(mem_get(m, S("0000"), 2000, &e) && e.seq == 1001);
    CHECK(mem_get(m, S("0000"), 1000, &e) && e.seq == 1);
    CHECK(!mem_get(m, S("0000"), 0, &e) && !mem_get(m, S("zz"), 2000, &e));
    mem_unref(m);
}

static void *insert_before(void *arg) {
    char k[16];
    for (int i = 0; i < 20000; i++) {
        snprintf(k, sizeof k, "a%05d", i);
        entry e = {S(k), S(""), (uint64_t)i + 2, REC_PUT};
        mem_add(arg, &e);
    }
    return NULL;
}

/* A key must stay visible while others are added right in front of it. */
static void test_memtable_race(void) {
    for (int round = 0; round < (quick ? 1 : 20); round++) {
        memtable *m = mem_new();
        entry e = {S("b"), S("here"), 1, REC_PUT}, got;
        mem_add(m, &e);
        cp_thread t;
        CHECK(!cp_thread_start(&t, insert_before, m));
        while (mem_count(m) < 20000) CHECK(mem_get(m, S("b"), 1, &got));
        cp_thread_join(t);
        mem_unref(m);
    }
}

static void test_bloom(void) {
    enum { COUNT = 10000 };
    uint64_t *h = malloc(COUNT * sizeof *h);
    char k[32];
    for (int i = 0; i < COUNT; i++) snprintf(k, sizeof k, "in-%d", i), h[i] = bloom_hash(S(k));
    buf b = {0};
    bloom_build(&b, h, COUNT);
    int wrong = 0;
    for (int i = 0; i < COUNT; i++) {
        CHECK(bloom_maybe(b.data, b.len, h[i]));
        snprintf(k, sizeof k, "out-%d", i);
        wrong += bloom_maybe(b.data, b.len, bloom_hash(S(k)));
    }
    CHECK(wrong < COUNT * 2 / 100);
    buf_free(&b);
    free(h);
}

static void test_sstable(void) {
    const char *dir = fresh("sst");
    CHECK(io_mkdir(dir) == 0);
    sst_builder *w;
    CHECK(sst_begin(&w, dir, 3, 0) == 0);
    char k[16], v[300];
    memset(v, 'v', sizeof v);
    for (int i = 0; i < 500; i++) {
        snprintf(k, sizeof k, "%05d", i * 2);
        entry e = {S(k), {v, (size_t)(i % 300)}, (uint64_t)i + 1, i % 5 ? REC_PUT : REC_DELETE};
        CHECK(sst_add(w, &e) == 0);
    }
    file_meta meta;
    CHECK(sst_finish(w, &meta) == 0);
    sst *s;
    CHECK(sst_open(&s, dir, &meta) == CP_OK && s->n_entries == 500 && s->n_blocks > 5);
    buf block = {0};
    for (int i = 0; i < 1001; i++) {
        entry e;
        bool found;
        snprintf(k, sizeof k, "%05d", i);
        CHECK(sst_get(s, S(k), bloom_hash(S(k)), &block, &e, &found) == CP_OK);
        CHECK(found == (i % 2 == 0 && i < 1000));
        if (found) CHECK(e.val.len == (size_t)(i / 2 % 300) && e.seq == (uint64_t)i / 2 + 1);
    }
    buf_free(&block);
    sst_unref(s);
    free(meta.keys);
}

/* ---- the store ---- */

static void test_basic(void) {
    const char *dir = fresh("basic");
    db_t *db, *other;
    CHECK(db_open(&db, dir, NULL) == CP_OK);
    CHECK(db_open(&other, dir, NULL) == CP_LOCKED);
    CHECK(db_put(db, S(""), S("x")) == CP_INVALID);
    CHECK(db_put(db, S("a"), S("1")) == CP_OK);
    CHECK(db_put(db, S("a"), S("2")) == CP_OK);
    CHECK(db_put(db, S("empty"), S("")) == CP_OK);
    expect(db, "a", "2");
    expect(db, "empty", "");
    CHECK(db_delete(db, S("a")) == CP_OK && db_delete(db, S("never")) == CP_OK);
    expect(db, "a", NULL);
    op ops[] = {{false, S("b"), S("1")}, {false, S("b"), S("2")}, {true, S("empty"), S("")}};
    CHECK(db_batch(db, ops, 3) == CP_OK);
    expect(db, "b", "2");
    CHECK(count(db) == 1);
    CHECK(db_close(db) == CP_OK);
    CHECK(db_open(&db, dir, NULL) == CP_OK);
    expect(db, "b", "2");
    expect(db, "empty", NULL);
    CHECK(count(db) == 1);
    CHECK(db_close(db) == CP_OK);
    uint64_t files, records;
    CHECK(db_check(dir, &files, &records) == CP_OK && files >= 3);
}

typedef struct {
    char (*model)[16];
    int next, limit;
} walk;

static int walk_cb(slice k, slice v, void *arg) {
    walk *w = arg;
    char key[16];
    while (w->next < w->limit && !w->model[w->next][0]) w->next++;
    CHECK(w->next < w->limit);
    snprintf(key, sizeof key, "%04d", w->next);
    CHECK(k.len == 4 && !memcmp(k.data, key, 4));
    CHECK(v.len == strlen(w->model[w->next]) && !memcmp(v.data, w->model[w->next], v.len));
    w->next++;
    return 0;
}

/* Random work against an in-memory model, across flushes, merges and reopens. */
static void test_model(bool inline_work) {
    enum { KEYS = 400 };
    static char model[KEYS][16];
    memset(model, 0, sizeof model);
    const char *dir = fresh("model");
    db_opts o = {
        .memtable_bytes = 3000, .file_bytes = 4000, .l0_trigger = 3, .inline_work = inline_work};
    db_t *db;
    CHECK(db_open(&db, dir, &o) == CP_OK);
    srand(1);
    int steps = quick ? 1500 : 12000;
    for (int i = 0; i < steps; i++) {
        int k = rand() % KEYS, what = rand() % 100;
        char key[16], val[16];
        snprintf(key, sizeof key, "%04d", k);
        snprintf(val, sizeof val, "v%d", i);
        if (what < 45) {
            CHECK(db_put(db, S(key), S(val)) == CP_OK);
            memcpy(model[k], val, sizeof val);
        } else if (what < 65) {
            CHECK(db_delete(db, S(key)) == CP_OK);
            model[k][0] = 0;
        } else if (what < 98) {
            expect(db, key, model[k][0] ? model[k] : NULL);
        } else if (what < 99) {
            char to[16];
            int end = k + rand() % (KEYS - k + 1);
            snprintf(to, sizeof to, "%04d", end);
            walk w = {model, k, end};
            CHECK(db_scan(db, S(key), S(to), walk_cb, &w) == CP_OK);
            while (w.next < end && !model[w.next][0]) w.next++;
            CHECK(w.next == end);
        } else if (rand() % 4 == 0) {
            CHECK(db_close(db) == CP_OK);
            CHECK(db_check(dir, NULL, NULL) == CP_OK);
            CHECK(db_open(&db, dir, &o) == CP_OK);
        }
    }
    walk w = {model, 0, KEYS};
    CHECK(db_scan(db, S(""), S(""), walk_cb, &w) == CP_OK);
    CHECK(db_close(db) == CP_OK);
}

/* ---- damage ---- */

/* Opens a possibly damaged store in a child, so a crash is seen and not fatal.
 * Returns 0 if it opened with exactly `keys` keys, 1 if it opened with fewer,
 * 2 if it refused. */
static int try_open(const char *dir, int keys) {
    pid_t pid = fork();
    if (pid == 0) {
        db_t *db;
        int n = 0, out = 2;
        db_opts o = {.inline_work = true};
        int rc = db_open(&db, dir, &o);
        if (rc == CP_OK) {
            rc = db_scan(db, S(""), S(""), count_cb, &n);
            out = rc ? 2 : n == keys ? 0 : 1;
            db_close(db);
        }
        CHECK(rc == CP_OK || rc == CP_CORRUPT);
        _exit(out);
    }
    int status;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
    CHECK(WEXITSTATUS(status) <= 2);
    return WEXITSTATUS(status);
}

/* Damage every byte of one file in turn. Opening must work or refuse. Only the
 * tail of the last log may lose records quietly; other files must refuse. */
static void damage_each(const char *good, const char *suffix, int keys) {
    char name[64], bad[128];
    snprintf(bad, sizeof bad, "%s/bad", base);
    CHECK(find_file(good, suffix, name) == 1);
    buf b = {0};
    CHECK(read_file(good, name, &b) == 0);
    int counts[3] = {0};
    size_t step = quick ? 1 + b.len / 40 : 1;
    for (size_t i = 0; i < b.len; i += step) {
        copy_dir(good, bad);
        b.data[i] ^= 0xff;
        write_file(bad, name, b.data, b.len);
        b.data[i] ^= 0xff;
        counts[try_open(bad, keys)]++;
    }
    for (size_t n = 0; n < b.len; n += step) {
        copy_dir(good, bad);
        write_file(bad, name, b.data, n);
        int r = try_open(bad, keys);
        if (strcmp(suffix, ".wal") != 0) CHECK(r == 2);
        else CHECK(r != 2);
    }
    if (strcmp(suffix, ".wal") != 0) CHECK(counts[0] == 0 && counts[1] == 0);
    else CHECK(counts[2] > 0 && counts[0] == 0);
    buf_free(&b);
    wipe(bad);
}

static void test_damage(void) {
    char dir[128];
    snprintf(dir, sizeof dir, "%s", fresh("good"));
    db_t *db;
    db_opts o = {.inline_work = true};
    char k[16];
    for (int round = 0; round < 2; round++) { /* the first round ends up in a sorted file */
        CHECK(db_open(&db, dir, &o) == CP_OK);
        for (int i = 0; i < 4; i++) {
            snprintf(k, sizeof k, "k%d%d", round, i);
            CHECK(db_put(db, S(k), S("some value")) == CP_OK);
        }
        CHECK(db_close(db) == CP_OK);
    }
    damage_each(dir, ".wal", 8);
    damage_each(dir, ".sst", 8);
    damage_each(dir, "MANIFEST", 8);

    /* Missing files must be reported, never treated as an empty store. */
    char bad[128], path[300], name[64];
    snprintf(bad, sizeof bad, "%s/bad", base);
    for (int i = 0; i < 2; i++) {
        const char *suffix = i ? "MANIFEST" : ".sst";
        copy_dir(dir, bad);
        CHECK(find_file(bad, suffix, name) == 1);
        snprintf(path, sizeof path, "%s/%s", bad, name);
        CHECK(unlink(path) == 0);
        CHECK(try_open(bad, 8) == 2);
    }
    wipe(bad);
}

/* ---- failing system calls ---- */

static void test_sync_error(void) {
    const char *dir = fresh("syncerr");
    db_t *db;
    db_opts o = {.inline_work = true};
    CHECK(db_open(&db, dir, &o) == CP_OK);
    CHECK(db_put(db, S("a"), S("1")) == CP_OK);
    io_fail(IO_SYNC, 1, EIO, 0);
    CHECK(db_put(db, S("b"), S("2")) == CP_ERR_IO);
    /* The next sync would succeed, but the store must not try. */
    CHECK(db_put(db, S("c"), S("3")) == CP_READONLY);
    expect(db, "a", "1");
    expect(db, "b", NULL);
    CHECK(db_close(db) == CP_OK);
    CHECK(db_open(&db, dir, &o) == CP_OK);
    expect(db, "a", "1");
    CHECK(db_put(db, S("c"), S("3")) == CP_OK);
    CHECK(db_close(db) == CP_OK);
}

static void test_disk_full(void) {
    const char *dir = fresh("full");
    db_t *db;
    CHECK(db_open(&db, dir, NULL) == CP_OK);
    CHECK(db_put(db, S("a"), S("1")) == CP_OK);
    io_fail(IO_WRITE, 1, ENOSPC, 1);
    CHECK(db_put(db, S("b"), S("a longer value than the next one")) == CP_NOSPACE);
    CHECK(db_put(db, S("b"), S("2")) == CP_NOSPACE);
    expect(db, "a", "1");
    expect(db, "b", NULL);
    io_fail(IO_WRITE, 0, 0, 0);
    CHECK(db_put(db, S("c"), S("3")) == CP_OK); /* space came back */
    CHECK(db_close(db) == CP_OK);
    CHECK(db_open(&db, dir, NULL) == CP_OK);
    expect(db, "a", "1");
    expect(db, "b", NULL);
    expect(db, "c", "3");
    /* If the partial record can't be removed, writing has to stop. */
    io_fail(IO_WRITE, 1, ENOSPC, 0);
    CHECK(db_put(db, S("d"), S("4")) == CP_NOSPACE);
    CHECK(db_close(db) == CP_OK);
}

/* Fail each call of each kind in turn during a run with flushes and merges.
 * Whatever fails, confirmed writes stay readable, now and after reopening. */
static void test_fail_everywhere(void) {
    static const int kinds[] = {IO_WRITE, IO_SYNC, IO_RENAME, IO_CREATE};
    for (int k = 0; k < 4; k++) {
        for (int nth = 1; nth < (quick ? 12 : 90); nth++) {
            for (int background = 0; background < (quick ? 1 : 2); background++) {
                const char *dir = fresh("failing");
                db_opts o = {.memtable_bytes = 1500,
                             .file_bytes = 2000,
                             .l0_trigger = 2,
                             .inline_work = !background};
                db_t *db;
                bool ok[60] = {false};
                char key[16];
                CHECK(db_open(&db, dir, &o) == CP_OK);
                io_fail((enum io_kind)kinds[k], nth, kinds[k] == IO_SYNC ? EIO : ENOSPC, 0);
                for (int i = 0; i < 60; i++) {
                    snprintf(key, sizeof key, "k%02d", i);
                    ok[i] =
                        db_put(db, S(key), S("0123456789012345678901234567890123456789")) == CP_OK;
                }
                for (int again = 0; again < 2; again++) {
                    for (int i = 0; i < 60; i++) {
                        buf b = {0};
                        snprintf(key, sizeof key, "k%02d", i);
                        int rc = db_get(db, S(key), &b);
                        if (ok[i]) CHECK(rc == CP_OK && b.len == 40);
                        else CHECK(rc == CP_OK || rc == CP_NOTFOUND);
                        buf_free(&b);
                    }
                    CHECK(db_close(db) == CP_OK);
                    io_fail(IO_WRITE, 0, 0, 0);
                    if (!again) CHECK(db_open(&db, dir, &o) == CP_OK);
                }
            }
        }
    }
}

/* ---- threads ---- */

typedef struct {
    db_t *db;
    int id;
} worker;

static void *writer_main(void *arg) {
    worker *w = arg;
    char k[32], v[32];
    for (int i = 0; i < (quick ? 100 : 600); i++) {
        snprintf(k, sizeof k, "t%d-%d", w->id, i % 50);
        snprintf(v, sizeof v, "%d", i);
        op pair[2] = {{false, S(k), S(v)}, {false, S("shared-a"), S(v)}};
        CHECK(db_batch(w->db, pair, 2) == CP_OK);
        expect(w->db, k, v); /* a confirmed write is visible at once */
    }
    return NULL;
}

static void *reader_main(void *arg) {
    worker *w = arg;
    for (int i = 0; i < (quick ? 20 : 150); i++) count(w->db);
    return NULL;
}

static void test_threads(bool group) {
    const char *dir = fresh("threads");
    db_opts o = {
        .memtable_bytes = 20000, .file_bytes = 10000, .l0_trigger = 2, .no_group_commit = !group};
    worker w = {NULL, 0}, ws[6];
    CHECK(db_open(&w.db, dir, &o) == CP_OK);
    pthread_t t[6];
    for (int i = 0; i < 6; i++) {
        ws[i] = (worker){w.db, i};
        CHECK(!pthread_create(&t[i], NULL, i < 5 ? writer_main : reader_main, &ws[i]));
    }
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    CHECK(count(w.db) == 5 * 50 + 1);
    CHECK(db_close(w.db) == CP_OK);
    CHECK(db_open(&w.db, dir, &o) == CP_OK);
    CHECK(count(w.db) == 5 * 50 + 1);
    CHECK(db_close(w.db) == CP_OK);
}

int main(int argc, char **argv) {
    bool only_threads = argc > 1 && !strcmp(argv[1], "threads");
    quick = argc > 1 && !strcmp(argv[1], "quick");
    snprintf(base, sizeof base, "%s/cp-unit-XXXXXX",
             access("/dev/shm", W_OK) ? "/tmp" : "/dev/shm");
    CHECK(mkdtemp(base));
#define RUN(t) (t, printf("ok %s\n", #t), fflush(stdout))
    if (!only_threads) {
        RUN(test_crc());
        RUN(test_wal());
        RUN(test_memtable());
        RUN(test_bloom());
        RUN(test_sstable());
        RUN(test_basic());
        RUN(test_model(true));
        RUN(test_damage());
        RUN(test_sync_error());
        RUN(test_disk_full());
        RUN(test_fail_everywhere());
    }
    RUN(test_memtable_race());
    RUN(test_model(false));
    RUN(test_threads(true));
    RUN(test_threads(false));
    static const char *left[] = {"sst",     "basic", "model",   "good",
                                 "syncerr", "full",  "failing", "threads"};
    for (size_t i = 0; i < sizeof left / sizeof *left; i++) fresh(left[i]);
    CHECK(rmdir(base) == 0);
    return 0;
}
