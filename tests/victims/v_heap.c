/*
 * v_heap: more memory and more threads.
 *
 * An 8 MB heap block full of a pattern that a checker keeps verifying and
 * changing, 16 worker threads that sleep at the bottom of a deep recursion
 * with data on their stacks, gaps in the thread numbers (three workers end
 * early), and memory regions with unusual protections.
 *
 * The stacks are checked for real: a worker stays at the bottom of its
 * recursion for as long as the process is the one it started in. When the
 * program has been frozen and continues in another process, every worker
 * climbs out, and each of its 41 stack frames checks the 64 words it put
 * there before the freeze: 13 workers, 533 frames, 34,112 words. "unwound"
 * counts the workers that are through with this in the current process,
 * "crossed" the frames that were made in one process and checked in a later
 * one. Then the workers go down again.
 *
 * Every worker that stays also holds a mutex of its own while it sleeps and
 * gives it up and takes it again each time it wakes. A restore has to find
 * the thirteen owner words among two million words of pattern data, change
 * them, and change nothing else: a wrong owner makes the unlock fail, a
 * changed pattern word fails the check. Six more words are decoys: nearly a
 * held lock, but not one, so they have to come through as they are.
 *
 *   v_heap <file to map> [spoil]
 *
 * With "spoil" one worker changes one word of one of its own frames after a
 * thaw, before it climbs out. That is the control for the stack check: the
 * run must then report exactly one failure, a stack one.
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
#define DEPTH 40                /* a worker's recursion is DEPTH + 1 frames deep */

static uint32_t *big;
static volatile long rounds, wakeups;
static volatile int fails, alive;
static volatile int bad_pattern, bad_stack, bad_map, bad_lock, bad_decoy;      /* which self-check failed */
static pthread_mutex_t held[WORKERS];
static volatile uint32_t decoy[6] __attribute__((aligned(32)));    /* in one piece: never across a page boundary */
static volatile uint32_t decoy_ref;
static volatile int unwound_as[WORKERS];        /* the process in which each worker last climbed out of its recursion */
static volatile long crossed;                   /* frames made in one process and checked in a later one */
static volatile uint32_t *marked[WORKERS];      /* each worker's frame half-way down, for the control run */
static int spoil;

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

/* home: the process in which this descent started. Every frame also remembers the process that made it. */
static __attribute__((noinline)) void deep(int id, int depth, pid_t home) {
    volatile uint32_t local[64];
    volatile pid_t born = getpid();
    for (int i = 0; i < 64; i++) local[i] = mix((uint32_t)(id * 1000 + depth * 64 + i));
    if (depth == DEPTH / 2 - 1) marked[id] = local;
    if (depth < DEPTH) deep(id, depth + 1, home);
    else for (;;) {
        msleep(100 + id * 7);
        __sync_fetch_and_add(&wakeups, 1);
        if (id % 5 == 3) break;                  /* these workers unwind and end: gaps in the thread numbers */
        /* still the owner? Only the owner may unlock; then nobody holds it, and it can be taken again at once. */
        if (pthread_mutex_unlock(&held[id]) != 0 || pthread_mutex_trylock(&held[id]) != 0) { fails++; bad_lock++; }
        if (getpid() != home) {                  /* thawed into another process: time to look at the whole stack */
            if (spoil && id == 2) marked[id][7] ^= 0x100u;
            break;
        }
    }
    for (int i = 0; i < 64; i++) if (local[i] != mix((uint32_t)(id * 1000 + depth * 64 + i))) { fails++; bad_stack++; }
    if (born != getpid()) __sync_fetch_and_add(&crossed, 1);
}

static void *worker(void *arg) {
    int id = (int)(intptr_t)arg;
    __sync_fetch_and_add(&alive, 1);
    if (id % 5 != 3 && pthread_mutex_lock(&held[id]) != 0) { fails++; bad_lock++; }
    for (;;) {
        deep(id, 0, getpid());
        if (id % 5 == 3) break;
        unwound_as[id] = (int)getpid();         /* every frame it had when the program was frozen has been checked */
    }
    __sync_fetch_and_sub(&alive, 1);
    return NULL;
}

int main(int argc, char **argv) {
    pthread_t th;
    pthread_attr_t detached;
    setvbuf(stdout, NULL, _IOLBF, 0);
    spoil = argc > 2 && !strcmp(argv[2], "spoil");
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

    pthread_mutexattr_t checked;
    pthread_mutexattr_init(&checked);
    pthread_mutexattr_settype(&checked, PTHREAD_MUTEX_ERRORCHECK);
    for (int i = 0; i < WORKERS; i++) pthread_mutex_init(&held[i], &checked);

    pthread_attr_init(&detached);
    pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);
    for (int i = 0; i < WORKERS; i++) pthread_create(&th, &detached, worker, (void *)(intptr_t)i);
    pthread_create(&th, NULL, checker, NULL);

    for (;;) {
        if (strcmp(ro, "read-only after start") != 0 || none == MAP_FAILED) { fails++; bad_map++; }
        if (filemap && filemap[1] != '#') { fails++; bad_map++; }

        /*
         * A held lock is two words: a small count, then the id of the owning
         * thread, which contains part of the process id. The decoys are the
         * owner word of a real lock behind a count that no lock has, and,
         * behind a plausible count, the ids of threads that do not exist.
         * They are set up again for the current process id on every round.
         * What the program keeps to compare them with is the complement of
         * the owner word, which nothing can take for an owner.
         */
        uint32_t ref = decoy_ref, raw[2];
        if (ref && (decoy[1] != ~ref || decoy[3] != ((~ref & ~0xffffu) | 0x7fffu) || decoy[5] != (~ref & ~0xffffu))) {
            fails++; bad_decoy++;
        }
        memcpy(raw, &held[0], sizeof raw);
        if (raw[1] & 0xffffu) {                  /* its worker holds it at this moment */
            ref = ~(raw[1] & 0x7fffffffu);
            decoy_ref = 0;
            decoy[0] = 0x00ffffffu; decoy[1] = ~ref;
            decoy[2] = 1;           decoy[3] = (~ref & ~0xffffu) | 0x7fffu;
            decoy[4] = 1;           decoy[5] = ~ref & ~0xffffu;
            decoy_ref = ref;
        }
        int unwound = 0;
        for (int i = 0; i < WORKERS; i++) if (unwound_as[i] == (int)getpid()) unwound++;
        printf("v_heap pid=%d rounds=%ld wakeups=%ld threads=%d unwound=%d crossed=%ld fails=%d", (int)getpid(), rounds, wakeups,
               alive, unwound, crossed, fails);
        if (fails) printf(" (pattern %d, stack %d, mappings %d, locks %d, decoys %d)", bad_pattern, bad_stack, bad_map, bad_lock, bad_decoy);
        printf("\n");
        msleep(500);
    }
}
