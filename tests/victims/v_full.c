/*
 * v_full: a self-checking test program for Thaw.
 *
 * It exercises the kinds of state a real QNX program has: a channel with a
 * periodic timer pulse, a semaphore wait with a timeout, a CPU-bound thread,
 * a log file opened for append, an input file read sequentially, a signal
 * handler and a blocked signal. Every part checks its own invariants and
 * counts violations in "fails". One status line is printed every 500 ms.
 *
 *   v_full <workdir>
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#define TICK_CODE (_PULSE_CODE_MINAVAIL + 1)

static volatile long ticks, batches, timeouts, spins, seq, sigcount;
static volatile int fails;
static sem_t sem;
static int logfd = -1;
static __thread long tls_ticks;

static void msleep(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void on_usr1(int signo) { (void)signo; sigcount++; }

/* periodic timer -> pulse -> MsgReceive */
static void *pulse_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "pulse");
    int chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    timer_t timer;
    struct itimerspec its = { { 0, 100 * 1000000L }, { 0, 100 * 1000000L } };
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, TICK_CODE, 0);
    if (chid == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 ||
        timer_settime(timer, 0, &its, NULL) == -1) {
        perror("pulse setup");
        fails++;
        return NULL;
    }
    for (;;) {
        struct _pulse p;
        rcvid_t r = MsgReceive(chid, &p, sizeof p, NULL);
        if (r != 0 || p.code != TICK_CODE) { fails++; msleep(100); continue; }
        ticks++;
        if (++tls_ticks != ticks) fails++;          /* thread-local state must follow */
        if (ticks % 10 == 0) sem_post(&sem);
    }
    return NULL;
}

/* waits with a timeout; one batch per second is expected */
static void *waiter_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "waiter");
    for (;;) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 3;
        if (sem_timedwait(&sem, &ts) == 0) batches++;
        else if (errno == ETIMEDOUT) timeouts++;
        else if (errno != EINTR) fails++;
    }
    return NULL;
}

/* never blocks: caught in user code by a freeze */
static void *spin_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "spin");
    volatile unsigned long a = 0, b = 0;
    for (;;) {
        if (b != a * 3) fails++;
        a++;
        b = a * 3;
        spins = (long)a;
    }
    return NULL;
}

/* appends one numbered line every 250 ms */
static void *logger_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "logger");
    for (;;) {
        char line[32];
        int n = snprintf(line, sizeof line, "seq=%ld\n", seq + 1);
        if (write(logfd, line, n) != n) fails++;
        seq++;
        msleep(250);
    }
    return NULL;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    char path[256];
    pthread_t th;
    pthread_attr_t attr;
    struct sched_param sp;
    struct sigaction sa;
    sigset_t set;
    int line = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    sem_init(&sem, 0, 0);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGHUP, SIG_IGN);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR2);
    pthread_sigmask(SIG_BLOCK, &set, NULL);

    /* input file with numbered 10-byte lines, read one line per status line */
    snprintf(path, sizeof path, "%s/v_full.in", dir);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return 1; }
    for (int i = 0; i < 5000; i++) fprintf(f, "line %04d\n", i);
    fclose(f);
    int infd = open(path, O_RDONLY);
    snprintf(path, sizeof path, "%s/v_full.log", dir);
    logfd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (infd == -1 || logfd == -1) { perror("open"); return 1; }

    pthread_create(&th, NULL, pulse_thread, NULL);
    pthread_create(&th, NULL, waiter_thread, NULL);
    pthread_create(&th, NULL, logger_thread, NULL);
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_RR);
    sp.sched_priority = 5;                      /* below everything else */
    pthread_attr_setschedparam(&attr, &sp);
    pthread_create(&th, &attr, spin_thread, NULL);

    for (;;) {
        char buf[11] = { 0 }, want[11];
        snprintf(want, sizeof want, "line %04u\n", (unsigned)line % 10000u);
        if (read(infd, buf, 10) != 10 || memcmp(buf, want, 10) != 0) fails++;
        line++;
        sigset_t cur;
        pthread_sigmask(SIG_SETMASK, NULL, &cur);
        if (!sigismember(&cur, SIGUSR2)) fails++;
        printf("v_full pid=%d ticks=%ld batches=%ld timeouts=%ld spins=%ld seq=%ld line=%d sig=%ld fails=%d\n",
               (int)getpid(), ticks, batches, timeouts, spins > 0 ? 1L : 0L, seq, line, sigcount, fails);
        msleep(500);
    }
}
