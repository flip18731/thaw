/*
 * v_sync: threads that block in every common pthread way.
 *
 * A bounded queue with a producer and two consumers (mutex, condition
 * variables with and without timeout), a table behind a read-write lock,
 * thread-specific data, and a main thread that sits in pthread_join().
 * A "holder" keeps three kinds of mutex and a write lock locked almost all
 * the time while a "contender" queues up for them, so that a freeze finds
 * locks that are owned and threads that wait for them.
 * A reporter checks the invariants and prints one line every 500 ms.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define QMAX 8
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t nonempty = PTHREAD_COND_INITIALIZER, nonfull = PTHREAD_COND_INITIALIZER;
static long queue[QMAX], sum_in, sum_out, produced, consumed, timed_out;
static int qlen;
static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static long table[16], writes, reads;
static pthread_key_t key;
static __thread long tls_count;
static volatile int fails;

static void msleep(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void *producer(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "producer");
    for (;;) {
        pthread_mutex_lock(&m);
        while (qlen == QMAX) pthread_cond_wait(&nonfull, &m);
        queue[qlen++] = ++produced;
        sum_in += produced;
        pthread_cond_signal(&nonempty);
        pthread_mutex_unlock(&m);
        msleep(20);
    }
    return NULL;
}

static void *consumer(void *arg) {
    pthread_setname_np(pthread_self(), "consumer");
    for (;;) {
        pthread_mutex_lock(&m);
        while (qlen == 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 200 * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            int e = pthread_cond_timedwait(&nonempty, &m, &ts);
            if (e == ETIMEDOUT) timed_out++;
            else if (e != 0) fails++;
        }
        sum_out += queue[--qlen];
        consumed++;
        pthread_cond_signal(&nonfull);
        pthread_mutex_unlock(&m);
        /* thread-local and thread-specific data must stay with the thread */
        tls_count++;
        if (tls_count > 1 && (long)pthread_getspecific(key) != tls_count - 1) fails++;
        pthread_setspecific(key, (void *)tls_count);
        msleep(arg ? 55 : 35);
    }
    return NULL;
}

static void *writer(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "writer");
    for (;;) {
        pthread_rwlock_wrlock(&rw);
        for (int i = 0; i < 16; i++) table[i] = writes + 1;
        writes++;
        pthread_rwlock_unlock(&rw);
        msleep(50);
    }
    return NULL;
}

static void *reader(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "reader");
    for (;;) {
        pthread_rwlock_rdlock(&rw);
        for (int i = 1; i < 16; i++) if (table[i] != table[0]) fails++;
        reads++;
        pthread_rwlock_unlock(&rw);
        msleep(10);
    }
    return NULL;
}

/* Locks that are held across a freeze: normal, recursive (taken twice), error-checking, and a write lock. */
static pthread_mutex_t held[3];
static pthread_rwlock_t held_rw = PTHREAD_RWLOCK_INITIALIZER;
static volatile long handovers;
static long guarded;

static void *holder(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "holder");
    for (;;) {
        for (int i = 0; i < 3; i++) if (pthread_mutex_lock(&held[i]) != 0) fails++;
        if (pthread_mutex_lock(&held[1]) != 0) fails++;         /* recursive: a second time */
        if (pthread_rwlock_wrlock(&held_rw) != 0) fails++;
        long before = ++guarded;
        msleep(30);
        if (guarded != before) fails++;                          /* nobody else may get in */
        if (pthread_mutex_lock(&held[2]) != EDEADLK) fails++;   /* error-checking: still knows its owner */
        if (pthread_rwlock_unlock(&held_rw) != 0) fails++;
        if (pthread_mutex_unlock(&held[1]) != 0) fails++;
        for (int i = 2; i >= 0; i--) if (pthread_mutex_unlock(&held[i]) != 0) fails++;
        msleep(3);
    }
    return NULL;
}

static void *contender(void *arg) {
    int which = (int)(long)arg;
    pthread_setname_np(pthread_self(), "contender");
    for (;;) {
        if (which < 3) {
            if (pthread_mutex_lock(&held[which]) != 0) fails++;
            guarded++;
            if (pthread_mutex_unlock(&held[which]) != 0) fails++;
        } else {
            if (pthread_rwlock_rdlock(&held_rw) != 0) fails++;
            if (pthread_rwlock_unlock(&held_rw) != 0) fails++;
        }
        handovers++;
        msleep(1);
    }
    return NULL;
}

static void *reporter(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "reporter");
    for (;;) {
        long queued = 0;
        pthread_mutex_lock(&m);
        for (int i = 0; i < qlen; i++) queued += queue[i];
        if (produced != consumed + qlen || sum_in - sum_out != queued) fails++;
        printf("v_sync pid=%d produced=%ld consumed=%ld reads=%ld writes=%ld handovers=%ld timedout=%ld fails=%d\n", (int)getpid(),
               produced, consumed, reads, writes, handovers, timed_out, fails);
        pthread_mutex_unlock(&m);
        msleep(500);
    }
    return NULL;
}

int main(void) {
    pthread_t th, rep;
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_key_create(&key, NULL);
    pthread_create(&th, NULL, producer, NULL);
    pthread_create(&th, NULL, consumer, NULL);
    pthread_create(&th, NULL, consumer, (void *)1);
    pthread_create(&th, NULL, writer, NULL);
    pthread_create(&th, NULL, reader, NULL);
    pthread_create(&th, NULL, reader, NULL);
    pthread_mutexattr_t attr;
    for (int i = 0; i < 3; i++) {
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, i == 1 ? PTHREAD_MUTEX_RECURSIVE : i == 2 ? PTHREAD_MUTEX_ERRORCHECK : PTHREAD_MUTEX_NORMAL);
        pthread_mutex_init(&held[i], &attr);
    }
    pthread_create(&th, NULL, holder, NULL);
    for (long i = 0; i < 4; i++) pthread_create(&th, NULL, contender, (void *)i);
    pthread_create(&rep, NULL, reporter, NULL);
    pthread_join(rep, NULL);        /* the main thread waits here for good */
    return 0;
}
