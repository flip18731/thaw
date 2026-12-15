# Commands

[README](../README.md) · [moving a process safely](moving-safely.md)

```
thaw freeze [-akns] [-o FILE] [-v] PID|NAME
    -o FILE   write the image to FILE ("-": standard output); default NAME.thaw
    -k        end the original process once the image is written
    -s        leave the original suspended
    -a        self-contained image: also save memory that is mapped from files
    -n        dry run: report what would be saved and what would be lost;
              exit status 0 if nothing would be lost that Thaw can see, 3 if something would
    -v        more detail

thaw restore [-cdfnv] [-p FILE] [FILE|-]
    -d        do not wait for the restored process; the exit status then says how it went:
              0 the process runs, 1 no process was made and nothing is left behind
    -n        check only: build the process here, then remove it before its first
              instruction; exit status 0 it would run here, 1 it would not (and why)
    -f        go on when a file the process had open cannot be opened again
    -p FILE   write the new process id to FILE at the moment the process is let run;
              if FILE cannot be written, the process is not started
    -c        on a machine whose cycle counter runs at another rate: change every word of
              the program that holds the old rate, not only the C library's copies
    -v        more detail

thaw info [-v] FILE|-        describe an image, and check that it is whole
thaw resume [-k] PID|NAME    continue (or with -k: end) a process that freeze -s left suspended
```

Without `-d`, `thaw restore` stays in the foreground as the parent of the
restored process, passes on interrupt and termination signals and exits with
its exit status, so a restored program behaves in a shell like one that was
started there.

An image that arrives on standard input is kept in memory (`/dev/shmem`)
until the process runs; set `TMPDIR` to keep it somewhere else, for instance
when it is larger than the memory to spare. If `/dev/shmem` cannot be
written, `/tmp` and then the current directory are used instead, and those
may be on a disk; `-v` says where the image is kept.

**Privileges.** Freezing and thawing need the rights a debugger needs; the
tests run as root.

**Images are sensitive.** An image is a copy of a process's memory, keys and
passwords included. Treat it like a core dump. And restore only images you
trust: an image becomes a running process with the rights of whoever
restores it, and its checksum guards against damage, not against intent.

## Finding out first

`thaw freeze -n -v PID` is a dry run: it prints everything that would be
saved and everything that would be lost, and writes no image. The process is
held for as long as a real freeze would hold it (some tens to a few hundred
milliseconds in the tests) and then runs on. The report ends with what would
not come through, in one list, and the exit status says whether there is
anything on it: 0 for nothing that Thaw can see, 3 for something. Two
reports from the `dryrun` test, one with a line on the list (exit status 3)
and one without (0):

```
process   /data/thaw/v_full (pid 97861655 on alpha)
...
not carried over
  the process has installed signal handlers; they are not carried over (README: limits)
```

```
process   /data/thaw/v_clock (pid 97804310 on alpha)
...
not carried over
  nothing that thaw can see (README: limits lists what it cannot)
```

Other lines it can hold: connections to other processes' channels, shared
memory that would come back as a private copy, pending signals, timer pulses
that arrived while the process was held. What Thaw cannot see at all is
under [Limits](limits.md).

`thaw restore -n IMAGE` is the same for the other end: it does everything a
restore does, on the machine it runs on, except let the process run. The new
process is built with all its memory, files, channels, timers and threads,
then removed before it executes a single instruction of the program. Exit
status 0 means the image would run there, 1 that it would not, with the
reason: a library or program file that is missing or not the same, a file
that cannot be opened again, a clock rate that cannot be corrected. A file
the process was writing that does not exist there is reported, not created.
