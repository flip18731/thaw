/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * thaw.h: declarations shared by the source files.
 */
#ifndef THAW_H
#define THAW_H

#include <stddef.h>
#include <stdio.h>
#include <time.h>
#include "image.h"

#define THAW_VERSION "0.1"

/* util.c */
extern int verbose;
void  note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));     /* "thaw: ..." on stderr */
void  detail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* only with -v */
void  warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));     /* "thaw: warning: ..." */
const char *kept_warning(int i);                                            /* the i-th warning so far, or NULL */
void  die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t size);
#define FNV_INIT 0xcbf29ce484222325ULL
uint64_t fnv1a(uint64_t h, const void *data, size_t n);
uint64_t clock_ns(clockid_t id);
int   read_full(int fd, void *buf, size_t n);       /* 0, or -1 (errno 0 means end of file) */
int   write_full(int fd, const void *buf, size_t n);
int   page_is_zero(const void *page);
int   thread_in_transit(int state);
int   settle_stopped(int asfd, int all_stopped, int *last);
const char *state_name(int state);
const char *kercall_name(int nr);
const char *conn_kind_name(int kind);
const char *fmt_size(uint64_t bytes, char *buf, size_t len);

/* image.c */
int   image_write(int fd, const struct image *img, uint64_t *sum);     /* everything but the seal */
int   image_seal(int fd, uint64_t sum);
int   image_read_tables(int fd, struct image *img, char *err, size_t errlen);
int   image_check_rest(int fd, struct image *img, char *err, size_t errlen);
void  image_free(struct image *img);
void  image_print(const struct image *img, FILE *out, int full);

/* freeze.c, restore.c */
int   cmd_freeze(int argc, char **argv);
int   cmd_restore(int argc, char **argv);
int   cmd_resume(int argc, char **argv);
int   end_held_process(pid_t pid, const int *tids, int ntids, int first);
int   cmd_inner(const char *request);
int   cmd_info(int argc, char **argv);

#endif
