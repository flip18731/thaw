# Limits

[README](../README.md) · [how it works](how-it-works.md)

Thaw restores what it can see from outside the process and is explicit about
the rest: `thaw freeze` prints a warning for each thing it cannot carry over,
and `-n` shows the list without saving anything.

- **Signal handlers.** Thaw has found no public way to read another
  process's handler table. Ignored signals and per-thread masks are restored;
  installed handlers revert to the default action (freeze warns). A program
  that waits for signals with `sigwaitinfo()` is unaffected.
- **Events during the freeze.** Signals that are pending and pulses that are
  still queued on a channel when the process is frozen are lost. (A pulse
  that a waiting thread receives during the freeze is kept: that thread is
  then saved as having received it.)
- **Other servers.** Sockets, pipes, and connections to other processes'
  channels are not carried over: descriptors 0-2 are replaced by those of
  `thaw restore`, others are closed in the new process (freeze warns).
  Name-space registrations (`name_attach`, resource managers), shared memory
  with other processes and interrupt handlers are not restored.
- **Files** are reopened by path. A file the process was writing is created
  if the new machine does not have it; any other missing file is an error
  unless `-f` is given. The working directory is the one `thaw restore` runs
  in.
- **Time.** A sleep starts again from the beginning; a timed wait returns
  `ETIMEDOUT` once. On another machine the monotonic clock is that machine's
  time since boot, so it jumps, and an absolute deadline the program computed
  before the move means something else. A process that `freeze -s` left
  suspended is not frozen in time either: its timers keep firing, and what
  they sent arrives when it is let go.
- **Clock rate** (see [how it works](how-it-works.md#clock-rate)). The C library's variables that hold the
  cycle-counter rate are corrected where the library can be located: the
  ones it exports and the ones its code addresses directly. A rate the
  program keeps for itself is left alone. So is a copy that a library
  function has in a register or on a stack at that moment, one that the
  library reaches only through a pointer, and one that is kept in another
  form than the number itself. The clock test program has one such word, on
  the stack of the thread that sleeps; its clocks were right after every
  move, and `thaw restore -v` says how many words it left alone.
  The search for direct references in the library's code looks for the byte
  pattern of such an instruction and is written for x86_64 only.
  A statically linked program, and one that was restored from a
  self-contained image before, are refused on a machine with another rate
  unless `-c` is given. With `-c` words are found by their value: an
  unrelated 8-byte word that holds exactly that number is changed too, and a
  rate that is a power of ten is then left alone outside the library,
  because it could not be told from an ordinary constant (`thaw restore`
  warns in each of these cases).
- **Images are not signed.** The checksum finds a damaged image, not one
  that was altered on purpose.
- **Identity.** The process id changes. `getpid()` returns the new one, but a
  process id the program stored in a variable is stale. Threads that had
  already ended and not been joined lose their exit value; a process whose
  first thread has ended cannot be restored.
- **Same kind of machine.** The image holds raw register state: same
  architecture and the same floating-point state layout are required, and
  libraries not stored in the image must be identical files (checked).
- **Lock owners** are found by pattern (see [how it works](how-it-works.md#lock-owners)). Two adjacent data words
  that happen to look exactly like a locked mutex owned by a thread of the
  old process are rewritten too. A program that keeps a byte-for-byte copy
  of a locked mutex as data gets that copy changed: an outside review built
  such a program, and its copy came out changed from each of three restores.
  `thaw restore -v` reports how many owner words it rewrote.
- **Leftovers.** Each thaw leaves about 16 KB in the process (the restorer's
  first stack and one page of its C library data), which later images carry
  along. Nothing uses them. They hold copies of the clock rate the restorer
  worked with, so in a process that has been thawed before, `thaw restore
  -v` counts some of the words it leaves alone there (one to four in the
  demo).
- **Architecture.** x86_64 only. Everything CPU-specific is in `src/arch.h`
  (about 100 lines): the register layout, the shape of a kernel-call stub,
  the three continuations and the search for a direct reference in a
  library's code.
- Memory is buffered in RAM while a process is frozen, so the tool briefly
  needs about as much memory as the process has private pages.
