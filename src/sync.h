/* Locks and threads. A normal build uses pthreads directly. Test builds can
 * turn on a scheduler that runs one thread at a time and picks the next one
 * from a seed, so a run with many threads can be repeated exactly. */
#ifndef CP_SYNC_H
#define CP_SYNC_H

#include <pthread.h>

#ifndef CP_HOOKS
typedef pthread_mutex_t cp_mutex;
typedef pthread_cond_t cp_cond;
typedef pthread_t cp_thread;
#define cp_mutex_init(m) pthread_mutex_init(m, NULL)
#define cp_mutex_destroy pthread_mutex_destroy
#define cp_lock pthread_mutex_lock
#define cp_unlock pthread_mutex_unlock
#define cp_cond_init(c) pthread_cond_init(c, NULL)
#define cp_cond_destroy pthread_cond_destroy
#define cp_wait pthread_cond_wait
#define cp_signal pthread_cond_signal
#define cp_broadcast pthread_cond_broadcast
#define cp_thread_start(t, fn, arg) pthread_create(t, NULL, fn, arg)
#define cp_thread_join(t) pthread_join(t, NULL)
#else
#include <stdint.h>
struct sched_thread;
typedef struct {
    pthread_mutex_t real;
    struct sched_thread *owner;
} cp_mutex;
typedef struct {
    pthread_cond_t real;
} cp_cond;
typedef struct {
    pthread_t real;
    struct sched_thread *t;
} cp_thread;
void cp_mutex_init(cp_mutex *);
void cp_mutex_destroy(cp_mutex *);
void cp_lock(cp_mutex *);
void cp_unlock(cp_mutex *);
void cp_cond_init(cp_cond *);
void cp_cond_destroy(cp_cond *);
void cp_wait(cp_cond *, cp_mutex *);
void cp_signal(cp_cond *);
void cp_broadcast(cp_cond *);
int cp_thread_start(cp_thread *, void *(*fn)(void *), void *arg);
void cp_thread_join(cp_thread);
/* Call from the main thread before any of the above. */
void sched_on(uint64_t seed);
/* A point where another thread may take over. No effect if the scheduler is off. */
void sched_yield_point(void);
#endif
#endif
