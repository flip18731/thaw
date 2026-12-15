/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * image.c: writing, reading and printing images.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/states.h>
#include "thaw.h"
#include "arch.h"

/* ---- writing (buffered, because the destination may be a pipe) ---- */

struct out { int fd; size_t n; int failed; uint64_t sum; char buf[256 * 1024]; };

static void out_flush(struct out *o) {
    if (!o->failed && o->n && write_full(o->fd, o->buf, o->n) == -1) o->failed = errno ? errno : EIO;
    o->n = 0;
}

static void out_put(struct out *o, const void *data, size_t len) {
    const char *p = data;
    o->sum = fnv1a(o->sum, data, len);
    while (len && !o->failed) {
        size_t room = sizeof o->buf - o->n, k = len < room ? len : room;
        memcpy(o->buf + o->n, p, k);
        o->n += k; p += k; len -= k;
        if (o->n == sizeof o->buf) out_flush(o);
    }
}

/* Writes the image up to its last page record; *sum is the checksum that image_seal() has to add. */
int image_write(int fd, const struct image *img, uint64_t *sum) {
    struct out *o = xcalloc(1, sizeof *o);
    uint64_t end = IMG_END_OF_PAGES;
    o->fd = fd;
    o->sum = FNV_INIT;
    out_put(o, &img->h, sizeof img->h);
    out_put(o, img->threads, img->h.nthreads * sizeof *img->threads);
    out_put(o, img->regions, img->h.nregions * sizeof *img->regions);
    out_put(o, img->conns, img->h.nconns * sizeof *img->conns);
    out_put(o, img->channels, img->h.nchannels * sizeof *img->channels);
    out_put(o, img->timers, img->h.ntimers * sizeof *img->timers);
    out_put(o, img->pages, img->npages * sizeof *img->pages);
    out_put(o, &end, sizeof end);
    out_flush(o);
    int err = o->failed;
    *sum = o->sum;
    free(o);
    if (err) { errno = err; return -1; }
    return 0;
}

/* The last eight bytes. Only with them is the image complete; a reader refuses one that lacks them. */
int image_seal(int fd, uint64_t sum) {
    return write_full(fd, &sum, sizeof sum);
}

/* ---- reading ---- */

static void *read_table(int fd, uint32_t count, size_t size, uint64_t *sum, char *err, size_t errlen) {
    void *t = xcalloc(count, size);
    if (count && read_full(fd, t, count * size) == -1) {
        snprintf(err, errlen, "image is cut short");
        free(t);
        return NULL;
    }
    *sum = fnv1a(*sum, t, count * size);
    return t;
}

/* Reads the header and the tables; leaves fd at the first page record. */
int image_read_tables(int fd, struct image *img, char *err, size_t errlen) {
    struct img_header *h = &img->h;
    memset(img, 0, sizeof *img);
    if (read_full(fd, h, sizeof *h) == -1 || memcmp(h->magic, IMG_MAGIC, sizeof IMG_MAGIC) != 0) {
        snprintf(err, errlen, "not a thaw image");
        return -1;
    }
    img->sum = fnv1a(FNV_INIT, h, sizeof *h);
    if (h->version != IMG_VERSION || h->header_size != sizeof *h || h->sz_thread != sizeof *img->threads ||
        h->sz_region != sizeof *img->regions || h->sz_conn != sizeof *img->conns ||
        h->sz_channel != sizeof *img->channels || h->sz_timer != sizeof *img->timers) {
        snprintf(err, errlen, "image format %u does not match this thaw (format %u)", h->version, IMG_VERSION);
        return -1;
    }
    if (h->arch != ARCH_ID || h->page_size != IMG_PAGE) {
        snprintf(err, errlen, "image is for another architecture (this is " ARCH_NAME ")");
        return -1;
    }
    if (h->nthreads == 0 || h->nthreads > 4096 || h->nregions > 65536 || h->nconns > 65536 ||
        h->nchannels > 65536 || h->ntimers > 65536) {
        snprintf(err, errlen, "image header is damaged");
        return -1;
    }
    h->exe[sizeof h->exe - 1] = h->cmdline[sizeof h->cmdline - 1] = h->host[sizeof h->host - 1] = 0;
    if (h->cmdline_len > sizeof h->cmdline) h->cmdline_len = sizeof h->cmdline;
    if (!(img->threads = read_table(fd, h->nthreads, sizeof *img->threads, &img->sum, err, errlen)) ||
        !(img->regions = read_table(fd, h->nregions, sizeof *img->regions, &img->sum, err, errlen)) ||
        !(img->conns = read_table(fd, h->nconns, sizeof *img->conns, &img->sum, err, errlen)) ||
        !(img->channels = read_table(fd, h->nchannels, sizeof *img->channels, &img->sum, err, errlen)) ||
        !(img->timers = read_table(fd, h->ntimers, sizeof *img->timers, &img->sum, err, errlen))) {
        image_free(img);
        return -1;
    }
    for (uint32_t i = 0; i < h->nthreads; i++) {
        struct img_thread *t = &img->threads[i];
        t->name[sizeof t->name - 1] = 0;
        if (t->greg_len > IMG_GREG_MAX || t->fpreg_len > IMG_FPREG_MAX) {
            snprintf(err, errlen, "image header is damaged");
            image_free(img);
            return -1;
        }
    }
    for (uint32_t i = 0; i < h->nregions; i++) img->regions[i].path[IMG_PATH_MAX - 1] = 0;
    for (uint32_t i = 0; i < h->nconns; i++) img->conns[i].path[IMG_PATH_MAX - 1] = 0;
    return 0;
}

/*
 * Reads what follows the tables, without keeping it, and checks the image
 * as a whole: every page record is there, and the seal at the end is the
 * checksum of everything before it. One changed byte anywhere, a missing
 * end, or an image whose original was never put on hold: all refused here,
 * before anything is made of the image. On success img->sum is the seal.
 */
int image_check_rest(int fd, struct image *img, char *err, size_t errlen) {
    enum { BATCH = 32 };
    struct img_page *buf = xcalloc(BATCH, sizeof *buf);
    uint64_t left = img->h.saved_pages, tail[2], sum = img->sum;
    int result = -1;
    while (left) {
        size_t n = left < BATCH ? (size_t)left : BATCH;
        if (read_full(fd, buf, n * sizeof *buf) == -1) { snprintf(err, errlen, "image is cut short"); goto out; }
        for (size_t i = 0; i < n; i++)
            if (buf[i].vaddr == IMG_END_OF_PAGES || (buf[i].vaddr & (IMG_PAGE - 1))) {
                snprintf(err, errlen, "image is damaged (%s)", buf[i].vaddr == IMG_END_OF_PAGES ?
                         "it holds fewer pages than its header says" : "a page record has an impossible address");
                goto out;
            }
        sum = fnv1a(sum, buf, n * sizeof *buf);
        left -= n;
    }
    if (read_full(fd, tail, sizeof tail) == -1) { snprintf(err, errlen, "image is cut short"); goto out; }
    if (tail[0] != IMG_END_OF_PAGES) { snprintf(err, errlen, "image is damaged (it holds more pages than its header says)"); goto out; }
    sum = fnv1a(sum, &tail[0], sizeof tail[0]);
    if (tail[1] != sum) { snprintf(err, errlen, "image is damaged (its checksum does not match its contents)"); goto out; }
    img->sum = sum;
    result = 0;
out:
    free(buf);
    return result;
}

void image_free(struct image *img) {
    free(img->threads); free(img->regions); free(img->conns);
    free(img->channels); free(img->timers); free(img->pages);
    memset(img, 0, sizeof *img);
}

/* ---- printing ---- */

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void print_blocked(const struct image *img, const struct img_thread *t, char *buf, size_t len) {
    buf[0] = 0;
    switch (t->state) {
    case STATE_SEND: case STATE_REPLY: {
        const char *what = "";
        for (uint32_t i = 0; i < img->h.nconns; i++)
            if (img->conns[i].coid == t->blk_coid) what = img->conns[i].path[0] ? img->conns[i].path : conn_kind_name(img->conns[i].kind);
        if (t->blk_coid & _NTO_SIDE_CHANNEL) snprintf(buf, len, "on connection %ds (pid %d) %s", t->blk_coid & ~_NTO_SIDE_CHANNEL, t->blk_pid, what);
        else snprintf(buf, len, "on fd %d %s", t->blk_coid, what);
        break; }
    case STATE_RECEIVE: snprintf(buf, len, "on channel %d", t->blk_chid); break;
    case STATE_MUTEX: case STATE_CONDVAR: case STATE_SEM:
        snprintf(buf, len, "on %#llx", (unsigned long long)t->blk_sync); break;
    case STATE_JOIN: snprintf(buf, len, "on thread %d", t->blk_tid); break;
    default: break;
    }
}

void image_print(const struct image *img, FILE *out, int full) {
    const struct img_header *h = &img->h;
    char b1[32], b2[32], when[40] = "";
    time_t secs = (time_t)(h->frozen_at_ns / 1000000000ULL);
    struct tm tm;
    uint64_t file_bytes = 0, saved_regions = 0;
    if (gmtime_r(&secs, &tm)) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S UTC", &tm);
    for (uint32_t i = 0; i < h->nregions; i++) {
        if (img->regions[i].kind == REG_FILE) file_bytes += img->regions[i].size;
        if (img->regions[i].kind == REG_SAVED) saved_regions += img->regions[i].size;
    }

    fprintf(out, "process   %s (pid %d on %s)\n", h->exe[0] ? h->exe : "?", h->pid, h->host);
    if (h->cmdline_len) {
        fprintf(out, "command  ");
        for (uint32_t i = 0; i < h->cmdline_len && i < sizeof h->cmdline; i += strlen(h->cmdline + i) + 1)
            fprintf(out, " %s", h->cmdline + i);
        fprintf(out, "\n");
    }
    fprintf(out, "frozen    %s, held stopped for %.1f ms\n", when, h->stop_ns / 1e6);
    fprintf(out, "memory    %s saved in %llu pages (%s private address space; %s mapped from files again)\n",
            fmt_size(h->saved_pages * (uint64_t)IMG_PAGE, b1, sizeof b1), (unsigned long long)h->saved_pages,
            fmt_size(saved_regions, b2, sizeof b2), fmt_size(file_bytes, when, sizeof when));
    fprintf(out, "contents  %u thread(s), %u region(s), %u connection(s), %u channel(s), %u timer(s)\n",
            h->nthreads, h->nregions, h->nconns, h->nchannels, h->ntimers);

    fprintf(out, "\nthreads\n  %3s  %-16s %4s  %-11s %s\n", "tid", "name", "prio", "state", "continues by");
    for (uint32_t i = 0; i < h->nthreads; i++) {
        const struct img_thread *t = &img->threads[i];
        char blk[IMG_PATH_MAX + 64], how[64];
        print_blocked(img, t, blk, sizeof blk);
        if (t->state == STATE_RUNNING || t->state == STATE_READY || t->state == STATE_STOPPED)
            snprintf(how, sizeof how, "running on");
        else if (t->state == STATE_CONDVAR) snprintf(how, sizeof how, "waking up (spurious wake-up)");
        else if (t->state == STATE_NANOSLEEP) snprintf(how, sizeof how, "starting its sleep again");
        else if (t->state < 24 && (t->timeout & (1u << t->state))) snprintf(how, sizeof how, "timing out of %s", kercall_name(t->syscall));
        else snprintf(how, sizeof how, "entering %s again", kercall_name(t->syscall));
        fprintf(out, "  %3d  %-16s %3d%c  %-11s %s%s%s\n", t->tid, t->name[0] ? t->name : "-", t->priority,
                t->policy == SCHED_FIFO ? 'f' : t->policy == SCHED_RR ? 'r' : t->policy == SCHED_SPORADIC ? 's' : 'o',
                state_name(t->state), how, blk[0] ? "; was blocked " : "", blk);
        if (full) {
            const arch_regs *r = (const arch_regs *)t->greg;
            fprintf(out, "       pc %#llx sp %#llx tls %#llx stack %#llx+%#x timeout %#x\n", (unsigned long long)arch_pc(t->greg),
                    (unsigned long long)arch_sp(t->greg), (unsigned long long)t->tls,
                    (unsigned long long)t->stkbase, t->stksize, t->timeout);
            fprintf(out, "       kernel call %d, flags %#llx cs %#llx ss %#llx, %u+%u bytes of registers\n", t->syscall,
                    (unsigned long long)r->rflags, (unsigned long long)r->cs, (unsigned long long)r->ss, t->greg_len, t->fpreg_len);
        }
    }

    fprintf(out, "\nconnections\n");
    for (uint32_t i = 0; i < h->nconns; i++) {
        const struct img_conn *c = &img->conns[i];
        char id[24], what[IMG_PATH_MAX + 96];
        if (c->coid & _NTO_SIDE_CHANNEL) snprintf(id, sizeof id, "%ds", c->coid & ~_NTO_SIDE_CHANNEL);
        else snprintf(id, sizeof id, "fd %d", c->coid);
        switch (c->kind) {
        case CON_SYS: snprintf(what, sizeof what, "process manager"); break;
        case CON_SELF: snprintf(what, sizeof what, "own channel %d", c->srv_chid); break;
        case CON_PATH:
            if (c->dup_of >= 0) snprintf(what, sizeof what, "%s (shares fd %d)", c->path, c->dup_of);
            else if (S_ISREG(c->mode)) snprintf(what, sizeof what, "%s at offset %llu of %llu%s", c->path,
                     (unsigned long long)c->offset, (unsigned long long)c->size, (c->ioflag & O_APPEND) ? ", append" : "");
            else snprintf(what, sizeof what, "%s", c->path);
            break;
        case CON_INHERIT: snprintf(what, sizeof what, "%s -> the stream \"thaw restore\" has", c->path[0] ? c->path : "stream"); break;
        default: snprintf(what, sizeof what, "%s%sserver pid %d channel %d: not carried over", c->path, c->path[0] ? ", " : "",
                          c->srv_pid, c->srv_chid); break;
        }
        fprintf(out, "  %-6s %-11s %s\n", id, conn_kind_name(c->kind), what);
    }

    if (h->nchannels) fprintf(out, "\nchannels\n");
    for (uint32_t i = 0; i < h->nchannels; i++)
        fprintf(out, "  %u  flags %#x%s\n", img->channels[i].chid, img->channels[i].flags,
                img->channels[i].pulses_queued ? "  (queued pulses were dropped)" : "");

    if (h->ntimers) fprintf(out, "\ntimers\n");
    for (uint32_t i = 0; i < h->ntimers; i++) {
        const struct img_timer *t = &img->timers[i];
        char ev[80];
        int n = SIGEV_GET_TYPE(&t->event);
        if (n == SIGEV_PULSE) snprintf(ev, sizeof ev, "pulse code %d on connection %ds", t->event.sigev_code,
                                       t->event.sigev_coid & ~_NTO_SIDE_CHANNEL);
        else if (n == SIGEV_SIGNAL || n == SIGEV_SIGNAL_CODE || n == SIGEV_SIGNAL_THREAD)
            snprintf(ev, sizeof ev, "signal %d", t->event.sigev_signo);
        else if (n == SIGEV_UNBLOCK) snprintf(ev, sizeof ev, "unblock");
        else if (n == SIGEV_THREAD) snprintf(ev, sizeof ev, "new thread");
        else snprintf(ev, sizeof ev, "event type %d", n);
        if (t->flags & _NTO_TI_ACTIVE)
            fprintf(out, "  %d  %s, fires in %.3f ms, then every %.3f ms\n", t->id, ev, t->remaining_ns / 1e6, t->interval_ns / 1e6);
        else fprintf(out, "  %d  %s, not armed\n", t->id, ev);
    }

    if (full) {
        fprintf(out, "\nprocess local storage %#llx, signal trampoline %#llx\n", (unsigned long long)h->pls, (unsigned long long)h->sigstub);
        fprintf(out, "\nregions\n");
        for (uint32_t i = 0; i < h->nregions; i++) {
            const struct img_region *r = &img->regions[i];
            fprintf(out, "  %#14llx %8s %c%c%c %-6s %5u pages  %s%s\n", (unsigned long long)r->vaddr,
                    fmt_size(r->size, b1, sizeof b1), (r->prot & PROT_READ) ? 'r' : '-', (r->prot & PROT_WRITE) ? 'w' : '-',
                    (r->prot & PROT_EXEC) ? 'x' : '-', r->kind == REG_FILE ? "file" : r->kind == REG_SKIP ? "SKIP" : "saved",
                    r->saved_pages, r->path, (r->rflags & REGF_WAS_SHARED) ? "  (was shared)" : "");
        }
    } else {
        fprintf(out, "\nfiles the process needs at the same paths on the target\n");
        for (uint32_t i = 0; i < h->nregions; i++) {
            const struct img_region *r = &img->regions[i];
            int seen = 0;
            if (r->kind != REG_FILE) continue;
            for (uint32_t j = 0; j < i; j++) if (img->regions[j].kind == REG_FILE && !strcmp(img->regions[j].path, r->path)) seen = 1;
            if (!seen) fprintf(out, "  %s\n", r->path);
        }
        for (uint32_t i = 0; i < h->nconns; i++)
            if (img->conns[i].kind == CON_PATH && img->conns[i].dup_of < 0) fprintf(out, "  %s\n", img->conns[i].path);
    }
    (void)base_name;
}

int cmd_info(int argc, char **argv) {
    int full = 0, opt;
    struct image img;
    char err[128];
    optind = 1;
    while ((opt = getopt(argc, argv, "v")) != -1) {
        if (opt == 'v') full = 1;
        else return 2;
    }
    if (optind + 1 != argc) { note("usage: thaw info [-v] FILE|-"); return 2; }
    int fd = strcmp(argv[optind], "-") ? open(argv[optind], O_RDONLY) : STDIN_FILENO;
    if (fd == -1) die("%s: %s", argv[optind], strerror(errno));
    if (image_read_tables(fd, &img, err, sizeof err) == -1 || image_check_rest(fd, &img, err, sizeof err) == -1)
        die("%s: %s", argv[optind], err);
    image_print(&img, stdout, full);
    printf("\nchecksum  %016llx, and it matches: the image is whole\n", (unsigned long long)img.sum);
    image_free(&img);
    return 0;
}
