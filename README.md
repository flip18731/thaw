# Thaw

**Freeze a running QNX process into a file. Thaw it later, or on another machine, and it carries on where it left off.**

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

Or as one pipeline from machine to machine. On the receiving side the image
is kept in memory (`/dev/shmem`) until the process runs:

```
thaw freeze -k -o - tripmeter | ssh bravo thaw restore -
```

With one more step the original is given up only once the copy runs: it
stays suspended until then, and carries on itself if no copy could be made.
Before anything moves, `thaw restore -n` on the other machine says whether
the image would run there: it builds the process completely, then removes
it before its first instruction. See
[Moving a process safely](#moving-a-process-safely).

An image can also be continued more than once. `examples/whatif.sh` freezes
the `awk` that is on the target, a program nobody wrote for this, at the
moment it waits for its 101st input line, and continues that one moment three
times: with one next line, with another, and with the first one again. See
[One moment, three futures](#one-moment-three-futures), which also measures,
with a program of ours, when that is quicker than starting over.

Everything Thaw does goes through interfaces QNX documents for debuggers and
system-information tools (`/proc/<pid>/as`, `devctl()`, `ConnectServerInfo()`,
standard I/O messages). There is no kernel module, no patched library and no
change to the system image.

- **QNX version:** QNX OS 8.0 (SDP 8.0), tested on 8.0.0
- **Target:** x86_64, tested on the QNX x86_64 QEMU image with two virtual CPUs
- **Toolchain:** `qcc` from QNX SDP 8.0 (`gcc_ntox86_64`), GNU make
- **Language:** C11, about 2,900 lines, no dependencies beyond the C library

## Contents

- [What it is for](#what-it-is-for)
- [Quick start](#quick-start)
- [The demo](#the-demo)
- [One moment, three futures](#one-moment-three-futures)
- [What is carried over](#what-is-carried-over)
- [How it works](#how-it-works)
- [Commands](#commands)
- [Moving a process safely](#moving-a-process-safely)
- [Tests](#tests)
- [Limits](#limits)
- [Layout of the source](#layout-of-the-source)

## What it is for

- **Move a running program to another machine** without restarting it: for
  maintenance of the machine it is on, or to continue a long computation or a
  test run elsewhere. The program keeps its state: counters, buffers, open
  log files, timers.
- **Keep a snapshot and go back to it.** Without `-k` the original runs on
  and the image is a point to return to: a long-running process just before a
  risky step, or a target that takes minutes to get into the state under
  test.
- **Continue one saved state more than once.** An image can be restored any
  number of times, and each copy starts from the same instant. Freeze a
  program shortly before the thing you want to study and replay what follows
  as often as needed, with different input each time (the `branch` test does
  this with two copies and two inputs; `examples/whatif.sh` with the target's
  own `awk`, three copies and two inputs, one of them given twice). It saves
  time where the moment takes long to reach: `examples/bench.sh` measures
  where that begins (see [Does it pay?](#does-it-pay)).
- **Find out first.** `thaw freeze -n` lists what of a process would not
  come through, and says so in its exit status; `thaw restore -n` says
  whether an image would run on a given machine, without running anything.

Restoring does not rewind anything outside the process: a file it had
written keeps its newer contents, and two copies of one image write to the
same files. What Thaw carries over, and what it does not, is listed under
[What is carried over](#what-is-carried-over) and [Limits](#limits).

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
./tripmeter &                      # or a program of yours (see "Limits")
./thaw freeze -k tripmeter         # writes tripmeter.thaw and ends the process
./thaw info tripmeter.thaw         # what is in the image
./thaw restore tripmeter.thaw      # the program carries on in this terminal
```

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
under [Limits](#limits).

`thaw restore -n IMAGE` is the same for the other end: it does everything a
restore does, on the machine it runs on, except let the process run. The new
process is built with all its memory, files, channels, timers and threads,
then removed before it executes a single instruction of the program. Exit
status 0 means the image would run there, 1 that it would not, with the
reason: a library or program file that is missing or not the same, a file
that cannot be opened again, a clock rate that cannot be corrected. A file
the process was writing that does not exist there is reported, not created.

## The demo

`demo/tripmeter.c` is a small instrument-cluster program: a "physics" thread
woken 50 times a second by a timer pulse on its own channel, a logger thread
that appends a line per second to a file, and a main thread that redraws a
text dashboard. It knows nothing about Thaw. The one unusual thing it does is
compare its process id and host name with the values from the previous tick;
when they differ although it never restarted, it says so on screen. It also
says so when it got no tick for a second or more and is still the same
process.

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
scripts/demo.sh move      # terminal 3: freeze it on the machine it is on, thaw it on the other one
scripts/demo.sh move      # and back again
scripts/demo.sh move --cut           # a move that fails: the image is cut off on the way, on purpose
scripts/demo.sh move --lost          # a move whose answer gets lost, on purpose: nothing is decided by guessing
scripts/demo.sh look                 # what pidin lists for tripmeter on the machine it is on
```

The trip time, the odometer and the log sequence number continue where they
were, and the dashboard reports the hop and how long the program was away.
The log file itself stays behind: each machine has the lines written there.

`move` sets both clocks alike and then does the hand-over described under
[Moving a process safely](#moving-a-process-safely): the original is left
suspended, its image goes through one pipeline into the memory of the other
machine, and the original is ended only when the other side reports the
process id of a running copy and that copy has written its next line to the
trip log. It refuses to start when the other machine already has a
tripmeter. With `--cut` only the first 48 KB of the image are let through.
The other machine then refuses it, the original is told to carry on, and its
dashboard says that it was held still for a moment and is the same process
as before. (Its trip time has gone on meanwhile: a suspended process is not
frozen in time, its timer keeps firing, and the ticks that queued up arrive
when it is let go.)

With `--lost` the image arrives whole, but the other machine's answer to the
transfer is thrown away, as if the connection had failed at that moment. The
copy starts on the other machine, and `move` cannot know that. It says so,
decides nothing and leaves the original suspended: nothing runs twice. What
happens next is for a person to decide who has looked at both machines
(`demo.sh look`): here, to end the original with `thaw resume -k tripmeter`
on the machine it is on (`demo.sh shell alpha` gives a shell there).

`look` asks a witness that knows nothing of Thaw. It prints what `pidin`
lists for the process: its three threads, the channel and the 20 ms timer.
Run it before and after a move, and the same threads, the same channel
number and the same timer are there, in another process on another machine.

## One moment, three futures

```sh
scripts/demo.sh whatif          # copies examples/whatif.sh to alpha and runs it there
```

The program here is not one of ours. It is the `awk` on the target, started
with an ordinary rule: read one sensor value per line, count how many in a
row were over 80, and report an alarm at the end if the last three were.
After 100 values, the last two of them over 80, it sits in `read()` and
waits for the next one. Its state is in its own variables and buffers; awk
has no notion of saving it.

The script freezes that moment once and then continues the image three
times: with 79 as the next value, with 81, and with 79 once more. The repeat
is there to show that a continuation leaves the image as it was:

```
awk (process 51589146) has read 100 values, the last two over 80, and waits for the next one.
thaw: warning: the process has installed signal handlers; they are not carried over (README: limits)
thaw: froze awk (pid 51589146): 1 thread(s), 164 KB of memory in 41 pages, held for 100.9 ms; image /tmp/thaw-whatif.51568661/moment.thaw (178 KB); original ended

The same moment, continued three times (values read, high ones in a row, verdict):
  next value 79  ->  101 0 OK      the same as a complete run from the first value
  next value 81  ->  101 3 ALARM   the same as a complete run from the first value
  next value 79  ->  101 0 OK      the same as a complete run from the first value
  started fresh on 81 alone, awk says:  1 1 OK
```

Each copy answers as an awk does that has read all 101 lines, although it
only read one. The last line is the control: without the saved state, the
same input gives another answer. (The warning is one of Thaw's limits at
work: the process has a signal handler installed, and Thaw cannot carry
handlers over; see [Limits](#limits). Nothing in this run depends on it.)
The `whatif` test does the same and compares all four results.

### Does it pay?

```sh
scripts/demo.sh bench           # copies thaw, demo/replay and examples/bench.sh to alpha, runs it there
```

Continuing a saved moment is quicker than computing it again only where the
moment takes longer to reach than a freeze and a restore take. Where that
begins depends on the program and the machine, so `examples/bench.sh`
measures it, with a program of ours rather than the system's `awk`:
`demo/replay.c` works through a recorded log of sensor values and keeps the
same verdict as the awk rule above, plus a digest of every value it read.
The moment is the end of the log; the next values are 79, 81 and 79 again.
Without Thaw each of the three works through the whole log; with Thaw the
log is worked through once, frozen, and restored three times. Both ways are
timed from start to finish, and every continuation's result must equal,
digest included, that of the complete run with the same next value.

The first of three runs in the final test round, on the second of the two
emulated test machines:

```
    values  three complete runs   once, frozen, continued three times                         results
      1000  0.16 s                0.87 s (log 0.24, freeze 0.15, restores 0.16 0.15 0.14)     all three the same as the complete runs
    100000  0.94 s                1.37 s (log 0.50, freeze 0.23, restores 0.23 0.19 0.21)     all three the same as the complete runs
   1000000  5.34 s                3.29 s (log 2.56, freeze 0.16, restores 0.19 0.18 0.17)     all three the same as the complete runs
```

Over the three runs, with a million values: 5.3 to 7.5 s for three complete
runs, 2.8 to 3.8 s for one run, a freeze and three restores. With 100,000
values starting over was still the quicker way (0.85 to 1.13 s against 1.37
to 1.41 s), with 1,000 by far. A freeze or a restore of this small program
took 0.1 to 0.3 s here, so continuing pays once the moment takes clearly
longer than that to reach, and the more often it is continued, the more.
These are figures for this program on these emulated machines, one run
each; they say where the line lies there, not where it lies for every
program. ([TESTING.md](TESTING.md) has all three runs.)

## What is carried over

| State | After the thaw |
|---|---|
| Memory: program data, heap, stacks, anonymous mappings | at the same addresses with the same contents, except for the words Thaw corrects on purpose: lock owners, which contain the process id (see "Lock owners"), and on another machine the C library's clock rate (see "Clock rate") |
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
   little later, and until then its registers are not final. A thread that
   has not got there after two seconds ends the freeze: nothing is written
   and the process runs on. If Thaw dies, the kernel lets the process run
   again (run-on-last-close).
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
   after at most as many passes as there are threads. Should it not, Thaw
   gives up and writes nothing: only a pass in which no thread moved makes
   an image. A thread that was merely asleep is exempt: it is saved as
   sleeping and starts that sleep again either way.
8. **Afterwards** the process runs on (a snapshot), is ended (`-k`), or is
   left suspended (`-s`). For the last two the order matters. A process that
   got one more time slice would repeat an action, such as a line in a log
   file, that the restored copy performs too; and an image must not be
   usable while its original can still run. So Thaw first puts every thread
   on hold, and only then writes the last eight bytes of the image, without
   which no restore accepts it (see below). If a thread cannot be held, or
   Thaw is interrupted before that point, the image stays incomplete and the
   process is let go. To end the process, Thaw then detaches, sends the kill
   signal and releases a single thread, which the kernel ends before it
   reaches user code.

### The image

A header, tables of threads, memory regions, connections, channels and
timers, then `{address, 4096 bytes}` records, an end mark and, as the last
eight bytes, a checksum (64-bit FNV-1a) of everything before it. It is
written in one pass and can be a file or a pipe. `thaw info` prints it in
readable form.

Nothing is made of an image that is not whole. `thaw restore` reads all of
it and compares the checksum before it starts anything; the restorer
compares it once more for what it has in fact loaded; `thaw info` checks it
too. A transfer that was cut off, a changed byte anywhere, a file that was
overwritten in part: each is refused with its reason, and no process comes
of it. For an image made with `-k` or `-s` the checksum says one thing more:
it is written only after the original has been put on hold, so whoever holds
a complete image of that kind knows that the original is not running.

The checksum finds damage. It is not a signature: it does not stop someone
who alters an image on purpose and writes a new checksum behind it. What
follows the checksum in a file is not part of the image and is ignored.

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
new machine's rate differs, the restorer gives the library's own copies the
new rate. Which words those are is not guessed, neither from their value
nor from where they lie:

- **The value is not enough.** A program may keep the same number for
  purposes of its own. The first version looked for the number anywhere in
  writable memory, and changed such a variable in a reviewer's test program.
- **The place is not enough either.** The second version changed every such
  word in the writable data of the C library. But that memory also holds the
  pool from which the first small `malloc()` blocks are served, so part of
  it is the program's data. Our own two-machine test caught that version
  changing a number its test program had put on the heap.

A word is the library's variable if the library says so itself: its table
of exported symbols lists an 8-byte data object at exactly that address, or
its own code addresses that word directly. The C library exports the
variable. The runtime linker carries a private copy of parts of the C
library, this variable included, and exports nothing of it; there the
reference in its code is the evidence. The image names the file every
mapping came from, and each file's own header, mapped at the start of the
object, leads to its code, its data and its symbol table. In the programs
tested that makes two words, one in each of the two, and `thaw restore -v`
reports the number. This also works for a process that has been thawed
before: its program text is mapped from the same files again and is still
labelled with them, wherever its data has gone.

Whatever else holds the same number stays as it is: it is the program's own
data, or a value that some function had on its stack at that moment.
`thaw restore -v` says how many such words there are. For a program that is
known to compute time from its own copy, `thaw restore -c` changes those
words as well.

When the library cannot be located, the restore is refused and the process
stays where it is. That is the case for a statically linked program, and
for one that was restored from a self-contained image (`freeze -a`) before:
its text was loaded from the image then, and its memory no longer says which
file it came from. The same goes for a library that holds the old rate only
in words it neither declares nor addresses. `thaw restore -c` is the way to
send such a program all the same; every word that holds the old rate is
then changed, wherever it is.

## Commands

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

## Moving a process safely

Whether an image would run on the other machine can be found out first,
while the original runs on and nothing of the copy runs:

```sh
ssh alpha thaw freeze -o - NAME | ssh bravo thaw restore -n -
```

That answers for the moment of the check; the move itself still has to be
safe on its own. `freeze -k` ends the original as soon as the image has been
written. When the image goes down a pipe, that is too early: Thaw cannot
know whether it arrived, or whether the other machine could make a process
from it. With
`-s` the original is left suspended instead, and what happens to it depends
on the answer of the restore:

```sh
ssh alpha thaw freeze -s -o - NAME | ssh bravo thaw restore -d -
case $? in
0) ssh alpha thaw resume -k NAME ;;     # the copy runs: end the original
1) ssh alpha thaw resume NAME ;;        # no copy was made: the original carries on
*) echo "no answer from bravo: look there before NAME is resumed or ended" ;;
esac
```

There are three answers, not two, and that matters:

- **0: the copy runs.** `thaw restore -d` exits with 0 only when the new
  process has been let run.
- **1: no process was made**, and none is left behind on the receiving
  machine. An image that is damaged or incomplete, a missing library, a file
  that cannot be reopened, a clock rate that cannot be corrected: all of
  these are found before the new process executes a single instruction of
  the program, and what had been built of it by then is removed.
- **Anything else is not an answer.** `ssh` exits with 255 when the
  connection fails, and it may fail after the image has arrived and the copy
  has started. A script that took every failure for "no copy" would then
  wake the original next to its copy. So the original stays suspended until
  someone has looked at the other machine. It does not start running by
  itself.

Two things keep the first two answers honest. The suspended original does
not execute anything, so nothing is done twice; told to carry on, it is the
same process as before, with the same process id, and has only lost some
time. And an image made with `-s` is complete only once the original is on
hold (see [The image](#the-image)): a freeze that breaks off earlier lets
the original run on and leaves an image that no restore accepts.

When the restore runs somewhere else than the script that decides (as in the
demo, where it runs in the terminal that shows the program), `thaw restore
-p FILE` writes the new process id to FILE at the moment the process is let
run. A reader that waits for FILE to have content never sees half a number,
and if FILE cannot be written the process is not started at all, so there is
never a running copy that nobody was told about.

What this cannot rule out is a copy that starts and then fails for reasons
of its own, for instance because the other machine lacks something the
program needs later. A script that wants more than "the process runs" can
wait for a sign of life of the program's own before the last step. The demo
does: it ends the original only when the copy has written its next log line.

## Tests

`tests/victims/` holds programs that check their own invariants and print a
status line twice a second. `tests/run.sh` runs on the target: it freezes
each program, ends it, restores it, and expects a new process id, counters
that keep growing, and no failed self-check on any line ever printed.

```sh
scripts/test.sh                 # build, copy to the target, run everything (23 tests)
scripts/test.sh heap chain      # selected tests
scripts/test-migrate.sh         # needs two targets: moves seven programs from one to the other, and more
```

The second script sends each program from the first target to the second
through a pipe and applies the same checks there, and it reports for each
move how long the process was stopped to be read and how long the whole
move took. `v_clock` is also sent back again, and on both targets both
clocks it reads are compared with those of a program started there; the
numbers it keeps of the clock rate for itself, one of them on the heap, must
come through unchanged, and each restore must report that it updated the
library's two variables and no more. `v_heap` has to check its 533 stack
frames on the other machine. Two more entries
follow. `handover` tries the safe hand-over three times: with the image cut
off on the way, where the original has to carry on; whole; and whole but
with the answer lost on the way back, where nothing may be decided by
guessing. `clockrate` covers what the two machines' different cycle-counter
rates mean for a number in the program's own memory, with and without
`restore -c`, and for a program whose C library cannot be located. `check`
runs `restore -n` on the second machine with images taken on the first: one
of a program started from a file that only the first machine has, which must
be refused for that file, and one that must be found restorable there, clock
correction included; no trial copy may run or be left behind.

The scripts are written so that a check which finds nothing to look at
fails instead of passing: an empty log, a status line without the number
that is asked for, a damaged copy of an image that was not made, a machine
that could not be asked.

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
| `heap` | 8 MB of pattern data of which every word is checked; 13 threads asleep 41 frames deep, which after the restore all climb out of that recursion while every frame checks the 64 words it holds (533 frames, 34,112 words); each thread holds a mutex that it must still own afterwards; words that nearly look like a held lock and must not be changed; gaps in the thread numbers, read-only and inaccessible pages, a private file mapping. Then the control: the same again with one word of one frame changed on purpose after the restore, which must show as exactly one failure |
| `clock` | a restored process and a freshly started one read the same monotonic and wall clock, and what the program keeps of the clock rate for itself is untouched |
| `stdin` | a thread frozen inside `read()` on a pipe gets the input that arrives at `thaw restore` |
| `branch` | one image, two continuations: restored twice, each copy starts from the saved state and gets only its own input |
| `whatif` | the target's own `awk`, frozen once while it waits for its 101st line and continued three times, with two different next lines and the first of them once more: each result equals a complete run from the first line, and a fresh start on the last line alone gives another one |
| `chain` | three generations, found by name each time |
| `selfcontained` | `freeze -a`, then restore with the program file gone |
| `keep` | freeze without `-k`: the original runs on, same process id, counters growing, self-checks passing |
| `suspend` | `freeze -s` and `thaw resume` |
| `takeback` | a hand-over that fails, twice over: the image is cut off (refused with exit status 1 and its reason), and a whole image whose copy has nowhere to write its process id (not started, nothing left behind); then `thaw resume` lets the original carry on as the same process, with no log line lost or repeated |
| `handover` | the hand-over that gives up the original only when its copy runs: `freeze -s`, restore the copy (`restore -p` reports its process id), then `thaw resume -k` ends the original, with no log line lost or repeated |
| `pipe` | `thaw freeze -k -o - PID \| thaw restore -d -`: the image goes through a pipe and is kept in memory (`/dev/shmem`) until the process runs |
| `objects` | the witness is `pidin`, which knows nothing of Thaw: before and after, it lists the same threads under the same numbers and names, the same channel and the same timer |
| `badimage` | seven damaged images, each refused by `restore` (exit status 1, naming its real fault) and by `info`, with nothing left behind: cut off, not an image, the last eight bytes missing, and four of the full length with four bytes changed in the header, in the tables, in the saved memory and in the checksum itself |
| `dryrun` | `freeze -n` ends with what would not come through: nothing for `v_clock` (exit status 0), the signal handlers for `v_full` (exit status 3); both run on as the same processes |
| `check` | `restore -n` for a program started from a file of its own: restorable while the file is there; refused, naming the reason, when the file is gone and when another file is in its place; restorable again with the same file back. The trial copies never run: the output file they would have reopened gets lines from the original alone, and nothing is left |
| `bench` | `examples/bench.sh` with a log of 20,000 values: one moment of `demo/replay`, continued three times, each result equal, digest included, to a complete run with the same next value |
| `stress` | ten generations of two programs in a row, then no leftover processes |

Results are in [TESTING.md](TESTING.md).

## Limits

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
- **Clock rate** (see above). The C library's variables that hold the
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
- **Lock owners** are found by pattern (see above). Two adjacent data words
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

## Layout of the source

```
src/main.c       command line
src/freeze.c     capture: stop, threads, descriptors, channels, timers, memory
src/restore.c    the restorer and the controller
src/image.c      image format: write, read, validate, describe
src/image.h      the format itself
src/arch.h       the CPU-specific part
src/util.c       messages and small helpers
demo/            tripmeter, the demo program; replay, the program of bench.sh
examples/        whatif.sh: one moment of the target's awk, continued three times;
                 bench.sh: when continuing a saved moment is quicker than starting over
tests/victims/   self-checking test programs
tests/run.sh     regression tests, run on the target
scripts/         build environment, QEMU helper, test and demo drivers
```

## Licence

MIT, see [LICENSE](LICENSE). QNX is a trademark of its owner; this is an
independent project and is not affiliated with or endorsed by it.
