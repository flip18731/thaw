/*
 * v_stdin: a thread that is frozen while it waits for input.
 *
 * The main thread sits in read() on standard input. After a restore the
 * read is made again on the standard input of "thaw restore", so the
 * program picks up whatever arrives there. A second thread prints a
 * heartbeat line.
 */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile long lines;

static void *heartbeat(void *arg) {
    struct timespec ts = { 0, 500 * 1000000L };
    (void)arg;
    for (long tick = 1;; tick++) {
        printf("v_stdin pid=%d tick=%ld lines=%ld fails=0\n", (int)getpid(), tick, lines);
        nanosleep(&ts, NULL);
    }
    return NULL;
}

int main(void) {
    pthread_t th;
    char buf[256];
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_create(&th, NULL, heartbeat, NULL);
    for (;;) {
        ssize_t n = read(STDIN_FILENO, buf, sizeof buf - 1);
        if (n <= 0) {                       /* end of input: keep running, the heartbeat goes on */
            struct timespec ts = { 1, 0 };
            nanosleep(&ts, NULL);
            continue;
        }
        buf[n] = 0;
        buf[strcspn(buf, "\n")] = 0;
        lines++;
        printf("v_stdin pid=%d input=\"%s\"\n", (int)getpid(), buf);
    }
}
