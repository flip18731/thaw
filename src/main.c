/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * main.c: the command line.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "thaw.h"

static void usage(FILE *out) {
    fputs("thaw " THAW_VERSION " - freeze a running QNX process into a file and continue it later, or elsewhere\n"
          "\n"
          "  thaw freeze [-akns] [-o FILE] [-v] PID|NAME   save a running process (it keeps running unless -k or -s)\n"
          "  thaw restore [-dfv] [FILE|-]                  continue a saved process in a new process\n"
          "  thaw info [-v] FILE|-                         show what an image holds\n"
          "  thaw resume [-k] PID|NAME                     continue (-k: end) a process that \"freeze -s\" left suspended\n"
          "\n"
          "  move a process to another machine:\n"
          "      thaw freeze -k -o - NAME | ssh other-host thaw restore -\n"
          "\n"
          "Run \"thaw freeze\" or \"thaw restore\" without arguments for their options.\n", out);
}

int main(int argc, char **argv) {
    const char *inner = getenv("THAW_INNER");     /* set by "thaw restore" for the copy of itself it starts */
    if (inner) return cmd_inner(inner);
    if (argc < 2) { usage(stderr); return 2; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "freeze")) return cmd_freeze(argc - 1, argv + 1);
    if (!strcmp(cmd, "restore") || !strcmp(cmd, "thaw")) return cmd_restore(argc - 1, argv + 1);
    if (!strcmp(cmd, "info")) return cmd_info(argc - 1, argv + 1);
    if (!strcmp(cmd, "resume")) return cmd_resume(argc - 1, argv + 1);
    if (!strcmp(cmd, "-h") || !strcmp(cmd, "--help") || !strcmp(cmd, "help")) { usage(stdout); return 0; }
    if (!strcmp(cmd, "-V") || !strcmp(cmd, "--version")) { puts("thaw " THAW_VERSION); return 0; }
    usage(stderr);
    return 2;
}
