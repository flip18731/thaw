/*
 * v_signal: signal state that can be carried over.
 *
 * SIGUSR1 is blocked everywhere and collected by a thread in sigwaitinfo();
 * the main thread queues numbered signals to its own process and expects
 * them in order. SIGHUP is ignored (the test sends one after the restore).
 * A queued signal that is still pending when the process is frozen is lost
 * (a documented limit), so the sender sends a number again when it is not
 * acknowledged within half a second.
 */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static volatile long got, resent;
static volatile int fails;

static void msleep(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void *collector(void *arg) {
    sigset_t set;
    (void)arg;
    pthread_setname_np(pthread_self(), "collector");
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    for (;;) {
        siginfo_t info;
        if (sigwaitinfo(&set, &info) != SIGUSR1) { fails++; msleep(100); continue; }
        long n = info.si_value.sival_int;
        if (n == got + 1) got = n;
        else if (n != got) fails++;         /* a repeat of the last one is fine, anything else is not */
    }
    return NULL;
}

int main(void) {
    pthread_t th;
    sigset_t set, cur;
    long sent = 0;
    int tick = 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGHUP, SIG_IGN);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &set, NULL);
    pthread_create(&th, NULL, collector, NULL);
    for (;;) {
        union sigval v;
        int waited = 0;
        v.sival_int = (int)++sent;
        sigqueue(getpid(), SIGUSR1, v);
        while (got != sent) {
            msleep(2);
            if (++waited % 250 == 0) { resent++; sigqueue(getpid(), SIGUSR1, v); }
        }
        pthread_sigmask(SIG_SETMASK, NULL, &cur);
        if (!sigismember(&cur, SIGUSR1)) fails++;
        if (++tick % 10 == 0)
            printf("v_signal pid=%d got=%ld sent=%ld resent=%ld fails=%d\n", (int)getpid(), got, sent, resent, fails);
        msleep(50);
    }
}
