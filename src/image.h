/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * image.h: the image of a frozen process.
 *
 * Layout: header, then the thread, region, connection, channel and timer
 * tables, then page records (address + one page of data) ended by a record
 * header with address IMG_END_OF_PAGES, then the seal: a 64-bit checksum
 * (FNV-1a) of every byte before it. Everything is written in host byte
 * order; an image is meant for the same architecture and the same OS build.
 *
 * An image without its seal is incomplete and is refused. "thaw freeze -k"
 * and "-s" write the seal only when the original has been put on hold, so
 * a complete image of that kind is also the statement that the original
 * will not run on by itself.
 */
#ifndef THAW_IMAGE_H
#define THAW_IMAGE_H

#include <stdint.h>
#include <signal.h>
#include <sched.h>
#include <sys/types.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#define IMG_MAGIC         "QNXTHAW"
#define IMG_VERSION       5u
#define IMG_ARCH_X86_64   1u
#define IMG_PAGE          4096u
#define IMG_END_OF_PAGES  (~(uint64_t)0)
#define IMG_PATH_MAX      256
#define IMG_GREG_MAX      512
#define IMG_FPREG_MAX     4096

/* How a memory region comes back */
enum {
    REG_SAVED = 0,      /* private memory: recreated and filled from the page records */
    REG_FILE  = 1,      /* unmodified file contents: mapped from the same file again */
    REG_SKIP  = 2       /* not saved (device memory): absent after the restore */
};
#define REGF_WAS_SHARED  0x1u   /* was a shared writable mapping; comes back as a private copy */

/* How a connection (file descriptor or side-channel connection) comes back */
enum {
    CON_LOST    = 0,    /* cannot be rebuilt: left closed */
    CON_SYS     = 1,    /* the process-manager connection every process has */
    CON_SELF    = 2,    /* connection to one of the process's own channels */
    CON_PATH    = 3,    /* opened again by path; regular files are positioned */
    CON_INHERIT = 4     /* terminal or standard stream: taken from "thaw restore" */
};

struct img_header {
    char     magic[8];
    uint32_t version, arch, page_size, header_size;
    uint32_t sz_thread, sz_region, sz_conn, sz_channel, sz_timer;
    uint32_t nthreads, nregions, nconns, nchannels, ntimers;
    int32_t  pid, ppid;
    uint32_t uid, gid, euid, egid, umask, proc_flags;
    uint64_t sigstub;           /* signal trampoline registered by the process (0: none) */
    uint64_t pls;               /* address of the process local storage */
    sigset_t sig_ignore;        /* signals set to SIG_IGN */
    sigset_t sig_pending;       /* pending at freeze time (not carried over) */
    uint64_t frozen_at_ns;      /* CLOCK_REALTIME when the process was stopped */
    uint64_t stop_ns;           /* how long the capture held the process stopped */
    uint64_t saved_pages;       /* number of page records */
    uint64_t mem_total;         /* bytes of address space described by the region table */
    uint64_t cycles_per_sec;    /* ClockCycles() per second on the machine the process was frozen on */
    uint32_t flags;
    uint32_t cmdline_len;       /* bytes used in cmdline: the arguments, each ended by a 0 byte */
    char     exe[IMG_PATH_MAX];
    char     cmdline[IMG_PATH_MAX];
    char     host[64];
};

struct img_thread {
    int32_t  tid;
    uint8_t  state, policy, priority, real_priority;
    int32_t  syscall;           /* kernel call the thread is blocked in */
    uint32_t timeout;           /* kernel timeout flags (_NTO_TIMEOUT_*) */
    uint32_t tid_flags;
    uint32_t owner;             /* sync-object owner id of this thread */
    uint64_t tp;                /* thread pointer (FS base on x86_64) */
    uint64_t tls;               /* address of struct _thread_local_storage */
    uint64_t stkbase;
    uint32_t stksize;
    int32_t  blk_coid, blk_chid, blk_pid, blk_tid;   /* what it is blocked on */
    uint64_t blk_sync;          /* MUTEX/CONDVAR/SEM: the object */
    sigset_t sig_blocked;
    struct sched_param sched;
    char     name[64];
    uint32_t greg_len, fpreg_len;
    uint8_t  greg[IMG_GREG_MAX];
    uint8_t  fpreg[IMG_FPREG_MAX];
};

struct img_region {
    uint64_t vaddr, size, offset;
    uint32_t flags, prot, kind, rflags;
    uint32_t guard, saved_pages;
    uint64_t checksum;          /* REG_FILE: FNV-1a of the mapped file range */
    char     path[IMG_PATH_MAX];
};

struct img_conn {
    int32_t  coid;
    int32_t  srv_pid, srv_chid, srv_scoid;
    uint32_t coflags;           /* _NTO_COF_* */
    uint32_t kind;
    int32_t  dup_of;            /* coid sharing the same open file, or -1 */
    uint32_t ioflag;            /* open flags as the server sees them */
    uint32_t mode;              /* st_mode */
    uint32_t is_tty;
    uint64_t offset, size;
    char     path[IMG_PATH_MAX];
};

struct img_channel {
    uint32_t chid, flags, type, pulses_queued, sends_queued, reserved;
};

struct img_timer {
    int32_t  id;
    uint32_t flags;             /* _NTO_TI_* */
    int32_t  clockid;
    int32_t  tid;
    uint64_t remaining_ns, interval_ns;
    struct sigevent event;
};

struct img_page {
    uint64_t vaddr;
    uint8_t  data[IMG_PAGE];
};

/* A whole image in memory */
struct image {
    struct img_header   h;
    struct img_thread  *threads;
    struct img_region  *regions;
    struct img_conn    *conns;
    struct img_channel *channels;
    struct img_timer   *timers;
    struct img_page    *pages;      /* only filled by freeze */
    size_t              npages, pages_cap;
    uint64_t            sum;        /* checksum of what has been read of the image so far */
};

#endif
