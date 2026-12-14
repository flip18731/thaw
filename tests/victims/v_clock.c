/*
 * v_clock: what time is it, as this process sees it?
 *
 * Prints the wall clock and the monotonic clock four times a second. A
 * process that has been moved to another machine must read that machine's
 * clocks; scripts/test-migrate.sh compares the clocks printed here with the
 * ones a v_clock started on the new machine prints.
 *
 * Its own check is small: for as long as the process id stays the same, the
 * monotonic clock must not run backwards. (After a thaw the process id is
 * another one, and on another machine both clocks may then be anything.)
 */
#include <stdio.h>
#include <time.h>
#include <unistd.h>

int main(void) {
    long n = 0;
    int fails = 0;
    pid_t last_pid = 0;
    struct timespec real, mono, last = { 0, 0 };
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (;;) {
        clock_gettime(CLOCK_REALTIME, &real);
        clock_gettime(CLOCK_MONOTONIC, &mono);
        pid_t pid = getpid();       /* asked after the clocks: a new id means they may have been read elsewhere */
        if (pid == last_pid && (mono.tv_sec < last.tv_sec || (mono.tv_sec == last.tv_sec && mono.tv_nsec < last.tv_nsec))) fails++;
        last = mono;
        last_pid = pid;
        printf("v_clock pid=%d n=%ld real=%lld.%03ld mono=%lld.%03ld fails=%d\n", (int)pid, ++n, (long long)real.tv_sec,
               real.tv_nsec / 1000000, (long long)mono.tv_sec, mono.tv_nsec / 1000000, fails);
        usleep(250000);
    }
}
