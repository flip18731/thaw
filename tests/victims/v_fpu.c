/*
 * v_fpu: floating-point and vector registers must survive.
 *
 * Three threads keep running sums in registers inside tight loops: doubles
 * (SSE), long doubles (x87) and a small float vector. All values are whole
 * numbers, so every sum can be checked exactly against an integer count.
 * A freeze almost always lands inside one of the loops.
 */
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static volatile long rounds_d, rounds_ld, rounds_v;
static volatile int fails;

static void *sum_double(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "double");
    for (;;) {
        double acc = 0.0, step = 3.0;
        long n = 0;
        for (long i = 0; i < 20000000; i++) { acc += step; n++; }
        if (acc != 3.0 * (double)n) fails++;
        rounds_d++;
    }
    return NULL;
}

static void *sum_long_double(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "longdouble");
    for (;;) {
        long double acc = 0.0L, step = 7.0L;
        long n = 0;
        for (long i = 0; i < 20000000; i++) { acc += step; n++; }
        if (acc != 7.0L * (long double)n) fails++;
        rounds_ld++;
    }
    return NULL;
}

static void *sum_vector(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "vector");
    for (;;) {
        float a[8] = { 0 }, step[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
        long n = 0;
        for (long i = 0; i < 2000000; i++) {
            for (int k = 0; k < 8; k++) a[k] += step[k];
            n++;
        }
        for (int k = 0; k < 8; k++) if (a[k] != (float)((k + 1) * n)) fails++;
        rounds_v++;
    }
    return NULL;
}

int main(void) {
    pthread_t th;
    struct timespec ts = { 0, 500 * 1000000L };
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_create(&th, NULL, sum_double, NULL);
    pthread_create(&th, NULL, sum_long_double, NULL);
    pthread_create(&th, NULL, sum_vector, NULL);
    for (long tick = 1;; tick++) {
        printf("v_fpu pid=%d tick=%ld double=%ld longdouble=%ld vector=%ld fails=%d\n", (int)getpid(), tick, rounds_d,
               rounds_ld, rounds_v, fails);
        nanosleep(&ts, NULL);
    }
}
