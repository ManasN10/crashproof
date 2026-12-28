/* YCSB-style workloads against one store on a real disk.
 *
 *   ycsb DIR MIX WRITERS MODE SECONDS RECORDS
 *
 * MIX:  A 50% reads 50% updates | B 95/5 | C reads only | F read-modify-write 50% | W writes only
 * MODE: group (one sync for all waiting writers) | single (one sync each) | nosync (not durable)
 * Keys follow YCSB's zipfian choice with constant 0.99; values are 1,000 bytes.
 * Prints one line of JSON. */
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "crashproof.h"

#define VALUE 1000
#define MAX_SAMPLES 400000

typedef struct {
    int id;
    uint64_t rng, ops, writes;
    float *lat;
    size_t n_lat;
} client;

static db_t *db;
static char mix;
static uint64_t records;
static double zetan, eta, alpha;
static const double theta = 0.99;
static _Atomic int stop;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double uniform(uint64_t *r) {
    *r ^= *r << 13;
    *r ^= *r >> 7;
    *r ^= *r << 17;
    return (double)(*r >> 11) / 9007199254740992.0;
}

/* Gray et al., "Quickly generating billion-record synthetic databases". */
static uint64_t zipf(uint64_t *r) {
    double u = uniform(r), uz = u * zetan;
    if (uz < 1) return 0;
    if (uz < 1 + pow(0.5, theta)) return 1;
    uint64_t k = (uint64_t)((double)records * pow(eta * u - eta + 1, alpha));
    return k < records ? k : records - 1;
}

static slice key_of(char out[32], uint64_t rank) {
    /* Spread the popular keys over the key space. */
    uint64_t h = rank * 0x9e3779b97f4a7c15ull;
    return (slice){out, (size_t)snprintf(out, 32, "user%020llu", (unsigned long long)h)};
}

static void check(int rc) {
    if (rc == CP_OK || rc == CP_NOTFOUND) return;
    fprintf(stderr, "ycsb: %s\n", db_strerror(rc));
    exit(1);
}

static void *client_main(void *arg) {
    client *c = arg;
    char k[32], v[VALUE];
    memset(v, 'a' + c->id % 26, sizeof v);
    buf got = {0};
    while (!stop) {
        slice key = key_of(k, zipf(&c->rng));
        double p = uniform(&c->rng), start = now();
        bool read = mix == 'C' || (mix != 'W' && (mix == 'F' || p < (mix == 'B' ? 0.95 : 0.5)));
        bool write = !read || (mix == 'F' && p < 0.5);
        if (read) check(db_get(db, key, &got));
        if (write) {
            memcpy(v, &c->ops, sizeof c->ops);
            check(db_put(db, key, (slice){v, sizeof v}));
            c->writes++;
            if (c->n_lat < MAX_SAMPLES) c->lat[c->n_lat++] = (float)((now() - start) * 1e6);
        }
        c->ops++;
    }
    buf_free(&got);
    return NULL;
}

static int by_value(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    if (argc != 7) return 2;
    mix = argv[2][0];
    int n = atoi(argv[3]);
    double seconds = atof(argv[5]);
    records = strtoull(argv[6], NULL, 10);
    db_opts o = {.unsafe_no_sync = true};
    char k[32], v[VALUE];
    memset(v, 'x', sizeof v);
    check(db_open(&db, argv[1], &o)); /* load without syncs, then reopen for the test */
    for (uint64_t i = 0; i < records; i++) check(db_put(db, key_of(k, i), (slice){v, sizeof v}));
    check(db_close(db));
    o = (db_opts){.no_group_commit = !strcmp(argv[4], "single"),
                  .unsafe_no_sync = !strcmp(argv[4], "nosync")};
    check(db_open(&db, argv[1], &o));

    double zeta2 = 1 + pow(0.5, theta);
    for (uint64_t i = 1; i <= records; i++) zetan += 1 / pow((double)i, theta);
    alpha = 1 / (1 - theta);
    eta = (1 - pow(2.0 / (double)records, 1 - theta)) / (1 - zeta2 / zetan);

    client *c = calloc((size_t)n, sizeof *c);
    pthread_t *t = calloc((size_t)n, sizeof *t);
    for (int i = 0; i < n; i++) {
        c[i] = (client){.id = i, .rng = 0x9e3779b97f4a7c15ull * (uint64_t)(i + 1)};
        c[i].lat = malloc(MAX_SAMPLES * sizeof(float));
    }
    double start = now();
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, client_main, &c[i]);
    struct timespec nap = {(time_t)seconds, (long)((seconds - floor(seconds)) * 1e9)};
    nanosleep(&nap, NULL);
    stop = 1;
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    double took = now() - start;
    uint64_t ops = 0, writes = 0;
    size_t samples = 0;
    float *all = malloc((size_t)n * MAX_SAMPLES * sizeof(float));
    for (int i = 0; i < n; i++) {
        ops += c[i].ops, writes += c[i].writes;
        memcpy(all + samples, c[i].lat, c[i].n_lat * sizeof(float));
        samples += c[i].n_lat;
    }
    qsort(all, samples, sizeof *all, by_value);
    check(db_close(db));
    printf("{\"mix\": \"%c\", \"writers\": %d, \"mode\": \"%s\", \"ops_per_s\": %.0f, "
           "\"writes_per_s\": %.0f, \"write_p50_us\": %.0f, \"write_p99_us\": %.0f}\n",
           mix, n, argv[4], (double)ops / took, (double)writes / took,
           samples ? all[samples / 2] : 0, samples ? all[samples * 99 / 100] : 0);
    return 0;
}
