/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * freeze.c: capture a running process into an image.
 *
 * Everything here goes through interfaces QNX documents for debuggers and
 * system-information tools: the process's entry in /proc (stop, registers,
 * memory, threads, channels, timers), ConnectServerInfo() for its
 * connections, and the I/O messages every resource manager understands.
 * The process itself is not modified and needs no preparation.
 */
#include <devctl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/debug.h>
#include <sys/iomgr.h>
#include <sys/iomsg.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/stat.h>
#include <sys/states.h>
#include <sys/storage.h>
#include <sys/syspage.h>
#include "thaw.h"
#include "arch.h"

struct capture {
    pid_t pid;
    int   fd;               /* the process's address space in /proc, opened for control */
    int   stopped;
    int   held;             /* how many of its threads, in the order of the thread table, we have put on hold */
    int   all;              /* -a: save file-backed memory too */
    int  *peek;             /* per connection: our own duplicate of the descriptor, or -1 */
    int   passes;           /* how often the process had to be read until nothing moved meanwhile */
    int   watch;            /* give up a pass as soon as a thread moves */
    struct image img;
};

static struct capture *active;      /* resumed again if we leave early */

static int mem_read(int fd, uint64_t addr, void *buf, size_t n) {
    if (lseek(fd, (off_t)addr, SEEK_SET) == -1) return -1;
    return read(fd, buf, n) == (ssize_t)n ? 0 : -1;
}

static void proc_run(struct capture *c) {
    procfs_run run;
    if (!c->stopped) return;
    memset(&run, 0, sizeof run);
    int e = devctl(c->fd, DCMD_PROC_RUN, &run, sizeof run, 0);
    if (e != EOK) warn("cannot resume pid %d: %s", (int)c->pid, strerror(e));
    c->stopped = 0;
}

static void proc_stop(struct capture *c) {
    procfs_status st;
    int e = devctl(c->fd, DCMD_PROC_STOP, &st, sizeof st, 0);
    if (e != EOK) die("cannot stop pid %d: %s", (int)c->pid, strerror(e));
    c->stopped = 1;
}

static void wait_for_rest(struct capture *c) {
    int last = 0, looks = settle_stopped(c->fd, 0, &last);
    if (looks < 0) detail("a thread of pid %d has not come to rest two seconds after the stop request (%s)", (int)c->pid, state_name(last));
    else if (looks) detail("waited for the threads to come to rest (looked %d more time(s))", looks);
}

/*
 * Lets the process go as if thaw had never touched it: first the holds thaw
 * itself has put on its threads, then the debug stop. This is what happens
 * whenever a freeze ends early, for whatever reason.
 */
static void give_back(struct capture *c) {
    for (int i = 0; i < c->held; i++) {
        int tid = c->img.threads[i].tid;
        ThreadCtlExt(c->pid, tid, _NTO_TCTL_ONE_THREAD_CONT, (void *)(intptr_t)tid);
    }
    c->held = 0;
    proc_run(c);
}

static void resume_on_exit(void) { if (active) give_back(active); }
static void resume_on_signal(int signo) { if (active) give_back(active); _exit(128 + signo); }

/* ---- threads ---- */

static void scan_threads(struct capture *c) {
    struct image *img = &c->img;
    procfs_status st;
    size_t cap = 0;
    int rereads = 0;
    uint64_t began = clock_ns(CLOCK_MONOTONIC);
    img->h.nthreads = 0;
    for (pthread_t tid = 1;; tid = st.tid + 1) {
        memset(&st, 0, sizeof st);
        st.tid = tid;
        if (devctl(c->fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, 0) != EOK || st.tid < tid) break;
        if (st.state == STATE_DEAD) {
            warn("thread %d has ended and waits to be joined; its exit value is not carried over", (int)st.tid);
            continue;
        }
        /* A kernel call of this thread has just been completed and it is not at rest yet: its registers are not final. */
        if (thread_in_transit((int)st.state)) {
            if (clock_ns(CLOCK_MONOTONIC) - began < 2000000000ull) {
                usleep(500);
                st.tid--;
                continue;
            }
            die("thread %d of pid %d has not come to rest two seconds after the stop (%s), so its registers cannot be relied "
                "on. Nothing was written and the process carries on", (int)st.tid, (int)c->pid, state_name((int)st.state));
        }
        if (img->h.nthreads == cap) img->threads = xrealloc(img->threads, (cap = cap ? cap * 2 : 16) * sizeof *img->threads);
        struct img_thread *t = &img->threads[img->h.nthreads++];
        memset(t, 0, sizeof *t);
        t->tid = st.tid;
        t->state = st.state;
        t->policy = st.policy;
        t->priority = st.priority;
        t->real_priority = st.real_priority;
        t->syscall = st.syscall;
        t->timeout = st.timeout;
        t->tid_flags = st.tid_flags;
        t->tp = st.tls;
        t->stkbase = st.stkbase;
        t->stksize = st.stksize;
        t->sig_blocked = st.sig_blocked;
        t->blk_coid = t->blk_chid = t->blk_pid = t->blk_tid = -1;
        switch (st.state) {
        case STATE_SEND: case STATE_REPLY:
            t->blk_coid = st.blocked.connect.coid;
            t->blk_chid = st.blocked.connect.chid;
            t->blk_pid = st.blocked.connect.pid;
            break;
        case STATE_RECEIVE: t->blk_chid = st.blocked.channel.chid; break;
        case STATE_MUTEX: case STATE_CONDVAR: case STATE_SEM:
            t->blk_sync = st.blocked.sync.sync ? st.blocked.sync.sync : (uint64_t)st.blocked.sync.id;
            break;
        case STATE_JOIN: t->blk_tid = st.blocked.join.tid; break;
        default: break;
        }

        pthread_t cur = st.tid;
        procfs_greg greg;
        procfs_fpreg fpreg;
        int len = 0, e;
        if ((e = devctl(c->fd, DCMD_PROC_CURTHREAD, &cur, sizeof cur, 0)) != EOK ||
            (e = devctl(c->fd, DCMD_PROC_GETGREG, &greg, sizeof greg, &len)) != EOK)
            die("cannot read the registers of thread %d: %s", (int)st.tid, strerror(e));
        if (len <= 0 || len > IMG_GREG_MAX) die("unexpected register set size %d", len);
        memcpy(t->greg, &greg, len);
        t->greg_len = len;
        len = 0;
        if (devctl(c->fd, DCMD_PROC_GETFPREG, &fpreg, sizeof fpreg, &len) == EOK && len > 0) {
            if (len > IMG_FPREG_MAX) die("floating-point state of %d bytes is larger than this build supports", len);
            memcpy(t->fpreg, &fpreg, len);
            t->fpreg_len = len;
        }

        t->sched.sched_priority = st.priority;
        if (SchedGet(c->pid, st.tid, &t->sched) == -1) t->sched.sched_priority = st.priority;

        procfs_threadctl tc;
        memset(&tc, 0, sizeof tc);
        tc.tid = st.tid;
        tc.cmd = _NTO_TCTL_NAME;
        struct _thread_name *tn = (struct _thread_name *)tc.data;
        tn->new_name_len = -1;
        tn->name_buf_len = sizeof tc.data - sizeof *tn;
        if (devctl(c->fd, DCMD_PROC_THREADCTL, &tc, sizeof tc, 0) == EOK) {
            tn->name_buf[tn->name_buf_len - 1] = 0;
            snprintf(t->name, sizeof t->name, "%s", tn->name_buf);
        }

        /* The thread pointer leads to the thread's block of thread-local data. */
        struct _thread_local_storage tls;
        uint64_t tlsaddr = 0;
        t->owner = (((uint32_t)c->pid << 16) | (uint32_t)st.tid) & 0x7fffffffu;
        if (mem_read(c->fd, t->tp + ARCH_TP_TLS_OFFSET, &tlsaddr, sizeof tlsaddr) == 0 &&
            mem_read(c->fd, tlsaddr, &tls, sizeof tls) == 0 && tls.__pid == c->pid && tls.__tid == (int)st.tid) {
            t->tls = tlsaddr;
            t->owner = tls.__owner & 0x7fffffffu;
        } else {
            warn("thread %d: thread-local block not found where expected; getpid() may be stale after a restore", (int)st.tid);
        }

        /*
         * A stopped process still has kernel calls completed for it: a sleep
         * or a timeout runs out, a pulse arrives. If that happened to this
         * thread between reading its state and reading its registers, the
         * two do not belong together: read it again.
         */
        procfs_status now;
        memset(&now, 0, sizeof now);
        now.tid = st.tid;
        if (devctl(c->fd, DCMD_PROC_TIDSTATUS, &now, sizeof now, 0) == EOK && now.tid == st.tid &&
            (now.state != st.state || now.syscall != st.syscall) && rereads < 8) {
            rereads++;
            img->h.nthreads--;
            st.tid--;
            continue;
        }
        rereads = 0;
    }
    if (img->h.nthreads == 0) die("pid %d has no threads to save", (int)c->pid);
}

/*
 * Is every thread still as it was saved? Returns the number of one that is
 * not, or 0. A thread saved in a sleep does not count: when its sleep runs
 * out nothing but its own registers changes, and it is saved as sleeping,
 * so after a restore it starts that sleep again either way.
 */
static int thread_moved(struct capture *c) {
    struct image *img = &c->img;
    procfs_status st;
    uint32_t i = 0;
    for (pthread_t tid = 1;; tid = st.tid + 1) {
        memset(&st, 0, sizeof st);
        st.tid = tid;
        if (devctl(c->fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, 0) != EOK || st.tid < tid) break;
        if (st.state == STATE_DEAD) continue;
        if (i == img->h.nthreads) return (int)st.tid;
        const struct img_thread *t = &img->threads[i++];
        if ((int)t->tid != (int)st.tid) return (int)st.tid;
        if (t->state == STATE_NANOSLEEP) continue;
        if ((int)t->state != (int)st.state || (int)t->syscall != (int)st.syscall) return (int)st.tid;
    }
    return i == img->h.nthreads ? 0 : (int)img->threads[i].tid;
}

/* ---- connections: file descriptors and side-channel connections ---- */

static void release_peeks(struct capture *c) {
    for (uint32_t i = 0; c->peek && i < c->img.h.nconns; i++)
        if (c->peek[i] != -1) close(c->peek[i]);
    free(c->peek);
    c->peek = NULL;
}

/*
 * Look at what another process's file descriptor is open on. This is what
 * "pidin fds" does: attach to the same server and ask it, with the standard
 * _IO_DUP message, to bind our connection to the same open file. Path,
 * offset and open mode then come from the usual calls on our duplicate.
 */
static int peek_descriptor(struct capture *c, const struct _server_info *si, struct img_conn *k) {
    struct _io_dup dup;
    struct _fdinfo info;
    struct stat sb;
    int fd = ConnectAttach(si->nd, si->pid, si->chid, 0, _NTO_COF_CLOEXEC);
    if (fd == -1) return -1;
    memset(&dup, 0, sizeof dup);
    dup.type = _IO_DUP;
    dup.combine_len = sizeof dup;
    dup.info.nd = si->nd;
    dup.info.pid = c->pid;
    dup.info.chid = si->chid;
    dup.info.scoid = si->scoid;
    dup.info.coid = k->coid;
    if (MsgSend(fd, &dup, sizeof dup, NULL, 0) == -1) {
        ConnectDetach(fd);
        return -1;
    }
    memset(&info, 0, sizeof info);
    k->path[0] = 0;
    if (iofdinfo(fd, _FDINFO_FLAG_LOCALPATH, &info, k->path, sizeof k->path) == -1) k->path[0] = 0;
    k->path[sizeof k->path - 1] = 0;
    k->ioflag = info.ioflag;
    k->offset = info.offset;
    k->size = info.size;
    k->mode = info.mode;
    if (fstat(fd, &sb) == 0) { k->mode = sb.st_mode; if (S_ISREG(sb.st_mode)) k->size = sb.st_size; }
    k->is_tty = isatty(fd) ? 1 : 0;
    if (S_ISREG(k->mode)) {
        off_t pos = lseek(fd, 0, SEEK_CUR);
        if (pos != -1) k->offset = pos;
    }
    return fd;
}

static void scan_connections(struct capture *c) {
    struct image *img = &c->img;
    size_t cap = 0;
    release_peeks(c);
    img->h.nconns = 0;
    for (int side = 0; side < 2; side++) {
        int coid = side ? _NTO_SIDE_CHANNEL : 0;
        for (;;) {
            struct _server_info si;
            int found = ConnectServerInfo(c->pid, coid, &si);
            if (found == -1 || (!side && (found & _NTO_SIDE_CHANNEL))) break;
            if (img->h.nconns == cap) {
                cap = cap ? cap * 2 : 16;
                img->conns = xrealloc(img->conns, cap * sizeof *img->conns);
                c->peek = xrealloc(c->peek, cap * sizeof *c->peek);
            }
            struct img_conn *k = &img->conns[img->h.nconns];
            memset(k, 0, sizeof *k);
            c->peek[img->h.nconns++] = -1;
            k->coid = found;
            k->srv_pid = si.pid;
            k->srv_chid = si.chid;
            k->srv_scoid = si.scoid;
            k->coflags = si.flags;
            k->dup_of = -1;
            k->kind = CON_LOST;
            if (si.flags & _NTO_COF_DEAD) ;
            else if (si.pid == c->pid) k->kind = CON_SELF;
            else if (found == SYSMGR_COID && si.pid == SYSMGR_PID) k->kind = CON_SYS;
            else if (!side) {
                int fd = peek_descriptor(c, &si, k);
                c->peek[img->h.nconns - 1] = fd;
                if (fd == -1) ;
                else if (k->is_tty) k->kind = CON_INHERIT;
                else if ((S_ISREG(k->mode) || S_ISDIR(k->mode) || S_ISCHR(k->mode)) && k->path[0] == '/') k->kind = CON_PATH;
                else if (found <= STDERR_FILENO) k->kind = CON_INHERIT;     /* a pipe or socket as a standard stream */
            }
            coid = found + 1;
        }
    }

    /* Descriptors that share one open file (dup(), "2>&1") must share it again. */
    for (uint32_t i = 0; i < img->h.nconns; i++) {
        struct img_conn *a = &img->conns[i];
        if (a->kind != CON_PATH || a->dup_of >= 0) continue;
        for (uint32_t j = i + 1; j < img->h.nconns; j++) {
            struct img_conn *b = &img->conns[j];
            if (b->kind != CON_PATH || b->dup_of >= 0 || b->srv_pid != a->srv_pid || b->srv_chid != a->srv_chid ||
                b->ioflag != a->ioflag || b->offset != a->offset || strcmp(a->path, b->path) != 0) continue;
            if (!S_ISREG(a->mode)) { b->dup_of = a->coid; continue; }
            /* Same file, same position: move one and see whether the other follows. */
            if (lseek(c->peek[i], 1, SEEK_CUR) != -1) {
                off_t other = lseek(c->peek[j], 0, SEEK_CUR);
                lseek(c->peek[i], (off_t)a->offset, SEEK_SET);
                if (other == (off_t)a->offset + 1) b->dup_of = a->coid;
            }
        }
    }
}

/* ---- channels, timers, interrupts ---- */

static void scan_channels(struct capture *c) {
    struct image *img = &c->img;
    int n = 0, got = 0;
    free(img->channels); img->channels = NULL; img->h.nchannels = 0;
    if (devctl(c->fd, DCMD_PROC_CHANNELS, NULL, 0, &n) != EOK || n <= 0) return;
    procfs_channel *ch = xcalloc(n + 8, sizeof *ch);
    if (devctl(c->fd, DCMD_PROC_CHANNELS, ch, (n + 8) * sizeof *ch, &got) == EOK) {
        if (got > n + 8) got = n + 8;
        img->channels = xcalloc(got, sizeof *img->channels);
        for (int i = 0; i < got; i++) {
            struct img_channel *k = &img->channels[img->h.nchannels++];
            k->chid = ch[i].chid;
            k->flags = ch[i].flags;
            k->type = ch[i].type;
            k->pulses_queued = ch[i].pulse_queue_depth;
            k->sends_queued = ch[i].send_queue_depth;
        }
    }
    free(ch);
}

static void scan_timers(struct capture *c) {
    struct image *img = &c->img;
    int n = 0, got = 0;
    free(img->timers); img->timers = NULL; img->h.ntimers = 0;
    if (devctl(c->fd, DCMD_PROC_TIMERS, NULL, 0, &n) != EOK || n <= 0) return;
    procfs_timer *tm = xcalloc(n + 8, sizeof *tm);
    if (devctl(c->fd, DCMD_PROC_TIMERS, tm, (n + 8) * sizeof *tm, &got) == EOK) {
        if (got > n + 8) got = n + 8;
        img->timers = xcalloc(got, sizeof *img->timers);
        for (int i = 0; i < got; i++) {
            struct img_timer *k = &img->timers[img->h.ntimers++];
            k->id = tm[i].id;
            k->flags = tm[i].info.flags;
            k->clockid = tm[i].info.clockid;
            k->tid = tm[i].info.tid;
            k->remaining_ns = tm[i].info.otime.nsec;
            k->interval_ns = tm[i].info.itime.interval_nsec;
            k->event = tm[i].info.event;
        }
    }
    free(tm);
}

static int count_interrupts(struct capture *c) {
    int n = 0;
    if (devctl(c->fd, DCMD_PROC_IRQS, NULL, 0, &n) != EOK) return 0;
    return n;
}

/* ---- is this a good moment? ---- */

/*
 * A thread that is in the middle of a short request to a server (a write to
 * a file, a memory request to the process manager) would have that request
 * carried out for the old process and then repeated by the new one. Such
 * moments pass within microseconds, so the caller lets the process run on
 * for a moment and stops it again.
 */
static int bad_moment(struct capture *c, char *why, size_t len) {
    struct image *img = &c->img;
    for (uint32_t i = 0; i < img->h.nthreads; i++) {
        const struct img_thread *t = &img->threads[i];
        if (t->state == STATE_WAITPAGE || t->state == STATE_WAITCTX) {
            snprintf(why, len, "thread %d is waiting for memory", t->tid);
            return 1;
        }
        if (t->state != STATE_SEND && t->state != STATE_REPLY) continue;
        for (uint32_t j = 0; j < img->h.nconns; j++) {
            const struct img_conn *k = &img->conns[j];
            if (k->coid != t->blk_coid) continue;
            if (k->kind == CON_SYS || k->kind == CON_SELF || k->kind == CON_PATH) {
                snprintf(why, len, "thread %d is in the middle of a request (%s)", t->tid,
                         k->kind == CON_SYS ? "process manager" : k->kind == CON_SELF ? "own channel" : k->path);
                return 1;
            }
        }
    }
    for (uint32_t i = 0; i < img->h.nchannels; i++)
        if (img->channels[i].pulses_queued) {
            snprintf(why, len, "channel %u has %u pulse(s) waiting", img->channels[i].chid, img->channels[i].pulses_queued);
            return 1;
        }
    return 0;
}

/* ---- memory ---- */

static void add_page(struct image *img, uint64_t vaddr, const void *data) {
    if (img->npages == img->pages_cap) {
        img->pages_cap = img->pages_cap ? img->pages_cap * 2 : 256;
        img->pages = xrealloc(img->pages, img->pages_cap * sizeof *img->pages);
    }
    img->pages[img->npages].vaddr = vaddr;
    memcpy(img->pages[img->npages].data, data, IMG_PAGE);
    img->npages++;
}

enum { CHUNK = 64 * IMG_PAGE };
static uint8_t chunk[CHUNK], filechunk[CHUNK];

/* Reads part of a region; pages that cannot be read (guard pages) count as empty. */
static void read_chunk(struct capture *c, uint64_t addr, size_t n) {
    if (mem_read(c->fd, addr, chunk, n) == 0) return;
    for (size_t off = 0; off < n; off += IMG_PAGE)
        if (mem_read(c->fd, addr + off, chunk + off, IMG_PAGE) == -1) memset(chunk + off, 0, IMG_PAGE);
}

/* Saves a region. With c->watch it gives up as soon as a thread has moved, and returns that thread. */
static int save_region(struct capture *c, struct img_region *r) {
    for (uint64_t off = 0; off < r->size; off += CHUNK) {
        size_t n = r->size - off < CHUNK ? (size_t)(r->size - off) : CHUNK;
        int moved = c->watch ? thread_moved(c) : 0;
        if (moved) return moved;
        read_chunk(c, r->vaddr + off, n);
        for (size_t p = 0; p < n; p += IMG_PAGE)
            if (!page_is_zero(chunk + p)) { add_page(&c->img, r->vaddr + off + p, chunk + p); r->saved_pages++; }
    }
    return 0;
}

/* Is the region still exactly what the file holds? Then the image only needs to name the file. */
static int same_as_file(struct capture *c, struct img_region *r) {
    struct stat sb;
    int fd = open(r->path, O_RDONLY);
    uint64_t sum = FNV_INIT;
    if (fd == -1) return 0;
    if (fstat(fd, &sb) == -1 || !S_ISREG(sb.st_mode)) { close(fd); return 0; }
    for (uint64_t off = 0; off < r->size; off += CHUNK) {
        size_t n = r->size - off < CHUNK ? (size_t)(r->size - off) : CHUNK;
        ssize_t got = pread(fd, filechunk, n, (off_t)(r->offset + off));
        if (got < 0) { close(fd); return 0; }
        memset(filechunk + got, 0, n - got);
        read_chunk(c, r->vaddr + off, n);
        if (memcmp(chunk, filechunk, n) != 0) { close(fd); return 0; }
        sum = fnv1a(sum, chunk, n);
    }
    close(fd);
    r->checksum = sum;
    return 1;
}

static int scan_regions(struct capture *c) {
    struct image *img = &c->img;
    char name[64], line[1024];
    size_t cap = 0;
    int moved = 0;
    snprintf(name, sizeof name, "/proc/%d/pmap", (int)c->pid);
    FILE *f = fopen(name, "r");
    if (!f) die("%s: %s", name, strerror(errno));
    img->h.nregions = 0;
    img->npages = 0;
    img->h.mem_total = 0;
    while (!moved && fgets(line, sizeof line, f)) {
        /* vaddr,size,flags,prot,maxprot,dev,ino,offset,rsv,guardsize,refcnt,mapcnt,path,asinfo */
        char *field[14], *p = line;
        int nf = 0;
        while (nf < 14 && p) {
            field[nf++] = p;
            p = strchr(p, ',');
            if (p) *p++ = 0;
        }
        if (nf < 13 || strncmp(field[0], "0x", 2) != 0) continue;
        if (img->h.nregions == cap) img->regions = xrealloc(img->regions, (cap = cap ? cap * 2 : 64) * sizeof *img->regions);
        struct img_region *r = &img->regions[img->h.nregions++];
        memset(r, 0, sizeof *r);
        r->vaddr = strtoull(field[0], NULL, 16);
        r->size = strtoull(field[1], NULL, 16);
        r->flags = (uint32_t)strtoul(field[2], NULL, 16);
        uint32_t prot = (uint32_t)strtoul(field[3], NULL, 16);      /* pmap prints 1 = read, 2 = write, 4 = execute */
        r->prot = ((prot & 1) ? PROT_READ : 0) | ((prot & 2) ? PROT_WRITE : 0) | ((prot & 4) ? PROT_EXEC : 0);
        r->offset = strtoull(field[7], NULL, 16);
        r->guard = (uint32_t)strtoul(field[9], NULL, 16);
        field[12][strcspn(field[12], "\r\n")] = 0;
        snprintf(r->path, sizeof r->path, "%s", field[12]);
        if ((r->vaddr | r->size) & (IMG_PAGE - 1)) die("region %#llx is not page aligned", (unsigned long long)r->vaddr);
        img->h.mem_total += r->size;

        int from_file = r->path[0] == '/', writable = (r->prot & PROT_WRITE) != 0;
        int shared = (r->flags & MAP_TYPE) == MAP_SHARED;
        if (from_file && !writable && !c->all && same_as_file(c, r)) {
            r->kind = REG_FILE;
        } else if ((r->flags & MAP_PHYS) && !from_file) {
            r->kind = REG_SKIP;
            warn("device memory at %#llx (%llu bytes) is not saved", (unsigned long long)r->vaddr, (unsigned long long)r->size);
        } else {
            r->kind = REG_SAVED;
            if (shared && writable) {
                r->rflags |= REGF_WAS_SHARED;
                warn("shared memory %s at %#llx comes back as a private copy", r->path, (unsigned long long)r->vaddr);
            }
            moved = save_region(c, r);
        }
    }
    fclose(f);
    img->h.saved_pages = img->npages;
    if (img->h.nregions == 0) die("%s lists no memory", name);
    return moved;
}

/* ---- the process as a whole ---- */

/* Reads a small /proc file; returns its length without trailing line ends or 0 bytes. */
static size_t read_text_file(const char *path, char *buf, size_t len) {
    int fd = open(path, O_RDONLY);
    memset(buf, 0, len);
    if (fd == -1) return 0;
    ssize_t n = read(fd, buf, len - 1);
    close(fd);
    if (n < 0) n = 0;
    while (n > 0 && (buf[n - 1] == 0 || buf[n - 1] == '\n')) buf[--n] = 0;
    return (size_t)n;
}

static void scan_process(struct capture *c) {
    struct img_header *h = &c->img.h;
    procfs_info pi;
    char name[64];
    int e = devctl(c->fd, DCMD_PROC_INFO, &pi, sizeof pi, 0);
    if (e != EOK) die("cannot read process information: %s", strerror(e));
    memcpy(h->magic, IMG_MAGIC, sizeof IMG_MAGIC);
    h->version = IMG_VERSION;
    h->arch = ARCH_ID;
    h->page_size = IMG_PAGE;
    h->header_size = sizeof *h;
    h->sz_thread = sizeof(struct img_thread);
    h->sz_region = sizeof(struct img_region);
    h->sz_conn = sizeof(struct img_conn);
    h->sz_channel = sizeof(struct img_channel);
    h->sz_timer = sizeof(struct img_timer);
    h->pid = pi.pid;
    h->ppid = pi.parent;
    h->uid = pi.uid; h->gid = pi.gid; h->euid = pi.euid; h->egid = pi.egid;
    h->umask = pi.umask;
    h->proc_flags = pi.flags;
    h->sigstub = pi.sigstub;
    h->pls = pi.pls;
    h->sig_ignore = pi.sig_ignore;
    h->sig_pending = pi.sig_pending;
    h->cycles_per_sec = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    snprintf(name, sizeof name, "/proc/%d/exefile", (int)c->pid);
    read_text_file(name, h->exe, sizeof h->exe);
    snprintf(name, sizeof name, "/proc/%d/cmdline", (int)c->pid);
    size_t len = read_text_file(name, h->cmdline, sizeof h->cmdline);
    h->cmdline_len = len ? (uint32_t)len + 1 : 0;
    gethostname(h->host, sizeof h->host - 1);
}

static int sigset_empty(const sigset_t *s) {
    for (int i = 1; i <= 56; i++) if (sigismember(s, i) == 1) return 0;
    return 1;
}

/* Stops the process at a good moment and reads all of it. It stays stopped. */
static void capture(struct capture *c) {
    struct image *img = &c->img;
    char why[IMG_PATH_MAX + 96] = "";
    uint64_t t0 = 0;
    int tries;
    for (tries = 0;; tries++) {
        proc_stop(c);
        t0 = clock_ns(CLOCK_MONOTONIC);
        img->h.frozen_at_ns = clock_ns(CLOCK_REALTIME);
        scan_channels(c);           /* first: pulses queued now were waiting before the stop; later ones arrive because of it */
        wait_for_rest(c);
        scan_threads(c);
        scan_connections(c);
        if (!bad_moment(c, why, sizeof why)) break;
        if (tries == 40) {
            warn("%s; going ahead anyway (that request is made again after a restore)", why);
            break;
        }
        detail("%s: letting it finish", why);
        proc_run(c);
        usleep(1000 * (tries + 1));
    }
    /*
     * A stopped process still has kernel calls completed for it: a sleep runs
     * out, a pulse or a reply arrives. A thread to which that happens while
     * the memory is being read no longer matches what was saved of it, and
     * the kernel may have written into memory that was already read. Each
     * thread can do this once, then it is stopped for good; so read again
     * until a pass goes through with every thread as it was at its start.
     * Only such a pass makes an image. Should there be none after as many
     * passes as that reasoning allows, the freeze is given up: an image that
     * may not fit together is worse than none.
     */
    for (int pass = 1;; pass++) {
        scan_process(c);
        scan_timers(c);
        c->watch = 1;
        int moved = scan_regions(c);
        if (!moved) moved = thread_moved(c);
        c->passes = pass;
        if (!moved) break;
        if (pass > (int)img->h.nthreads + 2)
            die("thread %d finished a kernel call while the memory was being read, and after %d passes that still happens: "
                "no image that fits together can be taken at this moment. Nothing was written and the process carries on",
                moved, pass);
        detail("thread %d finished a kernel call while the memory was being read: reading again", moved);
        scan_threads(c);
        scan_connections(c);
        scan_channels(c);
    }
    release_peeks(c);
    img->h.stop_ns = clock_ns(CLOCK_MONOTONIC) - t0;

    int irqs = count_interrupts(c);
    if (irqs > 0) warn("the process has %d interrupt handler(s) attached; hardware interrupts are not carried over", irqs);
    if (!sigset_empty(&img->h.sig_pending)) warn("pending signals are not carried over");
    if (img->h.sigstub) warn("the process has installed signal handlers; they are not carried over (README: limits)");
    for (uint32_t i = 0; i < img->h.nconns; i++) {
        const struct img_conn *k = &img->conns[i];
        if (k->kind != CON_LOST) continue;
        if (k->coid & _NTO_SIDE_CHANNEL)
            warn("connection %ds to pid %d is not carried over", k->coid & ~_NTO_SIDE_CHANNEL, k->srv_pid);
        else warn("fd %d (%s%sserver pid %d) is not carried over: it will be closed in the restored process", k->coid,
                  k->path, k->path[0] ? ", " : "", k->srv_pid);
    }
}

/* ---- command line ---- */

static pid_t find_process(const char *arg) {
    char *end;
    long n = strtol(arg, &end, 10);
    if (*arg && !*end && n > 0) return (pid_t)n;
    DIR *d = opendir("/proc");
    struct dirent *de;
    pid_t found = 0;
    int matches = 0;
    if (!d) die("/proc: %s", strerror(errno));
    while ((de = readdir(d))) {
        char path[64], exe[IMG_PATH_MAX];
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 1 || pid == getpid()) continue;
        snprintf(path, sizeof path, "/proc/%d/exefile", (int)pid);
        read_text_file(path, exe, sizeof exe);
        const char *base = strrchr(exe, '/');
        base = base ? base + 1 : exe;
        if (!strcmp(base, arg) || !strcmp(exe, arg)) { found = pid; matches++; }
    }
    closedir(d);
    if (matches == 0) die("no process named %s", arg);
    if (matches > 1) die("%d processes are named %s: give a process id", matches, arg);
    return found;
}

static void freeze_usage(void) {
    note("usage: thaw freeze [-akns] [-o FILE] [-v] PID|NAME\n"
         "  -o FILE  write the image to FILE (\"-\": standard output); default NAME.thaw\n"
         "  -k       end the original process once the image is written\n"
         "  -s       leave the original suspended (thaw resume PID continues it, thaw resume -k PID ends it)\n"
         "  -a       self-contained image: also save memory that is mapped from files\n"
         "  -n       only report what would be saved and what would be lost (exit status 3 if anything would be)\n"
         "  -v       more detail");
}

/*
 * The end of a dry run: one list of what would not come through, whatever
 * part of the capture noticed it. The exit status says whether there is
 * anything on it: 0 nothing that Thaw can see, 3 something.
 */
static int not_carried_over(const struct image *img) {
    const char *w;
    int n = 0;
    printf("\nnot carried over\n");
    for (int i = 0; (w = kept_warning(i)); i++, n++) printf("  %s\n", w);
    for (uint32_t i = 0; i < img->h.nchannels; i++)
        if (img->channels[i].pulses_queued) {
            printf("  channel %u: %u pulse(s) that arrived while the process was held are dropped\n", img->channels[i].chid,
                   img->channels[i].pulses_queued);
            n++;
        }
    if (!n) printf("  nothing that thaw can see (README: limits lists what it cannot)\n");
    fflush(stdout);
    return n ? 3 : 0;
}

/* Has the process ended? (One that only waits to be collected by its parent counts as ended.) */
static int process_gone(pid_t pid, int look_closer) {
    char path[64];
    procfs_info pi;
    int gone = 0, st;
    if (kill(pid, 0) == -1 && errno == ESRCH) return 1;
    /* A child of ours (the new process of a restore that is given up) waits for us to collect it. */
    if (waitpid(pid, &st, WNOHANG) == pid) return 1;
    if (!look_closer) return 0;
    snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd == -1) return errno == ENOENT;
    if (devctl(fd, DCMD_PROC_INFO, &pi, sizeof pi, 0) == EOK && (pi.num_threads == 0 || (pi.flags & _NTO_PF_ZOMBIE))) gone = 1;
    close(fd);
    return gone;
}

/*
 * Ends a process whose threads are all on hold, without letting it execute
 * another instruction of its program. A held thread does not act on a
 * signal, so one thread is let go: the kernel ends the process as that
 * thread heads back to user mode. Nobody may be attached to the process as
 * a debugger at this point, or it would wait for that debugger forever.
 */
int end_held_process(pid_t pid, const int *tids, int ntids, int first) {
    kill(pid, SIGKILL);
    ThreadCtlExt(pid, first, _NTO_TCTL_ONE_THREAD_CONT, (void *)(intptr_t)first);
    for (int waited = 0; waited < 3000; waited++) {
        if (process_gone(pid, waited >= 200 && waited % 100 == 0)) {
            detail("pid %d was gone after %d ms%s", (int)pid, waited, waited > 500 ? " (all threads had to be let go)" : "");
            return 0;
        }
        usleep(1000);
        if (waited == 500)              /* the signal was waiting for another thread: let them all go */
            for (int i = 0; i < ntids; i++) ThreadCtlExt(pid, tids[i], _NTO_TCTL_ONE_THREAD_CONT, (void *)(intptr_t)tids[i]);
    }
    return -1;
}

/* thaw resume [-k] PID: let a process that "freeze -s" left suspended continue, or end it. */
int cmd_resume(int argc, char **argv) {
    int opt, end = 0, n = 0, tids[1024];
    optind = 1;
    while ((opt = getopt(argc, argv, "k")) != -1) {
        if (opt == 'k') end = 1;
        else { note("usage: thaw resume [-k] PID|NAME"); return 2; }
    }
    if (optind + 1 != argc) { note("usage: thaw resume [-k] PID|NAME\n  -k       end the suspended process instead"); return 2; }
    pid_t pid = find_process(argv[optind]);
    char path[64];
    procfs_status st;
    snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd == -1) die("no process with id %d", (int)pid);
    for (pthread_t tid = 1; n < 1024; tid = st.tid + 1) {
        memset(&st, 0, sizeof st);
        st.tid = tid;
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, 0) != EOK || st.tid < tid) break;
        tids[n++] = st.tid;
    }
    close(fd);
    if (n == 0) die("pid %d has no threads", (int)pid);
    if (end) {
        if (end_held_process(pid, tids, n, tids[0]) == -1) die("pid %d has not ended", (int)pid);
        note("pid %d ended", (int)pid);
        return 0;
    }
    for (int i = 0; i < n; i++)
        if (ThreadCtlExt(pid, tids[i], _NTO_TCTL_ONE_THREAD_CONT, (void *)(intptr_t)tids[i]) == -1)
            die("cannot continue thread %d of pid %d: %s", tids[i], (int)pid, strerror(errno));
    note("pid %d continues (%d thread(s))", (int)pid, n);
    return 0;
}

int cmd_freeze(int argc, char **argv) {
    struct capture c;
    const char *outname = NULL;
    char defname[IMG_PATH_MAX + 8], tmpname[IMG_PATH_MAX + 16], path[64], b1[32], b2[32];
    int opt, kill_after = 0, leave_stopped = 0, dry = 0, outfd = -1, to_stdout = 0;
    memset(&c, 0, sizeof c);
    optind = 1;
    while ((opt = getopt(argc, argv, "akno:sv")) != -1) {
        switch (opt) {
        case 'a': c.all = 1; break;
        case 'k': kill_after = 1; break;
        case 'n': dry = 1; break;
        case 'o': outname = optarg; break;
        case 's': leave_stopped = 1; break;
        case 'v': verbose = 1; break;
        default: freeze_usage(); return 2;
        }
    }
    if (optind + 1 != argc || (kill_after && leave_stopped)) { freeze_usage(); return 2; }
    c.pid = find_process(argv[optind]);
    if (c.pid == getpid() || c.pid == getppid()) die("refusing to freeze thaw itself or the shell that runs it");
    if (c.pid == SYSMGR_PID) die("refusing to freeze the process manager");

    snprintf(path, sizeof path, "/proc/%d/as", (int)c.pid);
    c.fd = open(path, O_RDWR);
    if (c.fd == -1) {
        if (errno == ENOENT) die("no process with id %d", (int)c.pid);
        if (errno == EBUSY) die("pid %d is being debugged by another program", (int)c.pid);
        die("cannot control pid %d: %s (root, or the same user with debug abilities, is needed)", (int)c.pid, strerror(errno));
    }
    /* If we die while the process is stopped, the kernel lets it run again. */
    uint32_t flag = _DEBUG_FLAG_RLC;
    devctl(c.fd, DCMD_PROC_SET_FLAG, &flag, sizeof flag, 0);
    active = &c;
    atexit(resume_on_exit);
    signal(SIGINT, resume_on_signal);
    signal(SIGTERM, resume_on_signal);
    signal(SIGHUP, resume_on_signal);
    signal(SIGPIPE, resume_on_signal);

    capture(&c);
    const char *exe = strrchr(c.img.h.exe, '/');
    exe = exe ? exe + 1 : c.img.h.exe[0] ? c.img.h.exe : "process";

    if (dry) {
        proc_run(&c);
        image_print(&c.img, stdout, verbose);
        return not_carried_over(&c.img);
    }
    if (!kill_after && !leave_stopped) proc_run(&c);     /* the original runs on while we write */

    if (!outname) { snprintf(defname, sizeof defname, "%s.thaw", exe); outname = defname; }
    if (!strcmp(outname, "-")) {
        to_stdout = 1;
        outfd = STDOUT_FILENO;
        if (isatty(outfd)) die("refusing to write an image to a terminal");
    } else {
        snprintf(tmpname, sizeof tmpname, "%s.part", outname);
        outfd = open(tmpname, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (outfd == -1) die("%s: %s", tmpname, strerror(errno));
    }
    uint64_t sum = 0;
    int e = image_write(outfd, &c.img, &sum) == -1 ? (errno ? errno : EIO) : 0;
    /*
     * What follows decides who goes on, the original or a copy, and is not
     * to be cut in two by a signal to thaw: until the image is complete a
     * failure gives the original back, afterwards nothing does.
     */
    sigset_t hold_off, before;
    sigemptyset(&hold_off);
    sigaddset(&hold_off, SIGINT);
    sigaddset(&hold_off, SIGTERM);
    sigaddset(&hold_off, SIGHUP);
    sigaddset(&hold_off, SIGPIPE);
    sigprocmask(SIG_BLOCK, &hold_off, &before);
    if (!e && (kill_after || leave_stopped)) {
        /*
         * The process must not execute another instruction: anything it did
         * now would happen a second time in the restored process. Its threads
         * are put on hold while the debug stop is still in force, and only
         * then is the image made complete with its seal. Whoever has a
         * complete image of this kind therefore knows that the original does
         * not run. If a thread cannot be held, the image stays without its
         * seal, so that no restore accepts it, and the process is let go.
         */
        for (uint32_t i = 0; i < c.img.h.nthreads; i++) {
            int tid = c.img.threads[i].tid;
            if (ThreadCtlExt(c.pid, tid, _NTO_TCTL_ONE_THREAD_HOLD, (void *)(intptr_t)tid) == -1) {
                int he = errno;
                if (!to_stdout) unlink(tmpname);
                die("cannot hold thread %d of pid %d: %s. The image was left incomplete, so that nothing can be restored "
                    "from it, and the process carries on", tid, (int)c.pid, strerror(he));
            }
            c.held = (int)i + 1;
        }
    }
    if (!e && image_seal(outfd, sum) == -1) e = errno ? errno : EIO;
    if (!e && !to_stdout && (fsync(outfd) == -1 || close(outfd) == -1 || rename(tmpname, outname) == -1)) e = errno;
    if (e) {
        if (!to_stdout) unlink(tmpname);
        die("cannot write the image: %s (the process carries on)", strerror(e));
    }
    c.held = 0;         /* the image is complete: from here on the holds are not ours to undo */
    detail("image checksum %016llx", (unsigned long long)sum);

    uint64_t bytes = sizeof c.img.h + c.img.h.nthreads * sizeof *c.img.threads + c.img.h.nregions * sizeof *c.img.regions +
                     c.img.h.nconns * sizeof *c.img.conns + c.img.h.nchannels * sizeof *c.img.channels +
                     c.img.h.ntimers * sizeof *c.img.timers + c.img.npages * sizeof *c.img.pages + 16;
    const char *after = "it runs on";
    int result = 0;
    if (leave_stopped) after = "original left suspended (thaw resume PID continues it, thaw resume -k PID ends it)";
    if (kill_after) after = "original ended";
    /* The debug stop is lifted and the process let go of completely; held threads stay where they are. */
    proc_run(&c);
    active = NULL;
    close(c.fd);
    if (kill_after) {
        int tids[1024], n = 0, first = c.img.threads[0].tid;
        for (uint32_t i = 0; i < c.img.h.nthreads && n < 1024; i++) tids[n++] = c.img.threads[i].tid;
        for (uint32_t i = 0; i < c.img.h.nthreads; i++) {      /* a thread that sits in a kernel call is the first choice */
            int s = c.img.threads[i].state;
            if (s != STATE_RUNNING && s != STATE_READY && s != STATE_STOPPED) { first = c.img.threads[i].tid; break; }
        }
        if (end_held_process(c.pid, tids, n, first) == -1) {
            warn("pid %d has not ended. It is on hold and does not run; \"thaw resume -k %d\" tries again", (int)c.pid, (int)c.pid);
            after = "original NOT ended";
            result = 1;
        }
    }
    sigprocmask(SIG_SETMASK, &before, NULL);
    if (c.passes > 1) detail("the process was read %d times before a pass went through with no thread moving", c.passes);
    note("froze %s (pid %d): %u thread(s), %s of memory in %llu pages, held for %.1f ms; image %s (%s); %s", exe, (int)c.pid,
         c.img.h.nthreads, fmt_size(c.img.npages * (uint64_t)IMG_PAGE, b1, sizeof b1), (unsigned long long)c.img.npages,
         c.img.h.stop_ns / 1e6, to_stdout ? "on standard output" : outname, fmt_size(bytes, b2, sizeof b2), after);
    return result;
}
