/* The repeatable scheduler for test builds: see src/sync.h. Exactly one thread
 * runs at a time. It hands over at lock operations and disk calls, to a thread
 * chosen by a seeded generator. If no thread can run, that is a deadlock, and
 * the process says so. */
#include <stdio.h>
#include <stdlib.h>

#include "sync.h"

typedef struct sched_thread {
    pthread_cond_t turn;
    const void *blocked_on; /* a mutex, condition or thread; NULL if it can run */
    int done;
    void *(*fn)(void *);
    void *arg;
    struct sched_thread *next;
} sched_thread;

static int on;
static uint64_t rng;
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static sched_thread *all, *current;
static _Thread_local sched_thread *self;

static uint32_t draw(uint32_t n) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)((rng >> 16) % n);
}

static void add(sched_thread *t) {
    sched_thread **p = &all;
    while (*p) p = &(*p)->next;
    *p = t;
}

/* Pick the next thread and wait until it is this one's turn again. */
static void hand_over(int leaving) {
    uint32_t n = 0;
    for (sched_thread *t = all; t; t = t->next) n += !t->done && !t->blocked_on;
    if (!n) {
        fputs("deadlock: no thread can run\n", stderr);
        abort();
    }
    uint32_t pick = draw(n);
    sched_thread *t = all;
    for (;; t = t->next)
        if (!t->done && !t->blocked_on && pick-- == 0) break;
    current = t;
    if (t == self) return;
    pthread_cond_signal(&t->turn);
    while (!leaving && current != self) pthread_cond_wait(&self->turn, &gate);
}

static void block(const void *what) {
    self->blocked_on = what;
    hand_over(0);
}

static void wake(const void *what, int only_one) {
    for (sched_thread *t = all; t; t = t->next)
        if (t->blocked_on == what) {
            t->blocked_on = NULL;
            if (only_one) return;
        }
}

void sched_on(uint64_t seed) {
    rng = seed * 0x9e3779b97f4a7c15ull | 1;
    self = calloc(1, sizeof *self);
    if (!self) abort();
    pthread_cond_init(&self->turn, NULL);
    add(self);
    current = self;
    on = 1;
}

void sched_yield_point(void) {
    if (!on) return;
    pthread_mutex_lock(&gate);
    if (draw(3) == 0) hand_over(0);
    pthread_mutex_unlock(&gate);
}

void cp_mutex_init(cp_mutex *m) {
    pthread_mutex_init(&m->real, NULL);
    m->owner = NULL;
}
void cp_mutex_destroy(cp_mutex *m) { pthread_mutex_destroy(&m->real); }
void cp_cond_init(cp_cond *c) { pthread_cond_init(&c->real, NULL); }
void cp_cond_destroy(cp_cond *c) { pthread_cond_destroy(&c->real); }

static void take(cp_mutex *m) {
    while (m->owner) block(m);
    m->owner = self;
}

static void give(cp_mutex *m) {
    m->owner = NULL;
    wake(m, 0);
}

void cp_lock(cp_mutex *m) {
    if (!on) {
        pthread_mutex_lock(&m->real);
        return;
    }
    pthread_mutex_lock(&gate);
    if (draw(3) == 0) hand_over(0);
    take(m);
    pthread_mutex_unlock(&gate);
}

void cp_unlock(cp_mutex *m) {
    if (!on) {
        pthread_mutex_unlock(&m->real);
        return;
    }
    pthread_mutex_lock(&gate);
    give(m);
    pthread_mutex_unlock(&gate);
}

void cp_wait(cp_cond *c, cp_mutex *m) {
    if (!on) {
        pthread_cond_wait(&c->real, &m->real);
        return;
    }
    pthread_mutex_lock(&gate);
    give(m);
    block(c);
    take(m);
    pthread_mutex_unlock(&gate);
}

static void notify(cp_cond *c, int only_one) {
    pthread_mutex_lock(&gate);
    wake(c, only_one);
    pthread_mutex_unlock(&gate);
}

void cp_signal(cp_cond *c) {
    if (on) notify(c, 1);
    else pthread_cond_signal(&c->real);
}

void cp_broadcast(cp_cond *c) {
    if (on) notify(c, 0);
    else pthread_cond_broadcast(&c->real);
}

static void *trampoline(void *arg) {
    self = arg;
    pthread_mutex_lock(&gate);
    while (current != self) pthread_cond_wait(&self->turn, &gate);
    pthread_mutex_unlock(&gate);
    self->fn(self->arg);
    pthread_mutex_lock(&gate);
    self->done = 1;
    wake(self, 0);
    hand_over(1);
    pthread_mutex_unlock(&gate);
    return NULL;
}

int cp_thread_start(cp_thread *out, void *(*fn)(void *), void *arg) {
    if (!on) return pthread_create(&out->real, NULL, fn, arg);
    sched_thread *t = calloc(1, sizeof *t);
    if (!t) abort();
    pthread_cond_init(&t->turn, NULL);
    t->fn = fn;
    t->arg = arg;
    out->t = t;
    pthread_mutex_lock(&gate);
    add(t);
    int rc = pthread_create(&out->real, NULL, trampoline, t);
    if (rc) t->done = 1;
    pthread_mutex_unlock(&gate);
    return rc;
}

void cp_thread_join(cp_thread t) {
    if (on) {
        pthread_mutex_lock(&gate);
        while (!t.t->done) block(t.t);
        pthread_mutex_unlock(&gate);
    }
    pthread_join(t.real, NULL);
}
