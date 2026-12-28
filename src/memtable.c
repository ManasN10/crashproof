#include "memtable.h"

#include <stdlib.h>

#define MAX_HEIGHT 12
#define CHUNK (64u << 10)

struct mem_node {
    entry e;
    _Atomic(mem_node *) next[];
};

typedef struct chunk {
    struct chunk *prev;
    _Alignas(max_align_t) uint8_t data[];
} chunk;

struct memtable {
    _Atomic int refs;
    _Atomic size_t bytes, count;
    chunk *chunks;
    size_t used, room;
    uint32_t rng;
    mem_node *head;
};

static void *arena(memtable *m, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (m->room - m->used < n) {
        size_t size = n > CHUNK / 4 ? n : CHUNK;
        chunk *c = xmalloc(sizeof *c + size);
        c->prev = m->chunks;
        m->chunks = c;
        m->used = 0;
        m->room = size;
    }
    void *p = m->chunks->data + m->used;
    m->used += n;
    return p;
}

static mem_node *new_node(memtable *m, int height) {
    mem_node *n = arena(m, sizeof *n + (size_t)height * sizeof n->next[0]);
    memset(n, 0, sizeof *n);
    for (int i = 0; i < height; i++) atomic_init(&n->next[i], NULL);
    return n;
}

memtable *mem_new(void) {
    memtable *m = xcalloc(1, sizeof *m);
    m->refs = 1;
    m->rng = 0x9e3779b9u;
    m->head = new_node(m, MAX_HEIGHT);
    return m;
}

void mem_ref(memtable *m) { atomic_fetch_add(&m->refs, 1); }

void mem_unref(memtable *m) {
    if (!m || atomic_fetch_sub(&m->refs, 1) != 1) return;
    while (m->chunks) {
        chunk *prev = m->chunks->prev;
        free(m->chunks);
        m->chunks = prev;
    }
    free(m);
}

size_t mem_bytes(const memtable *m) { return m->bytes; }
size_t mem_count(const memtable *m) { return m->count; }

static mem_node *after(const mem_node *n, int level) {
    return atomic_load_explicit(&n->next[level], memory_order_acquire);
}

/* Is a before (key, seq) in list order? */
static bool before(const entry *a, slice key, uint64_t seq) {
    int c = slice_cmp(a->key, key);
    return c < 0 || (c == 0 && a->seq > seq);
}

/* The first node not before (key, seq). It must be the very node the walk
 * stopped at: loading the link again could return a node added since then. */
static mem_node *find(const memtable *m, slice key, uint64_t seq, mem_node **prev) {
    mem_node *n = m->head, *x = NULL;
    for (int level = MAX_HEIGHT - 1; level >= 0; level--) {
        while ((x = after(n, level)) && before(&x->e, key, seq)) n = x;
        if (prev) prev[level] = n;
    }
    return x;
}

void mem_add(memtable *m, const entry *e) {
    mem_node *prev[MAX_HEIGHT];
    find(m, e->key, e->seq, prev);
    int height = 1;
    while (height < MAX_HEIGHT) {
        m->rng ^= m->rng << 13;
        m->rng ^= m->rng >> 17;
        m->rng ^= m->rng << 5;
        if (m->rng & 3) break;
        height++;
    }
    mem_node *n = new_node(m, height);
    uint8_t *p = arena(m, e->key.len + e->val.len);
    memcpy(p, e->key.data, e->key.len);
    if (e->val.len) memcpy(p + e->key.len, e->val.data, e->val.len);
    n->e = (entry){{p, e->key.len}, {p + e->key.len, e->val.len}, e->seq, e->type};
    for (int i = 0; i < height; i++) {
        atomic_store_explicit(&n->next[i], after(prev[i], i), memory_order_relaxed);
        atomic_store_explicit(&prev[i]->next[i], n, memory_order_release);
    }
    atomic_fetch_add(&m->bytes, e->key.len + e->val.len + sizeof *n);
    atomic_fetch_add(&m->count, 1);
}

bool mem_get(const memtable *m, slice key, uint64_t seq, entry *out) {
    mem_node *n = find(m, key, seq, NULL);
    if (!n || slice_cmp(n->e.key, key) != 0) return false;
    *out = n->e;
    return true;
}

const mem_node *mem_seek(const memtable *m, slice key) {
    return key.len ? find(m, key, UINT64_MAX, NULL) : after(m->head, 0);
}

const mem_node *mem_next(const mem_node *n) { return after(n, 0); }
const entry *mem_entry(const mem_node *n) { return &n->e; }
