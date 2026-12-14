# Thaw

**Freeze a running QNX process into a file. Thaw it later, or on another machine, and it carries on from the same instruction.**

Thaw is checkpoint/restore for QNX OS 8.0, done entirely from user space.
The program being frozen is not modified, not relinked, not preloaded with
anything and does not have to cooperate: it is an ordinary process with its
threads, stacks, heap, timers, channels and open files, and after the thaw it
is that process again, with a new process id.

```
# machine A                                   # machine B
$ ./tripmeter                                 $ thaw restore tripmeter.thaw
  speed [##########......]  87 km/h             speed [##########......]  87 km/h
  trip time 00:04:12   odometer 5.213 km        trip time 00:04:13   odometer 5.236 km
                                                It has been frozen and thawed 1 time(s).
$ thaw freeze -k tripmeter                      Last: alpha pid 1458231 -> bravo pid 892967
thaw: froze tripmeter (pid 1458231): 3 thread(s) ...
```

Or as one pipeline, with the image never touching a disk:

```
thaw freeze -k -o - tripmeter | ssh bravo thaw restore -
```

Everything Thaw does goes through interfaces QNX documents for debuggers and
system-information tools (`/proc/<pid>/as`, `devctl()`, `ConnectServerInfo()`,
standard I/O messages). There is no kernel module, no patched library and no
change to the system image.

- **QNX version:** QNX OS 8.0 (SDP 8.0), tested on 8.0.0
- **Target:** x86_64, tested on the QNX x86_64 QEMU image with two virtual CPUs
- **Toolchain:** `qcc` from QNX SDP 8.0 (`gcc_ntox86_64`), GNU make
- **Language:** C11, about 2,400 lines, no dependencies beyond the C library

## Contents

- [Quick start](#quick-start)
- [The demo](#the-demo)
- [What is carried over](#what-is-carried-over)
- [How it works](#how-it-works)
- [Commands](#commands)
- [Tests](#tests)
- [Limits](#limits)
- [Layout of the source](#layout-of-the-source)

## Quick start

Build on a host with QNX SDP 8.0 installed:

```sh
source ~/qnx800/qnxsdp-env.sh      # Linux or macOS
# . scripts/env.sh                 # Git Bash on Windows
make                               # -> build/x86_64/thaw, tripmeter, v_*
```

Copy `build/x86_64/thaw` and `build/x86_64/tripmeter` to a QNX 8.0 x86_64
target and, as root:

```sh
./tripmeter &                      # any program will do
./thaw freeze -k tripmeter         # writes tripmeter.thaw and ends the process
./thaw info tripmeter.thaw         # what is in the image
./thaw restore tripmeter.thaw      # the program carries on in this terminal
```

`thaw freeze -n -v PID` is a dry run: it prints everything that would be
saved and everything that would be lost, and changes nothing.

## The demo

`demo/tripmeter.c` is a small instrument-cluster program: a "physics" thread
woken 50 times a second by a timer pulse on its own channel, a logger thread
that appends a line per second to a file, and a main thread that redraws a
text dashboard. It knows nothing about Thaw. The one unusual thing it does is
compare its process id and host name with the values from the previous tick;
when they differ although it never restarted, it says so on screen.

With two targets reachable over ssh, three terminals show a process changing
machines. Two QEMU instances of the QNX image will do; on Windows
`scripts/vm.ps1` starts them without ever changing the image (`snapshot=on`):

```
powershell -ExecutionPolicy Bypass -File scripts\vm.ps1 -Image C:\path\to\qemu-x86_64 -Name A -SshPort 2231
powershell -ExecutionPolicy Bypass -File scripts\vm.ps1 -Image C:\path\to\qemu-x86_64 -Name B -SshPort 2233
```

```sh
scripts/demo.sh setup     # copy the binaries, name the machines alpha and bravo, set both clocks alike
scripts/demo.sh run       # terminal 1: tripmeter on alpha
scripts/demo.sh dock      # terminal 2: bravo waits for a process
scripts/demo.sh move      # terminal 3: freeze on alpha, thaw on bravo (sets both clocks alike first)
scripts/demo.sh move bravo alpha     # and back again
```

The trip time, the odometer and the log sequence number continue where they
were, and the dashboard reports the hop and how long the program was away.
The log file itself stays behind: each machine has the lines written there.

## What is carried over

| State | After the thaw |
|---|---|
| Memory: program data, heap, stacks, anonymous mappings | identical, at the same addresses |
| Program and library text | mapped again from the same files (checked against a checksum taken at freeze time), or stored in the image with `freeze -a` |
| Threads | same thread ids, names, priorities, scheduling policies, signal masks, thread-local data |
| CPU state | all general and floating-point/vector registers of every thread |
| Threads blocked in the kernel | sleep, mutex, condition variable, semaphore, join, message receive, signal wait: each continues correctly (see below) |
| Locks | held mutexes and write locks stay held by the same thread |
| Channels | same channel ids and flags |
| Connections to its own channels | same connection ids |
| Timers | same ids, same event, remaining time and interval |
| Regular files | reopened by path, same descriptor number, flags and file position; descriptors that shared a position still share it |
| Terminal, pipe or socket on descriptors 0-2 | replaced by the streams of `thaw restore` |
| Clocks | the program reads the clocks of the machine it is on now (see "Clock rate" below) |
| Ignored signals, umask, user and group ids | the same |
| Name and arguments | the same in `pidin`, for `slay`, and for the next `thaw freeze NAME` |

A restored process can be frozen again; the tests run chains of ten
generations.

## How it works

### Freezing

1. **Stop.** `thaw freeze` opens `/proc/<pid>/as` for writing, which makes it
   the process's debugger, and issues `DCMD_PROC_STOP`. It then waits until
   every thread has come to rest, that is, shows as stopped or as blocked in
   a kernel call: a thread that was executing at that moment gets there a
   little later, and until then its registers are not final. If Thaw dies,
   the kernel lets the process run again (run-on-last-close).
2. **Pick a good moment.** A thread that is in the middle of a request to a
   file server, or a channel with pulses already queued, would lose something.
   In that case the process is let run for a millisecond and stopped again,
   up to 40 times.
3. **Threads.** For every thread: state, the kernel call it is blocked in,
   general and floating-point registers (`DCMD_PROC_GETGREG/GETFPREG`),
   scheduling parameters, name, signal mask and the address of its
   thread-local block. The state is read before and after the registers and
   must be the same both times, because a stopped process still has kernel
   calls completed for it: a sleep runs out, a pulse or a reply arrives.
4. **Descriptors.** `ConnectServerInfo()` lists the connections. For each one
   Thaw does what `pidin fds` does: it attaches to the same server and sends
   the standard `_IO_DUP` message, which gives it its own descriptor for the
   same open file. Path, open flags, position and type then come from
   ordinary calls. Two descriptors share one open file if moving the
   position of one moves the other.
5. **Channels and timers** come from `DCMD_PROC_CHANNELS` and
   `DCMD_PROC_TIMERS`, including the time left until a timer fires.
6. **Memory.** `/proc/<pid>/pmap` lists the mappings; pages are read through
   the `as` file. All-zero pages are skipped. A read-only mapping of a file
   that still equals the file is stored as path, offset and checksum instead
   of contents, so the image of a small program is around 150 KB.
7. **Check.** When the memory has been read, Thaw looks at every thread once
   more. If one of them finished a kernel call in the meantime, what was
   saved of it no longer fits, and the kernel may have written a result into
   memory that was already read. Thaw then reads the process again; a pass
   also gives up early as soon as it sees this happen. Each thread can do
   this only once, because afterwards it is stopped for good, so this ends
   after at most as many passes as there are threads. A thread that was
   merely asleep is exempt: it is saved as sleeping and starts that sleep
   again either way.
8. **Afterwards** the process runs on (a snapshot), is ended (`-k`), or is
   left suspended (`-s`). Ending it needs care: a process that got one more
   time slice would repeat an action, such as a line in a log file, that the
   restored copy performs too. Thaw puts every thread on hold, detaches,
   sends the kill signal and releases a single thread, which the kernel ends
   before it reaches user code.

### The image

A header, tables of threads, memory regions, connections, channels and
timers, then `{address, 4096 bytes}` records. It is written in one pass and
can be a file or a pipe. `thaw info` prints it in readable form.

### Thawing

QNX has no call to create a thread or map memory in another process, so a
process has to rebuild itself and then be given its old registers from
outside. `thaw restore` therefore plays two parts:

- The **restorer** is a second copy of `thaw`, started through a link that
  carries the program's name and with the program's own arguments. It maps
  the memory at the original addresses, recreates channels, threads,
  descriptors, connections and timers under their old numbers (plugging gaps
  with placeholders that are removed again), points each thread at the
  thread-local data of the thread it stands in for (`_NTO_TCTL_TLS_SET_TP`)
  and parks all of them in a loop that makes no kernel calls. If an address
  the image needs is taken by the restorer's own mappings, it is started
  again with a new address-space layout.
- The **controller**, the original `thaw restore`, then acts as a debugger:
  it stops the restorer, waits until every one of its threads shows as
  stopped, loads every thread's registers, sets priorities,
  unmaps the restorer's own code, heap and parking stacks from the outside
  (`munmap_peer()`), and lets the process run. From that instruction on it
  is the frozen program.

### Threads that were inside a kernel call

A thread blocked in the kernel is reported with its program counter just
behind the `syscall` instruction of a C-library stub and its argument
registers intact. That makes three continuations possible:

| The thread was | It continues by |
|---|---|
| executing program code | simply running on |
| in `nanosleep`, `MsgReceive`, a semaphore or mutex wait, `pthread_join`, `sigwaitinfo` ... | entering the same kernel call again (program counter moved back by the two bytes of `syscall`) |
| waiting on a condition variable | acquiring the mutex and returning: a spurious wake-up, which every correct condition-variable loop handles |
| in a wait with a timeout | returning `ETIMEDOUT` once, because the deadline cannot be carried over |

### Lock owners

A locked mutex stores the id of the owning thread, and that id contains part
of the process id, which changes. While the pages are loaded, the restorer
rewrites these owner words (a lock is recognisable as two words: flags with a
small count, then an owner that was a thread of the old process), the copy
each thread keeps in its thread-local block, and a copy a thread may hold in
a register if it was stopped in the middle of locking or unlocking.

### Clock rate

The C library computes `clock_gettime()` from the CPU's cycle counter and
the number of cycles per second, which it reads from the system page once and
then keeps. That number belongs to the machine: another machine may count at
another rate, and even two identical virtual machines measure it slightly
differently at boot. A program that kept the old number would read clocks
that run fast or slow: before Thaw corrected this, a program moved in our
two-VM test read clocks that were 3 seconds off on a machine that had been
up for a quarter of an hour, and the error grew with the uptime.

The image therefore records the rate of the machine it was made on. If the
new machine's rate differs, the restorer replaces every copy of the old value
in the writable memory of the process while it loads the pages (two copies,
in the programs tested). A copy is recognised by its value alone, an 8-byte
word holding exactly the old rate: the memory map does not say where the
library keeps it, and in a process that has been thawed before all memory is
anonymous anyway.

## Commands

```
thaw freeze [-akns] [-o FILE] [-v] PID|NAME
    -o FILE   write the image to FILE ("-": standard output); default NAME.thaw
    -k        end the original process once the image is written
    -s        leave the original suspended
    -a        self-contained image: also save memory that is mapped from files
    -n        dry run: report what would be saved and what would be lost
    -v        more detail

thaw restore [-dfv] [FILE|-]
    -d        do not wait for the restored process
    -f        go on when a file the process had open cannot be opened again

thaw info [-v] FILE          describe an image
thaw resume [-k] PID|NAME    continue (or with -k: end) a process that freeze -s left suspended
```

Without `-d`, `thaw restore` stays in the foreground as the parent of the
restored process, passes on interrupt and termination signals and exits with
its exit status, so a restored program behaves in a shell like one that was
started there.

**Moving a process safely.** `freeze -k` ends the original as soon as the
image has been written. When the image goes down a pipe, Thaw cannot know
whether it arrived. For a hand-over that cannot lose the process, use `-s`:
the original stays suspended until `thaw resume -k PID` (the copy is running,
drop the original) or `thaw resume PID` (the transfer failed, carry on here).

**Privileges.** Freezing and thawing need the rights a debugger needs; the
tests run as root.

**Images are sensitive.** An image is a copy of a process's memory, keys and
passwords included. Treat it like a core dump.

## Tests

`tests/victims/` holds programs that check their own invariants and print a
status line twice a second. `tests/run.sh` runs on the target: it freezes
each program, ends it, restores it, and expects a new process id, counters
that keep growing, and no failed self-check on any line ever printed.

```sh
scripts/test.sh                 # build, copy to the target, run everything
scripts/test.sh heap chain      # selected tests
scripts/test-migrate.sh         # needs two targets: moves six programs from one to the other
```

The second script sends each program from the first target to the second
through a pipe and applies the same checks there. `v_clock` is also sent
back again, and on both targets the clocks it reads are compared with those
of a program started there.

Between the result lines the target's shell may print `Killed` or
`Terminated`: that is the shell reporting that a test has ended one of its
programs.

| Test | What it proves |
|---|---|
| `full` | timer pulses on an own channel, a thread in `MsgReceive`, a semaphore with timeout, a CPU-bound low-priority thread, thread-local variables, an input file read position, an append-mode log with no line lost or repeated |
| `sync` | producer/consumers on a mutex and condition variables, a read-write lock, thread-specific data, `pthread_join`, and locks of three mutex types plus a write lock that are held, with waiters, at the moment of the freeze |
| `signal` | a thread in `sigwaitinfo`, blocked signals, queued signals with values, an ignored signal that must stay ignored |
| `fpu` | sums kept in SSE, x87 and vector registers inside tight loops |
| `cpp` | C++ exceptions, `std::thread`, `std::mutex`, strings and containers |
| `heap` | 8 MB of checked pattern data, 13 threads asleep 40 frames deep with data on their stacks, gaps in the thread numbers, read-only and inaccessible pages, a private file mapping |
| `stdin` | a thread frozen inside `read()` on a pipe gets the input that arrives at `thaw restore` |
| `chain` | three generations, found by name each time |
| `selfcontained` | `freeze -a`, then restore with the program file gone |
| `keep` | freeze without `-k`: the original runs on untouched |
| `suspend` | `freeze -s` and `thaw resume` |
| `handover` | the hand-over that cannot lose the process: `freeze -s`, restore the copy, then `thaw resume -k` ends the original, with no log line lost or repeated |
| `pipe` | `thaw freeze -k -o - PID \| thaw restore -d -`: the image never touches a disk |
| `badimage` | truncated and junk images are refused and leave nothing behind |
| `stress` | ten generations of two programs in a row, then no leftover processes |

Results are in [TESTING.md](TESTING.md).

## Limits

Thaw restores what it can see from outside the process and is explicit about
the rest: `thaw freeze` prints a warning for each thing it cannot carry over,
and `-n` shows the list without touching the process.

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
  before the move means something else. Copies of the cycle-counter rate are
  found by value (see "Clock rate"): a rate kept in another form, or in a
  register at that moment, is not corrected; an unrelated 8-byte word that
  holds exactly that number would be changed; and a rate that is a power of
  ten is not replaced at all, because it could not be told from an ordinary
  constant (`thaw restore` warns).
- **Identity.** The process id changes. `getpid()` returns the new one, but a
  process id the program stored in a variable is stale. Threads that had
  already ended and not been joined lose their exit value; a process whose
  first thread has ended cannot be restored.
- **Same kind of machine.** The image holds raw register state: same
  architecture and the same floating-point state layout are required, and
  libraries not stored in the image must be identical files (checked).
- **Lock owners** are found by pattern (see above). Two adjacent data words
  that happen to look exactly like a locked mutex owned by a thread of the
  old process would be rewritten.
- **Leftovers.** Each thaw leaves about 16 KB in the process (the restorer's
  first stack and one page of its C library data), which later images carry
  along.
- **Architecture.** x86_64 only. Everything CPU-specific is in `src/arch.h`
  (about 80 lines): the register layout, the shape of a kernel-call stub and
  the three continuations.
- Memory is buffered in RAM while a process is frozen, so the tool briefly
  needs about as much memory as the process has private pages.

## Layout of the source

```
src/main.c       command line
src/freeze.c     capture: stop, threads, descriptors, channels, timers, memory
src/restore.c    the restorer and the controller
src/image.c      image format: write, read, validate, describe
src/image.h      the format itself
src/arch.h       the CPU-specific part
src/util.c       messages and small helpers
demo/            tripmeter, the demo program
tests/victims/   self-checking test programs
tests/run.sh     regression tests, run on the target
scripts/         build environment, QEMU helper, test and demo drivers
```

## Licence

MIT, see [LICENSE](LICENSE). QNX is a trademark of its owner; this is an
independent project and is not affiliated with or endorsed by it.
