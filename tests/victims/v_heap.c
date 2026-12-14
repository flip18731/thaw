/*
 * v_heap: more memory and more threads.
 *
 * An 8 MB heap block full of a pattern that a checker keeps verifying and
 * changing, 16 worker threads that sleep at the bottom of a deep recursion
 * with data on their stacks, gaps in the thread numbers (three workers end
 * early), and memory regions with unusual protections.
 *
 *   v_heap <file to map>
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>

#define BIG (8u * 1024 * 1024)
#define WORKERS 16

static uint32_t *big;
static volatile long rounds, wakeups;
static volatile int fails, alive;
static volatile int bad_pattern, bad_stack, bad_map;       /* which self-check failed */

static void msleep(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static uint32_t mix(uint32_t x) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }

/* big[i] always equals mix(i ^ generation of its 64 KB block) */
static void *checker(void *arg) {
    static uint32_t gen[BIG / 65536];
    (void)arg;
    pthread_setname_np(pthread_self(), "checker");
    for (uint32_t i = 0; i < BIG / 4; i++) big[i] = mix(i);
    for (;;) {
        for (uint32_t b = 0; b < BIG / 65536; b++) {
            uint32_t *p = big + b * (65536 / 4);
            for (uint32_t i = 0; i < 65536 / 4; i++)
                if (p[i] != mix((b * (65536 / 4) + i) ^ gen[b])) { fails++; bad_pattern++; break; }
            gen[b]++;
            for (uint32_t i = 0; i < 65536 / 4; i++) p[i] = mix((b * (65536 / 4) + i) ^ gen[b]);
        }
        rounds++;
        msleep(5);
    }
    return NULL;
}

static void deep(int id, int depth) {
    volatile uint32_t local[64];
    for (int i = 0; i < 64; i++) local[i] = mix((uint32_t)(id * 1000 + depth * 64 + i));
    if (depth < 40) deep(id, depth + 1);
    else for (;;) {
        msleep(100 + id * 7);
        __sync_fetch_and_add(&wakeups, 1);
        if (id % 5 == 3) break;                  /* these workers unwind and end: gaps in the thread numbers */
    }
    for (int i = 0; i < 64; i++) if (local[i] != mix((uint32_t)(id * 1000 + depth * 64 + i))) { fails++; bad_stack++; }
}

static void *worker(void *arg) {
    int id = (int)(intptr_t)arg;
    __sync_fetch_and_add(&alive, 1);
    deep(id, 0);
    __sync_fetch_and_sub(&alive, 1);
    return NULL;
}

int main(int argc, char **argv) {
    pthread_t th;
    pthread_attr_t detached;
    setvbuf(stdout, NULL, _IOLBF, 0);
    big = malloc(BIG);
    if (!big) { perror("malloc"); return 1; }

    /* a read-only page, a page nobody may touch, and a private copy of a file with one change */
    char *ro = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, NOFD, 0);
    char *none = mmap(NULL, 8192, PROT_NONE, MAP_ANON | MAP_PRIVATE, NOFD, 0);
    strcpy(ro, "read-only after start");
    mprotect(ro, 4096, PROT_READ);
    char *filemap = NULL;
    int fd = argc > 1 ? open(argv[1], O_RDONLY) : -1;
    if (fd != -1) {
        filemap = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
        close(fd);
        if (filemap == MAP_FAILED) filemap = NULL;
        else filemap[1] = '#';
    }

    pthread_attr_init(&detached);
    pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);
    for (int i = 0; i < WORKERS; i++) pthread_create(&th, &detached, worker, (void *)(intptr_t)i);
    pthread_create(&th, NULL, checker, NULL);

    for (;;) {
        if (strcmp(ro, "read-only after start") != 0 || none == MAP_FAILED) { fails++; bad_map++; }
        if (filemap && filemap[1] != '#') { fails++; bad_map++; }
        printf("v_heap pid=%d rounds=%ld wakeups=%ld threads=%d fails=%d", (int)getpid(), rounds, wakeups, alive, fails);
        if (fails) printf(" (pattern %d, stack %d, mappings %d)", bad_pattern, bad_stack, bad_map);
        printf("\n");
        msleep(500);
    }
}
