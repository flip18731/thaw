/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * restore.c: continue an image in a new process.
 *
 * QNX has no call that creates threads or maps memory in another process,
 * so a process has to rebuild itself. "thaw restore" therefore starts a
 * second copy of thaw, the restorer, which
 *
 *   1. maps the image's memory at the original addresses,
 *   2. recreates channels, threads, descriptors, connections and timers
 *      under their original numbers,
 *   3. points every thread at the thread-local data of the thread it stands
 *      in for, and parks all of them in a loop that makes no kernel calls.
 *
 * The first copy, the controller, then does what a debugger does: it stops
 * the restorer, gives every thread the registers from the image (adjusted
 * for threads that were inside a kernel call) and lets it run. From that
 * instruction on the process is the frozen program again.
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/debug.h>
#include <sys/mman.h>
#include <sys/mman_peer.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/stat.h>
#include <sys/states.h>
#include <sys/storage.h>
#include <sys/syspage.h>
#include <sys/wait.h>
#include "thaw.h"
#include "arch.h"

extern char **environ;

#define PARK_MAGIC   0x57414854u
#define EXIT_CLASH   77

/* Read by the controller through the restorer's /proc entry. */
struct park_state {
    volatile uint32_t magic;
    volatile uint32_t parked;       /* threads that have reached their parking loop */
    volatile uint32_t failed;       /* threads that could not take over their thread-local data */
};
static struct park_state park;

/* ====================================================================== */
/* The restorer                                                           */
/* ====================================================================== */

static int status_fd = -1;

static void tell(char kind, const char *fmt, ...) {
    char buf[600];
    va_list ap;
    buf[0] = kind; buf[1] = ' ';
    va_start(ap, fmt);
    int n = 2 + vsnprintf(buf + 2, sizeof buf - 3, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 1) n = sizeof buf - 1;
    buf[n++] = '\n';
    (void)!write(status_fd, buf, n);
}

#define fail(...) do { tell('E', __VA_ARGS__); _exit(1); } while (0)

struct span { uint64_t lo, hi; };

/* Our own mappings, read without using the heap. */
static int own_mappings(struct span *out, int max) {
    static char buf[128 * 1024];
    int fd = open("/proc/self/pmap", O_RDONLY), n = 0;
    ssize_t len = 0, r;
    if (fd == -1) return -1;
    while (len < (ssize_t)sizeof buf - 1 && (r = read(fd, buf + len, sizeof buf - 1 - len)) > 0) len += r;
    close(fd);
    buf[len] = 0;
    for (char *line = buf; line && *line; ) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!strncmp(line, "0x", 2) && n < max) {
            char *end;
            uint64_t lo = strtoull(line, &end, 16), size = 0;
            if (*end == ',') size = strtoull(end + 1, NULL, 16);
            if (size) { out[n].lo = lo > IMG_PAGE ? lo - IMG_PAGE : 0; out[n].hi = lo + size; n++; }
        }
        line = next;
    }
    return n;
}

static void map_memory(struct image *img, int ifd) {
    static struct span own[512];
    int nown = own_mappings(own, 512);
    if (nown <= 0) fail("cannot read my own memory map");
    for (uint32_t i = 0; i < img->h.nregions; i++) {
        const struct img_region *r = &img->regions[i];
        uint64_t lo = r->vaddr - ((r->flags & MAP_STACK) ? r->guard : 0), hi = r->vaddr + r->size;
        if (r->kind == REG_SKIP) continue;
        for (int j = 0; j < nown; j++)
            if (lo < own[j].hi && own[j].lo < hi) { tell('C', "address clash at %#llx", (unsigned long long)r->vaddr); _exit(EXIT_CLASH); }
    }

    /* Nothing between the check above and the last mmap() below may allocate memory. */
    for (uint32_t i = 0; i < img->h.nregions; i++) {
        const struct img_region *r = &img->regions[i];
        void *at = (void *)(uintptr_t)r->vaddr, *p;
        if (r->kind == REG_SKIP) continue;
        if (r->kind == REG_FILE) {
            int fd = open(r->path, O_RDONLY);
            if (fd == -1) fail("%s: %s. The process had this file mapped; it is needed at the same path "
                               "(or freeze with -a for a self-contained image)", r->path, strerror(errno));
            int type = (r->flags & MAP_TYPE) == MAP_SHARED ? MAP_SHARED : MAP_PRIVATE;
            p = mmap(at, r->size, r->prot, MAP_FIXED | type | (r->flags & MAP_ELF), fd, (off_t)r->offset);
            int e = errno;
            close(fd);
            if (p != at) fail("cannot map %s at %#llx: %s", r->path, (unsigned long long)r->vaddr, strerror(e));
            if ((r->prot & PROT_READ) && fnv1a(FNV_INIT, p, r->size) != r->checksum)
                fail("%s is not the file the process was using when it was frozen "
                     "(freeze with -a for an image that does not depend on it)", r->path);
        } else {
            p = mmap(at, r->size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE, NOFD, 0);
            if (p != at) fail("cannot map %llu bytes at %#llx: %s", (unsigned long long)r->size,
                              (unsigned long long)r->vaddr, strerror(errno));
            if ((r->flags & MAP_STACK) && r->guard && r->vaddr > r->guard)      /* keep stack overflows a fault */
                mmap((void *)(uintptr_t)(r->vaddr - r->guard), r->guard, PROT_NONE, MAP_FIXED | MAP_ANON | MAP_PRIVATE, NOFD, 0);
        }
    }

    /*
     * The C library reads the rate of the cycle counter from the system page
     * once and keeps it; every clock_gettime() is computed from it. On a
     * machine whose counter runs at another rate, or that measured it
     * differently at boot, a program that kept the old number would read
     * clocks that run fast or slow. Copies of the old rate are therefore
     * replaced by this machine's rate while the pages are loaded. They are
     * found by their value alone, in any writable page: where the copies sit
     * cannot be told from the memory map, least of all in a process that has
     * been thawed before, whose memory is all anonymous. A rate that is a
     * power of ten is left alone, because 1,000,000,000 is also the number
     * of nanoseconds in a second and sits in programs for that reason.
     */
    uint64_t old_rate = img->h.cycles_per_sec, new_rate = SYSPAGE_ENTRY(qtime)->cycles_per_sec, ten = old_rate;
    while (ten >= 10 && ten % 10 == 0) ten /= 10;
    int new_clock = old_rate && old_rate != new_rate, by_value = new_clock && ten != 1;
    uint32_t rates = 0;

    /*
     * Fill in the saved pages. A locked mutex (and a write-locked read-write
     * lock) stores the id of the thread that owns it, and that id contains
     * part of the process id. Such words are rewritten to the new id on the
     * way. A lock is two words, flags and a count followed by the owner, and
     * both have to fit: the owner must be a thread of the old process, the
     * count small.
     */
    uint32_t mine = __tls()->__owner & 0x7fffffffu, pidbits = mine & ~0xffffu, rewritten = 0;
    uint32_t oldbits = (img->threads[0].owner & ~0xffffu);
    int maxtid = 0;
    for (uint32_t i = 0; i < img->h.nthreads; i++) if (img->threads[i].tid > maxtid) maxtid = img->threads[i].tid;
    const struct img_region *r = NULL;
    uint64_t count = 0;
    for (;; count++) {
        uint64_t vaddr;
        if (read_full(ifd, &vaddr, sizeof vaddr) == -1) fail("the image is cut short");
        if (vaddr == IMG_END_OF_PAGES) break;
        if (!r || vaddr < r->vaddr || vaddr >= r->vaddr + r->size) {
            r = NULL;
            for (uint32_t i = 0; i < img->h.nregions; i++)
                if (img->regions[i].kind == REG_SAVED && vaddr >= img->regions[i].vaddr &&
                    vaddr < img->regions[i].vaddr + img->regions[i].size) { r = &img->regions[i]; break; }
            if (!r || (vaddr & (IMG_PAGE - 1))) fail("the image is damaged (page at %#llx)", (unsigned long long)vaddr);
        }
        uint32_t *page = (uint32_t *)(uintptr_t)vaddr;
        if (read_full(ifd, page, IMG_PAGE) == -1) fail("the image is cut short");
        if (!(r->prot & PROT_WRITE)) continue;
        if (by_value) {
            uint64_t *q = (uint64_t *)(uintptr_t)vaddr;
            for (unsigned w = 0; w < IMG_PAGE / 8; w++)
                if (q[w] == old_rate) { q[w] = new_rate; rates++; }
        }
        for (unsigned w = 0; w < IMG_PAGE / 4; w++) {
            uint32_t v = page[w] & 0x7fffffffu;
            if ((v & ~0xffffu) != oldbits || (v & 0xffffu) == 0 || (int)(v & 0xffffu) > maxtid) continue;
            uint32_t count = w ? page[w - 1] : vaddr > r->vaddr ? page[-1] : 0;
            if ((count & _NTO_SYNC_COUNTMASK) > 0xfffu) continue;
            page[w] = (page[w] & 0x80000000u) | pidbits | (v & 0xffffu);
            rewritten++;
        }
    }
    /*
     * A thread that was stopped in the middle of locking or unlocking may
     * have its own id in a register (the controller sees to those) or in a
     * stack slot close to its stack pointer.
     */
    for (uint32_t i = 0; i < img->h.nthreads && oldbits != pidbits; i++) {
        const struct img_thread *t = &img->threads[i];
        uint64_t sp = arch_sp(t->greg) & ~(uint64_t)3;
        for (uint32_t j = 0; j < img->h.nregions; j++) {
            const struct img_region *g = &img->regions[j];
            if (g->kind != REG_SAVED || !(g->prot & PROT_WRITE) || sp < g->vaddr || sp >= g->vaddr + g->size) continue;
            uint64_t lo = sp - g->vaddr > 128 ? sp - 128 : g->vaddr, hi = sp + 1024 < g->vaddr + g->size ? sp + 1024 : g->vaddr + g->size;
            for (uint64_t a = lo; a + 4 <= hi; a += 4) {
                uint32_t *p = (uint32_t *)(uintptr_t)a;
                if ((*p & 0x7fffffffu) != t->owner) continue;
                *p = (*p & 0x80000000u) | pidbits | (t->owner & 0xffffu);
                rewritten++;
            }
        }
    }
    if (count != img->h.saved_pages) fail("the image is damaged (%llu of %llu pages)", (unsigned long long)count,
                                          (unsigned long long)img->h.saved_pages);
    for (uint32_t i = 0; i < img->h.nregions; i++) {
        const struct img_region *g = &img->regions[i];
        if (g->kind == REG_SAVED && g->prot != (PROT_READ | PROT_WRITE) &&
            mprotect((void *)(uintptr_t)g->vaddr, g->size, g->prot) == -1)
            fail("cannot set the protection of %#llx: %s", (unsigned long long)g->vaddr, strerror(errno));
    }
    tell('I', "memory in place: %llu pages, %u lock owner(s) renamed", (unsigned long long)count, rewritten);
    if (new_clock && rates)
        tell('I', "this machine's cycle counter runs at another rate (%llu instead of %llu per second): %u copies of the old "
                  "rate in the program's memory updated", (unsigned long long)new_rate, (unsigned long long)old_rate, rates);
    else if (new_clock)
        tell('W', "this machine's cycle counter runs at another rate (%llu instead of %llu per second) and %s; the program's "
                  "clocks may run fast or slow", (unsigned long long)new_rate, (unsigned long long)old_rate,
             by_value ? "no copy of the old rate was found in the program" : "copies of a rate like the old one cannot be told from ordinary numbers");
}

static void restore_channels(struct image *img) {
    int spare[256], nspare = 0;
    for (uint32_t i = 0; i < img->h.nchannels; i++) {
        const struct img_channel *k = &img->channels[i];
        unsigned flags = k->flags & (_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_THREAD_DEATH | _NTO_CHF_DISCONNECT |
                                     _NTO_CHF_SENDER_LEN | _NTO_CHF_COID_DISCONNECT | _NTO_CHF_REPLY_LEN | _NTO_CHF_PRIVATE |
                                     _NTO_CHF_MSG_PAUSING | _NTO_CHF_INHERIT_RUNMASK | _NTO_CHF_UNBLOCK_TIMER);
        for (;;) {
            int chid = ChannelCreate(flags);
            if (chid == -1) fail("cannot recreate channel %u: %s", k->chid, strerror(errno));
            if ((unsigned)chid == k->chid) break;
            if ((unsigned)chid > k->chid || nspare == 256) fail("channel number %u is not free in the new process", k->chid);
            spare[nspare++] = chid;         /* a lower number that the process did not have: fill the gap for now */
        }
    }
    while (nspare) ChannelDestroy(spare[--nspare]);
}

/* ---- threads ---- */

static volatile uint32_t fillers_may_leave;

static void park_as(const struct img_thread *t) {
    struct _thread_local_storage *mine = __tls();
    if (t->tls) {
        struct _thread_local_storage *theirs = (void *)(uintptr_t)t->tls;
        theirs->__pid = mine->__pid;
        theirs->__owner = mine->__owner;
    }
    /* From here on this thread uses the thread-local data of the thread it replaces: no library calls. */
    if (ThreadCtl_r(_NTO_TCTL_TLS_SET_TP, (void *)(uintptr_t)t->tp) != EOK) __sync_fetch_and_add(&park.failed, 1);
    __sync_fetch_and_add(&park.parked, 1);
    for (;;) __asm__ __volatile__("pause");
}

static void prepare_thread(const struct img_thread *t) {
    struct sched_param low;
    if (t->name[0]) pthread_setname_np(pthread_self(), t->name);
    pthread_sigmask(SIG_SETMASK, &t->sig_blocked, NULL);
    memset(&low, 0, sizeof low);
    low.sched_priority = 1;         /* park without disturbing anything; the controller sets the real priority */
    pthread_setschedparam(pthread_self(), SCHED_RR, &low);
}

static void *thread_entry(void *arg) {
    const struct img_thread *t = arg;
    if (!t) {                       /* stands in for a thread number the process no longer had */
        while (!fillers_may_leave) usleep(1000);
        return NULL;
    }
    prepare_thread(t);
    park_as(t);
    return NULL;
}

static void restore_threads(struct image *img) {
    pthread_t fillers[256];
    int nfillers = 0, maxtid = 0;
    for (uint32_t i = 0; i < img->h.nthreads; i++) if (img->threads[i].tid > maxtid) maxtid = img->threads[i].tid;
    for (int tid = 2; tid <= maxtid; tid++) {
        const struct img_thread *t = NULL;
        pthread_attr_t attr;
        pthread_t th;
        for (uint32_t i = 0; i < img->h.nthreads; i++) if (img->threads[i].tid == tid) t = &img->threads[i];
        /* Stacks of our own, so that the kernel has no claim on them and they can be removed later. */
        size_t size = 32 * 1024;
        void *stack = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, NOFD, 0);
        if (stack == MAP_FAILED) fail("no memory for thread %d", tid);
        pthread_attr_init(&attr);
        pthread_attr_setstack(&attr, stack, size);
        int e = pthread_create(&th, &attr, thread_entry, (void *)t);
        if (e) fail("cannot create thread %d: %s", tid, strerror(e));
        if ((int)th != tid) fail("thread %d came up as thread %d", tid, (int)th);
        if (!t) {
            if (nfillers == 256) fail("too many gaps in the thread numbers");
            fillers[nfillers++] = th;
        }
    }
    fillers_may_leave = 1;
    while (nfillers) pthread_join(fillers[--nfillers], NULL);
    for (int waited = 0; park.parked != img->h.nthreads - 1; waited++) {
        if (waited > 20000) fail("threads did not settle (%u of %u)", park.parked, img->h.nthreads - 1);
        usleep(1000);
    }
}

/* ---- descriptors, connections, timers ---- */

static void restore_descriptors(struct image *img, int base, int force) {
    int n = img->h.nconns, *tmp = xcalloc(n, sizeof *tmp);
    for (int i = 0; i < n; i++) {
        const struct img_conn *k = &img->conns[i];
        tmp[i] = -1;
        if (k->coid & _NTO_SIDE_CHANNEL) continue;
        if (k->kind == CON_PATH && k->dup_of < 0) {
            int oflag = ((k->ioflag & ~O_ACCMODE) | ((k->ioflag & O_ACCMODE) - 1)) & ~(O_CREAT | O_TRUNC | O_EXCL | O_NOCTTY | O_CLOEXEC);
            int fd = open(k->path, oflag), created = 0;
            if (fd == -1 && errno == ENOENT && S_ISREG(k->mode) && (oflag & O_ACCMODE) != O_RDONLY) {
                /* a file the process was writing, on a machine that does not have it yet: start it here */
                fd = open(k->path, oflag | O_CREAT, k->mode & 0777);
                created = fd != -1;
                if (created && ((oflag & O_APPEND) || k->offset == 0))
                    tell('W', "%s does not exist here; fd %d starts a new file", k->path, k->coid);
                else if (created)
                    tell('W', "%s does not exist here; fd %d starts a new file at its old position (the first %llu bytes stay empty)",
                         k->path, k->coid, (unsigned long long)k->offset);
            }
            if (fd == -1) {
                if (!force) fail("cannot open %s again for fd %d: %s (restore -f goes on without it)", k->path, k->coid, strerror(errno));
                tell('W', "fd %d stays closed: %s: %s", k->coid, k->path, strerror(errno));
                continue;
            }
            if (S_ISREG(k->mode)) {
                struct stat sb;
                if (!created && !(oflag & O_APPEND) && fstat(fd, &sb) == 0 && (uint64_t)sb.st_size < k->offset)
                    tell('W', "%s is now shorter (%llu) than the position the process had reached (%llu)", k->path,
                         (unsigned long long)sb.st_size, (unsigned long long)k->offset);
                lseek(fd, (off_t)k->offset, SEEK_SET);
            }
            tmp[i] = fcntl(fd, F_DUPFD, base);
            close(fd);
        } else if (k->kind == CON_INHERIT) {
            int src = k->coid <= STDERR_FILENO ? k->coid : STDOUT_FILENO;
            if (k->is_tty && !isatty(src))
                for (int alt = STDERR_FILENO; alt >= 0; alt--) if (isatty(alt)) { src = alt; break; }
            tmp[i] = fcntl(src, F_DUPFD, base);
            if (tmp[i] == -1) tell('W', "fd %d stays closed: thaw restore has no such stream", k->coid);
        }
    }
    for (int fd = 0; fd < base; fd++) close(fd);        /* our own streams end here */
    for (int i = 0; i < n; i++) {
        const struct img_conn *k = &img->conns[i];
        int src = tmp[i];
        if (k->coid & _NTO_SIDE_CHANNEL) continue;
        if (k->dup_of >= 0) for (int j = 0; j < n; j++) if (img->conns[j].coid == k->dup_of) src = tmp[j];
        if (src == -1) continue;
        if (dup2(src, k->coid) == -1) fail("cannot set up fd %d: %s", k->coid, strerror(errno));
        fcntl(k->coid, F_SETFD, (k->coflags & _NTO_COF_CLOEXEC) ? FD_CLOEXEC : 0);
    }
    for (int i = 0; i < n; i++) if (tmp[i] != -1) close(tmp[i]);
    free(tmp);

    /* Connections to the process's own channels, under their old numbers. */
    for (int i = 0; i < n; i++) {
        const struct img_conn *k = &img->conns[i];
        if (k->kind != CON_SELF) continue;
        int coid = ConnectAttach(0, 0, k->srv_chid, (unsigned)k->coid, k->coflags & (_NTO_COF_CLOEXEC | _NTO_COF_NOSHARE));
        if (coid != k->coid) {
            if (coid == -1) fail("cannot reconnect to own channel %d: %s", k->srv_chid, strerror(errno));
            fail("connection number %#x is not free in the new process (got %#x)", (unsigned)k->coid, (unsigned)coid);
        }
    }
}

static void restore_timers(struct image *img) {
    int spare[256], nspare = 0;
    for (uint32_t i = 0; i < img->h.ntimers; i++) {
        struct img_timer *k = &img->timers[i];
        for (;;) {
            int id = TimerCreate(k->clockid, &k->event);
            if (id == -1) fail("cannot recreate timer %d: %s", k->id, strerror(errno));
            if (id == k->id) break;
            if (id > k->id || nspare == 256) fail("timer number %d is not free in the new process", k->id);
            spare[nspare++] = id;
        }
    }
    while (nspare) TimerDestroy(spare[--nspare]);
    /* Armed last, so that as little as possible of the first period is spent restoring. */
    for (uint32_t i = 0; i < img->h.ntimers; i++) {
        const struct img_timer *k = &img->timers[i];
        struct _itimer when;
        if (!(k->flags & _NTO_TI_ACTIVE)) continue;
        when.nsec = k->remaining_ns ? k->remaining_ns : 1;
        when.interval_nsec = k->interval_ns;
        if (TimerSettime(k->id, 0, &when, NULL) == -1) fail("cannot arm timer %d: %s", k->id, strerror(errno));
    }
}

/* request: "<status descriptor>:<flags>:<image path>", from the controller through the environment */
int cmd_inner(const char *request) {
    struct image img;
    char err[160], flags[16] = "";
    int used = 0;
    if (sscanf(request, "%d:%15[^:]:%n", &status_fd, flags, &used) < 2 || used == 0) return 2;
    const char *image = request + used;
    int force = strchr(flags, 'f') != NULL;
    int ifd = open(image, O_RDONLY);
    if (ifd == -1) fail("%s: %s", image, strerror(errno));
    if (image_read_tables(ifd, &img, err, sizeof err) == -1) fail("%s", err);

    const struct img_thread *first = NULL;
    for (uint32_t i = 0; i < img.h.nthreads; i++) if (img.threads[i].tid == 1) first = &img.threads[i];
    if (!first) fail("the process's first thread had already ended; that is not supported");

    /* Keep our own two descriptors above every number the process used. */
    int base = 16, fd;
    for (uint32_t i = 0; i < img.h.nconns; i++)
        if (!(img.conns[i].coid & _NTO_SIDE_CHANNEL) && img.conns[i].coid + 8 > base) base = img.conns[i].coid + 8;
    if ((fd = fcntl(status_fd, F_DUPFD_CLOEXEC, base)) == -1) fail("too many descriptors (%d)", base);
    close(status_fd); status_fd = fd;
    if ((fd = fcntl(ifd, F_DUPFD_CLOEXEC, base)) == -1) fail("too many descriptors (%d)", base);
    close(ifd); ifd = fd;

    park.magic = PARK_MAGIC;
    map_memory(&img, ifd);
    close(ifd);

    umask((mode_t)img.h.umask);
    /*
     * Ignored signals stay ignored, everything else gets its default action
     * (handlers cannot be read from outside a process, see README). The
     * trampoline registered with the kernel is the one the program had.
     */
    for (int signo = 1; signo < 57; signo++) {
        struct sigaction act;
        if (signo == SIGKILL || signo == SIGSTOP) continue;
        memset(&act, 0, sizeof act);
        act.sa_handler = sigismember(&img.h.sig_ignore, signo) == 1 ? SIG_IGN : SIG_DFL;
        if (SignalAction_r(0, (void (*)(void))(uintptr_t)img.h.sigstub, signo, &act, NULL) != EOK && !img.h.sigstub)
            signal(signo, act.sa_handler);
    }
    restore_channels(&img);
    restore_threads(&img);
    restore_descriptors(&img, base, force);
    restore_timers(&img);
    if ((gid_t)img.h.gid != getgid() || (gid_t)img.h.egid != getegid()) (void)!setregid((gid_t)img.h.gid, (gid_t)img.h.egid);
    if ((uid_t)img.h.uid != getuid() || (uid_t)img.h.euid != geteuid()) (void)!setreuid((uid_t)img.h.uid, (uid_t)img.h.euid);

    tell('R', "%llx", (unsigned long long)(uintptr_t)&park);
    close(status_fd);
    prepare_thread(first);
    park_as(first);
    return 0;
}

/* ====================================================================== */
/* The controller                                                         */
/* ====================================================================== */

static pid_t child = -1;
static char spool_path[IMG_PATH_MAX];

static char link_dir[IMG_PATH_MAX], link_path[2 * IMG_PATH_MAX + 2];

static void forward_signal(int signo) { if (child > 0) kill(child, signo); }

static void remove_link(void) {
    if (link_path[0]) unlink(link_path);
    if (link_dir[0]) rmdir(link_dir);
    link_path[0] = link_dir[0] = 0;
}

/*
 * The restorer is started through a link that carries the program's name,
 * so that pidin, slay and "thaw freeze NAME" find the process under the
 * name it always had.
 */
static const char *named_link(const char *self, const char *name) {
    const char *dirs[] = { getenv("TMPDIR"), "/tmp", "/var/tmp", "." };
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        if (!dirs[i] || !name[0]) continue;
        snprintf(link_dir, sizeof link_dir, "%s/.thaw-%d", dirs[i], (int)getpid());
        if (mkdir(link_dir, 0700) == -1) continue;
        snprintf(link_path, sizeof link_path, "%s/%s", link_dir, name);
        if (symlink(self, link_path) == 0) { atexit(remove_link); return link_path; }
        rmdir(link_dir);
    }
    link_path[0] = link_dir[0] = 0;
    return self;
}

static int mem_write(int fd, uint64_t addr, const void *buf, size_t n) {
    if (lseek(fd, (off_t)addr, SEEK_SET) == -1) return -1;
    return write(fd, buf, n) == (ssize_t)n ? 0 : -1;
}
static void remove_spool(void) { if (spool_path[0]) unlink(spool_path); spool_path[0] = 0; }

static int mem_read(int fd, uint64_t addr, void *buf, size_t n) {
    if (lseek(fd, (off_t)addr, SEEK_SET) == -1) return -1;
    return read(fd, buf, n) == (ssize_t)n ? 0 : -1;
}

/* An image arriving on a pipe is kept in a file until the restorer has read it. */
static const char *spool_stdin(void) {
    const char *dirs[] = { getenv("TMPDIR"), "/tmp", "/dev/shmem", "." };
    static char buf[64 * 1024];
    int fd = -1;
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs && fd == -1; i++) {
        if (!dirs[i]) continue;
        snprintf(spool_path, sizeof spool_path, "%s/thaw-%d.img", dirs[i], (int)getpid());
        fd = open(spool_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    }
    if (fd == -1) die("no place to keep the incoming image: %s", strerror(errno));
    atexit(remove_spool);
    for (;;) {
        ssize_t r = read(STDIN_FILENO, buf, sizeof buf);
        if (r == 0) break;
        if (r < 0) { if (errno == EINTR) continue; die("reading the image: %s", strerror(errno)); }
        if (write_full(fd, buf, r) == -1) die("%s: %s", spool_path, strerror(errno));
    }
    close(fd);
    return spool_path;
}

/* Starts a restorer; returns 0 and the address of its parking state, EXIT_CLASH, or -1. */
static int start_restorer(const char *self, struct image *img, const char *image, const char *flags, int invert_aslr,
                          uint64_t *park_addr) {
    int p[2], result = -1, nargs = 0;
    char request[IMG_PATH_MAX + 64], line[700], *args[64];
    posix_spawnattr_t attr;
    if (pipe(p) == -1) die("pipe: %s", strerror(errno));
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    /* The new process gets the program's own arguments; ours travel in the environment. */
    for (uint32_t i = 0; i < img->h.cmdline_len && nargs < 63; i += strlen(img->h.cmdline + i) + 1) args[nargs++] = img->h.cmdline + i;
    if (nargs == 0) args[nargs++] = (char *)self;
    args[nargs] = NULL;
    snprintf(request, sizeof request, "%d:%s:%s", p[1], flags, image);
    setenv("THAW_INNER", request, 1);
    posix_spawnattr_init(&attr);
    if (invert_aslr) posix_spawnattr_setxflags(&attr, POSIX_SPAWN_ASLR_INVERT);
    int e = posix_spawn(&child, self, NULL, &attr, args, environ);
    posix_spawnattr_destroy(&attr);
    unsetenv("THAW_INNER");
    close(p[1]);
    if (e) die("cannot start %s: %s", self, strerror(e));

    FILE *f = fdopen(p[0], "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        switch (line[0]) {
        case 'W': warn("%s", line + 2); break;
        case 'I': detail("%s", line + 2); break;
        case 'E': note("%s", line + 2); break;
        case 'C': detail("%s; trying again with a new address layout", line + 2); result = EXIT_CLASH; break;
        case 'R': *park_addr = strtoull(line + 2, NULL, 16); result = 0; break;
        default: break;
        }
    }
    if (f) fclose(f);
    if (result != 0) {
        int st;
        waitpid(child, &st, 0);
        child = -1;
    }
    return result;
}

/*
 * The restorer has done its work: its own program text, libraries, heap and
 * parking stacks are of no further use, and a restored process should not
 * depend on thaw. They are unmapped from outside while the process is
 * stopped. Two things stay: the first thread's original stack, which the
 * kernel owns and which holds the argument list, and the page with the
 * process local storage that the kernel hands to anyone who asks for it;
 * that one is given the program's contents.
 */
static void remove_restorer(int asfd, const struct image *img, uint64_t stack_lo, uint64_t stack_hi) {
    static struct { uint64_t lo, hi; } own[1024];
    char name[64], line[1024];
    uint8_t pls[sizeof(struct _process_local_storage)];
    procfs_info pi;
    uint64_t keep_lo = 0, keep_hi = 0;
    int n = 0, failed = 0;
    if (devctl(asfd, DCMD_PROC_INFO, &pi, sizeof pi, 0) == EOK && pi.pls) {
        keep_lo = pi.pls & ~(uint64_t)(IMG_PAGE - 1);
        keep_hi = (pi.pls + sizeof pls + IMG_PAGE - 1) & ~(uint64_t)(IMG_PAGE - 1);
        if (img->h.pls && img->h.pls != pi.pls && mem_read(asfd, img->h.pls, pls, sizeof pls) == 0)
            mem_write(asfd, pi.pls, pls, sizeof pls);
    }
    snprintf(name, sizeof name, "/proc/%d/pmap", (int)child);
    FILE *f = fopen(name, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f) && n < 1024) {
        char *end;
        if (strncmp(line, "0x", 2) != 0) continue;
        own[n].lo = strtoull(line, &end, 16);
        own[n].hi = own[n].lo + (*end == ',' ? strtoull(end + 1, NULL, 16) : 0);
        n++;
    }
    fclose(f);
    for (int i = 0; i < n; i++) {
        uint64_t lo = own[i].lo, hi = own[i].hi;
        int theirs = lo < stack_hi && stack_lo < hi;
        for (uint32_t j = 0; j < img->h.nregions && !theirs; j++) {
            const struct img_region *r = &img->regions[j];
            uint64_t rlo = r->vaddr - ((r->flags & MAP_STACK) ? r->guard : 0);
            if (r->kind != REG_SKIP && lo < r->vaddr + r->size && rlo < hi) theirs = 1;
        }
        if (theirs || hi <= lo) continue;
        if (keep_lo < hi && lo < keep_hi) {
            if (lo < keep_lo && munmap_peer(child, (void *)(uintptr_t)lo, keep_lo - lo) == -1) failed++;
            if (keep_hi < hi && munmap_peer(child, (void *)(uintptr_t)keep_hi, hi - keep_hi) == -1) failed++;
        } else if (munmap_peer(child, (void *)(uintptr_t)lo, hi - lo) == -1) failed++;
    }
    if (failed) warn("%d piece(s) of the restorer could not be removed from the new process: %s", failed, strerror(errno));
}

/* What a thread does first in its new life: see arch.h. */
static void plan_resume(const struct img_thread *t, uint8_t *greg, int asfd) {
    uint8_t code[ARCH_SYSCALL_LEN + 1];
    uint64_t pc = arch_pc(greg);
    if (t->state == STATE_RUNNING || t->state == STATE_READY || t->state == STATE_STOPPED) return;
    if (mem_read(asfd, pc - ARCH_SYSCALL_LEN, code, sizeof code) == -1 || memcmp(code, arch_syscall_insn, ARCH_SYSCALL_LEN) != 0)
        die("thread %d was blocked (%s) at a place thaw does not understand (pc %#llx)", t->tid, state_name(t->state),
            (unsigned long long)pc);
    if (t->state == STATE_CONDVAR && t->syscall == __KER_SYNC_CONDVAR_WAIT) arch_condvar_to_mutex(greg);
    else if (t->state != STATE_NANOSLEEP && t->state < 24 && (t->timeout & (1u << t->state)) && code[ARCH_SYSCALL_LEN] == arch_ret_insn)
        arch_fail(greg, ETIMEDOUT);     /* its timeout cannot be carried over: it expires now */
    else arch_reenter(greg, t->syscall);
}

static void restore_usage(void) {
    note("usage: thaw restore [-dfv] [FILE|-]\n"
         "  FILE     the image (\"-\" or nothing: standard input)\n"
         "  -d       do not wait for the restored process\n"
         "  -f       go on when a file the process had open cannot be opened again\n"
         "  -v       more detail");
}

int cmd_restore(int argc, char **argv) {
    struct image img;
    char err[160], self[IMG_PATH_MAX], path[64], flags[8] = "-";
    const char *image;
    int opt, detach = 0, st;
    uint64_t park_addr = 0;
    optind = 1;
    while ((opt = getopt(argc, argv, "dfv")) != -1) {
        switch (opt) {
        case 'd': detach = 1; break;
        case 'f': strcat(flags, "f"); break;
        case 'v': verbose = 1; break;
        default: restore_usage(); return 2;
        }
    }
    if (optind + 1 < argc) { restore_usage(); return 2; }
    image = optind < argc ? argv[optind] : "-";
    if (!strcmp(image, "-")) {
        if (isatty(STDIN_FILENO)) { restore_usage(); return 2; }
        image = spool_stdin();
    }
    int ifd = open(image, O_RDONLY | O_CLOEXEC);
    if (ifd == -1) die("%s: %s", image, strerror(errno));
    if (image_read_tables(ifd, &img, err, sizeof err) == -1) die("%s: %s", image, err);
    close(ifd);

    ssize_t n = -1;
    int sfd = open("/proc/self/exefile", O_RDONLY);
    if (sfd != -1) { n = read(sfd, self, sizeof self - 1); close(sfd); }
    if (n <= 0) die("cannot find my own executable");
    self[n] = 0;
    self[strcspn(self, "\n")] = 0;

    signal(SIGINT, forward_signal);
    signal(SIGTERM, forward_signal);
    signal(SIGHUP, forward_signal);
    signal(SIGQUIT, forward_signal);

    const char *name = strrchr(img.h.exe, '/');
    name = name ? name + 1 : img.h.exe;
    const char *start = named_link(self, name);
    int result = -1;
    for (int attempt = 0; attempt < 16; attempt++) {
        result = start_restorer(start, &img, image, flags, (attempt / 4) & 1, &park_addr);
        if (result != EXIT_CLASH) break;
    }
    remove_link();
    remove_spool();
    if (result == EXIT_CLASH) die("the process's addresses are in use in every new process tried; cannot restore here");
    if (result != 0) die("restore failed");

    /* The restorer is parked. Now give its threads their real state. */
    snprintf(path, sizeof path, "/proc/%d/as", (int)child);
    int asfd = open(path, O_RDWR);
    if (asfd == -1) die("cannot control the new process: %s", strerror(errno));
    for (int waited = 0;; waited++) {
        struct park_state ps;
        if (mem_read(asfd, park_addr, &ps, sizeof ps) == -1 || ps.magic != PARK_MAGIC) die("the new process is not what was expected");
        if (ps.failed) { kill(child, SIGKILL); die("the new process could not take over the thread-local data"); }
        if (ps.parked == img.h.nthreads) break;
        if (waitpid(child, &st, WNOHANG) == child) die("the new process ended during the restore");
        if (waited > 20000) { kill(child, SIGKILL); die("the new process did not settle"); }
        usleep(1000);
    }
    procfs_status status;
    int e = devctl(asfd, DCMD_PROC_STOP, &status, sizeof status, 0);
    if (e != EOK) { kill(child, SIGKILL); die("cannot stop the new process: %s", strerror(e)); }
    int last = 0, looks = settle_stopped(asfd, 1, &last);
    if (looks < 0) { kill(child, SIGKILL); die("a thread of the new process does not stop (%s)", state_name(last)); }
    if (looks) detail("waited for the new threads to come to rest (looked %d more time(s))", looks);

    uint32_t found = 0;
    uint64_t stack_lo = 0, stack_hi = 0;
    for (pthread_t tid = 1;; tid = status.tid + 1) {
        memset(&status, 0, sizeof status);
        status.tid = tid;
        if (devctl(asfd, DCMD_PROC_TIDSTATUS, &status, sizeof status, 0) != EOK || status.tid < tid) break;
        struct img_thread *t = NULL;
        for (uint32_t i = 0; i < img.h.nthreads; i++) if (img.threads[i].tid == (int)status.tid) t = &img.threads[i];
        if (!t || status.state != STATE_STOPPED) {
            kill(child, SIGKILL);
            die("thread %d of the new process is not where it should be (%s)", (int)status.tid, state_name(status.state));
        }
        found++;
        if (status.tid == 1) { stack_lo = status.stkbase; stack_hi = status.stkbase + status.stksize; }
        pthread_t cur = status.tid;
        const char *step = "select";
        int tries = 0;
        arch_rename_owner(t->greg, t->owner, (((uint32_t)child << 16) | (uint32_t)t->tid) & 0x7fffffffu);
        plan_resume(t, t->greg, asfd);
        for (;;) {
            step = "select";
            e = devctl(asfd, DCMD_PROC_CURTHREAD, &cur, sizeof cur, 0);
            if (e == EOK) { step = "general registers"; e = devctl(asfd, DCMD_PROC_SETGREG, t->greg, t->greg_len, 0); }
            if (e == EOK && t->fpreg_len) { step = "floating-point registers"; e = devctl(asfd, DCMD_PROC_SETFPREG, t->fpreg, t->fpreg_len, 0); }
            if (e == EOK || ++tries > 300) break;
            usleep(1000);
        }
        if (e == EOK && tries) warn("thread %d took its %s only on try %d", t->tid, step, tries + 1);
        if (e != EOK) {
            kill(child, SIGKILL);
            die("cannot load thread %d's registers (%s, %u bytes): %s; the new thread was %s (flags %#x), the frozen one %s at pc %#llx",
                t->tid, step, step[0] == 'f' ? t->fpreg_len : t->greg_len, strerror(e), state_name(status.state), status.flags,
                state_name(t->state), (unsigned long long)arch_pc(t->greg));
        }
        if (SchedSet(child, t->tid, t->policy, &t->sched) == -1)
            warn("thread %d keeps a low priority: %s", t->tid, strerror(errno));
    }
    if (found != img.h.nthreads) { kill(child, SIGKILL); die("the new process has %u of %u threads", found, img.h.nthreads); }
    remove_restorer(asfd, &img, stack_lo, stack_hi);

    procfs_run run;
    memset(&run, 0, sizeof run);
    if ((e = devctl(asfd, DCMD_PROC_RUN, &run, sizeof run, 0)) != EOK) { kill(child, SIGKILL); die("cannot start the new process: %s", strerror(e)); }
    close(asfd);

    const char *exe = name;
    double ago = (clock_ns(CLOCK_REALTIME) - (double)img.h.frozen_at_ns) / 1e9;
    if (ago >= 0) note("%s continues as pid %d (was pid %d on %s, frozen %.1f s ago)", exe, (int)child, img.h.pid, img.h.host, ago);
    else note("%s continues as pid %d (was pid %d on %s; that machine's clock is ahead of this one)", exe, (int)child, img.h.pid, img.h.host);
    if (detach) return 0;
    while (waitpid(child, &st, 0) == -1 && errno == EINTR) ;
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return WEXITSTATUS(st);
}
