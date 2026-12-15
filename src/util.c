/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * util.c: messages, small helpers and names for the report output.
 */
#include <devctl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/debug.h>
#include <sys/procfs.h>
#include <sys/states.h>
#include <sys/kercalls.h>
#include "thaw.h"

int verbose;

/* Every warning is also kept, so that a dry run can list at its end what would not come through. */
static char kept[32][240];
static int nkept;

const char *kept_warning(int i) { return i >= 0 && i < nkept ? kept[i] : NULL; }

static void vsay(const char *prefix, const char *fmt, va_list ap) {
    char buf[1024];
    int n = snprintf(buf, sizeof buf, "thaw: %s", prefix);
    n += vsnprintf(buf + n, sizeof buf - n - 1, fmt, ap);
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    (void)!write(STDERR_FILENO, buf, n);        /* one write: lines stay whole */
}

void note(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsay("", fmt, ap); va_end(ap); }
void warn(const char *fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    vsay("warning: ", fmt, ap);
    if (nkept < (int)(sizeof kept / sizeof kept[0])) vsnprintf(kept[nkept++], sizeof kept[0], fmt, aq);
    va_end(aq);
    va_end(ap);
}
void detail(const char *fmt, ...) {
    if (!verbose) return;
    va_list ap; va_start(ap, fmt); vsay("", fmt, ap); va_end(ap);
}
void die(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsay("", fmt, ap); va_end(ap);
    exit(1);
}

void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

void *xrealloc(void *p, size_t size) {
    p = realloc(p, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

uint64_t fnv1a(uint64_t h, const void *data, size_t n) {
    const unsigned char *p = data;
    while (n--) { h ^= *p++; h *= 0x100000001b3ULL; }
    return h;
}

uint64_t clock_ns(clockid_t id) {
    struct timespec ts;
    clock_gettime(id, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

int read_full(int fd, void *buf, size_t n) {
    char *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r == 0) { errno = 0; return -1; }
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        p += r; n -= r;
    }
    return 0;
}

int write_full(int fd, const void *buf, size_t n) {
    const char *p = buf;
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        p += r; n -= r;
    }
    return 0;
}

/*
 * Is a thread of a stopped process still on its way? A stop request returns
 * as soon as the process is marked as stopped. A thread that is executing at
 * that moment, or whose kernel call is completed later (a sleep runs out, a
 * pulse arrives), passes through these states for up to some milliseconds
 * before it shows as stopped. Until then its registers are not final, and
 * the kernel refuses to load new ones.
 */
int thread_in_transit(int state) {
    return state == STATE_RUNNING || state == STATE_READY || state == STATE_WAITPAGE ||
           state == STATE_CREATE || state == STATE_DESTROY || state == STATE_MUON_MUTEX;
}

/*
 * Waits until every thread of a stopped process is at rest: stopped, or
 * blocked in a kernel call. With all_stopped every thread must be stopped,
 * which is what is expected of a process whose threads all spin in user code.
 * Returns how often it had to look again, or -1 if a thread is still moving
 * after two seconds; *last then holds that thread's state.
 */
int settle_stopped(int asfd, int all_stopped, int *last) {
    uint64_t t0 = clock_ns(CLOCK_MONOTONIC);
    for (int looks = 0;; looks++) {
        procfs_status st;
        int moving = 0;
        for (pthread_t tid = 1;; tid = st.tid + 1) {
            memset(&st, 0, sizeof st);
            st.tid = tid;
            if (devctl(asfd, DCMD_PROC_TIDSTATUS, &st, sizeof st, 0) != EOK || st.tid < tid) break;
            if (all_stopped ? st.state != STATE_STOPPED : thread_in_transit((int)st.state)) {
                moving++;
                if (last) *last = (int)st.state;
            }
        }
        if (!moving) return looks;
        if (clock_ns(CLOCK_MONOTONIC) - t0 > 2000000000ull) return -1;
        usleep(500);
    }
}

int page_is_zero(const void *page) {
    const uint64_t *w = page;
    for (unsigned i = 0; i < IMG_PAGE / 8; i++) if (w[i]) return 0;
    return 1;
}

const char *state_name(int state) {
    switch (state) {
    case STATE_DEAD: return "DEAD";
    case STATE_RUNNING: return "RUNNING";
    case STATE_READY: return "READY";
    case STATE_STOPPED: return "STOPPED";
    case STATE_SEND: return "SEND";
    case STATE_RECEIVE: return "RECEIVE";
    case STATE_REPLY: return "REPLY";
    case STATE_WAITPAGE: return "WAITPAGE";
    case STATE_SIGSUSPEND: return "SIGSUSPEND";
    case STATE_SIGWAITINFO: return "SIGWAITINFO";
    case STATE_NANOSLEEP: return "NANOSLEEP";
    case STATE_MUTEX: return "MUTEX";
    case STATE_CONDVAR: return "CONDVAR";
    case STATE_JOIN: return "JOIN";
    case STATE_INTR: return "INTR";
    case STATE_SEM: return "SEM";
    case STATE_WAITCTX: return "WAITCTX";
    case STATE_MQ_SEND: return "MQ_SEND";
    case STATE_MQ_RECEIVE: return "MQ_RECEIVE";
    case STATE_RWLOCK_READ: return "RWLOCK_READ";
    case STATE_RWLOCK_WRITE: return "RWLOCK_WRITE";
    case STATE_BARRIER: return "BARRIER";
    case STATE_PIPE: return "PIPE";
    case STATE_CREATE: return "CREATE";
    case STATE_DESTROY: return "DESTROY";
    case STATE_MUON_MUTEX: return "KERNEL_MUTEX";
    default: { static char b[16]; snprintf(b, sizeof b, "state%d", state); return b; }
    }
}

const char *kercall_name(int nr) {
    switch (nr) {
    case __KER_MSG_SENDV: return "MsgSendv";
    case __KER_MSG_SENDVNC: return "MsgSendvnc";
    case __KER_MSG_RECEIVEV: return "MsgReceivev";
    case __KER_MSG_RECEIVEPULSEV: return "MsgReceivePulsev";
    case __KER_SIGNAL_SUSPEND: return "SignalSuspend";
    case __KER_SIGNAL_WAITINFO: return "SignalWaitinfo";
    case __KER_THREAD_JOIN: return "ThreadJoin";
    case __KER_TIMER_TIMEOUT: return "TimerTimeout";
    case __KER_SYNC_MUTEX_LOCK: return "SyncMutexLock";
    case __KER_SYNC_CONDVAR_WAIT: return "SyncCondvarWait";
    case __KER_SYNC_SEM_WAIT: return "SyncSemWait";
    case __KER_INTERRUPT_WAIT: return "InterruptWait";
    default: { static char b[16]; snprintf(b, sizeof b, "kercall%d", nr); return b; }
    }
}

const char *conn_kind_name(int kind) {
    switch (kind) {
    case CON_SYS: return "system";
    case CON_SELF: return "own channel";
    case CON_PATH: return "reopen";
    case CON_INHERIT: return "inherit";
    default: return "LOST";
    }
}

const char *fmt_size(uint64_t bytes, char *buf, size_t len) {
    if (bytes >= 10ULL * 1024 * 1024) snprintf(buf, len, "%llu MB", (unsigned long long)(bytes >> 20));
    else if (bytes >= 1024 * 1024) snprintf(buf, len, "%.1f MB", bytes / 1048576.0);
    else if (bytes >= 1024) snprintf(buf, len, "%llu KB", (unsigned long long)(bytes >> 10));
    else snprintf(buf, len, "%llu bytes", (unsigned long long)bytes);
    return buf;
}
