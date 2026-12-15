/*
 * replay: works through a recorded sensor log, one value per line, and
 * keeps a verdict. It is the program of examples/bench.sh.
 *
 *   replay [-r N]      read the log on standard input; after the N-th value
 *                      say "READY N" and go on reading
 *   replay -g N        write a log of N values to standard output
 *
 * For every value it keeps the count, how many values in a row were over 80
 * (three in a row are an alarm), an exponentially weighted mean, and a
 * digest of every value in the order read. At the end of its input it
 * prints one line: count, run, mean, digest, verdict. Two runs that print
 * the same line have seen the same values in the same order.
 *
 * The log that -g writes is the same every time: values from 40 to 79 with
 * a few higher ones between them, and the last two over 80. So the next
 * value decides the verdict: 81 makes three in a row, 79 does not.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void generate(long n) {
    uint32_t x = 2463534242u;
    for (long i = 0; i < n; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        int v = 40 + (int)(x % 40);
        if (x % 97 == 0) v = 81 + (int)(x % 15);
        if (i >= n - 2) v = 81;
        printf("%d\n", v);
    }
}

int main(int argc, char **argv) {
    long ready = 0, count = 0, run = 0;
    double mean = 0;
    uint64_t digest = 1469598103934665603ull;
    char line[64];

    if (argc == 3 && !strcmp(argv[1], "-g")) { generate(atol(argv[2])); return 0; }
    if (argc == 3 && !strcmp(argv[1], "-r")) ready = atol(argv[2]);
    else if (argc != 1) { fprintf(stderr, "usage: replay [-r N] < log | replay -g N > log\n"); return 2; }

    while (fgets(line, sizeof line, stdin)) {
        long v = strtol(line, NULL, 10);
        count++;
        run = v > 80 ? run + 1 : 0;
        mean += (v - mean) / (count < 1000 ? count : 1000);
        for (const char *p = line; *p && *p != '\n'; p++) digest = (digest ^ (uint8_t)*p) * 1099511628211ull;
        digest = (digest ^ '\n') * 1099511628211ull;
        if (count == ready) { printf("READY %ld\n", count); fflush(stdout); }
    }
    printf("%ld %ld %.3f %016llx %s\n", count, run, mean, (unsigned long long)digest, run >= 3 ? "ALARM" : "OK");
    return 0;
}
