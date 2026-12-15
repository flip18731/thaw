/*
 * v_clock: what time is it, as this process sees it?
 *
 * Prints the wall clock and the monotonic clock four times a second. A
 * process that has been moved to another machine must read that machine's
 * clocks; scripts/test-migrate.sh compares the clocks printed here with the
 * ones a v_clock started on the new machine prints.
 *
 * The program also keeps the rate of the machine's cycle counter for itself,
 * the way a program does that measures time on its own: in a variable, in a
 * heap block, and once as text. Those are the program's data. A restore on a
 * machine whose counter runs at another rate has to give the C library that
 * machine's rate and must leave these alone. "kept" says how many of the
 * two binary copies still hold what the text says, "own" what the variable
 * holds. ("thaw restore -c" changes every word that holds the old rate:
 * kept is 0 after that.)
 *
 * Its own check is small: for as long as the process id stays the same, the
 * monotonic clock must not run backwards. (After a thaw the process id is
 * another one, and on another machine both clocks may then be anything.)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/syspage.h>

static volatile uint64_t own_rate;
static char own_text[32];

int main(void) {
    long n = 0;
    int fails = 0;
    pid_t last_pid = 0;
    struct timespec real, mono, last = { 0, 0 };
    volatile uint64_t *heap_rate = malloc(sizeof *heap_rate);
    setvbuf(stdout, NULL, _IOLBF, 0);
    own_rate = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    if (heap_rate) *heap_rate = own_rate;
    snprintf(own_text, sizeof own_text, "%llu", (unsigned long long)own_rate);
    for (;;) {
        clock_gettime(CLOCK_REALTIME, &real);
        clock_gettime(CLOCK_MONOTONIC, &mono);
        pid_t pid = getpid();       /* asked after the clocks: a new id means they may have been read elsewhere */
        if (pid == last_pid && (mono.tv_sec < last.tv_sec || (mono.tv_sec == last.tv_sec && mono.tv_nsec < last.tv_nsec))) fails++;
        last = mono;
        last_pid = pid;
        uint64_t was = strtoull(own_text, NULL, 10);
        int kept = (own_rate == was) + (heap_rate && *heap_rate == was);
        printf("v_clock pid=%d n=%ld real=%lld.%03ld mono=%lld.%03ld kept=%d own=%llu fails=%d\n", (int)pid, ++n, (long long)real.tv_sec,
               real.tv_nsec / 1000000, (long long)mono.tv_sec, mono.tv_nsec / 1000000, kept, (unsigned long long)own_rate, fails);
        usleep(250000);
    }
}
