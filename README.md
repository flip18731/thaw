# Thaw

**Freeze a running QNX process into a file. Thaw it later, or on another machine, and it carries on where it left off.**

Thaw is checkpoint/restore for QNX OS 8.0, done entirely from user space. The
program being frozen is not modified, not relinked, not preloaded with
anything and does not have to cooperate. After the thaw it is the same process
again, threads, stacks, heap, timers, channels and open files included, with a
new process id.

<p align="center">
  <img src="docs/move.svg" width="706" alt="Three recorded terminals. The dashboard program tripmeter runs on alpha as pid 4911125 and has driven 0.432 km when the command 'scripts/demo.sh move alpha bravo' freezes it. It goes on from there on bravo as pid 1679384, and alpha reports that it has no process any more.">
</p>

<p align="center"><sub>A recording of 15 December 2026 at its real speed: two QNX 8.0.0 guests in QEMU, one process. <a href="docs/demo.md">Run it yourself.</a></sub></p>

**[Quick start](#quick-start)** · **[Demo](docs/demo.md)** · **[How it works](docs/how-it-works.md)** · **[Test results](TESTING.md)** · **[Limits](#limits)**

| QNX version | QNX OS 8.0 (SDP 8.0), tested on 8.0.0 |
|:---|:---|
| **Target** | x86_64, tested on the QNX x86_64 QEMU image with two virtual CPUs |
| **Toolchain** | `qcc` from QNX SDP 8.0 (`gcc_ntox86_64`), GNU make |
| **Language** | C11, about 2,900 lines, no dependencies beyond the C library |
| **Interfaces** | those QNX documents for debuggers and system-information tools: `/proc/<pid>/as`, `devctl()`, `ConnectServerInfo()`, standard I/O messages. No kernel module, no patched library, no change to the system image |
| **Tested** | 23 of 23 tests on one machine, 10 of 10 between two machines ([TESTING.md](TESTING.md)) |

## Continuing is not restarting

`examples/whatif.sh` shows the difference with a program nobody wrote for
this: the `awk` that is on the target. It reads sensor values and reports an
alarm if the last three were over 80. After 100 values, the last two of them
over 80, it waits for the next one. Thaw freezes that moment once, and the
image is then continued three times:

```
The same moment, continued three times (values read, high ones in a row, verdict):
  next value 79  ->  101 0 OK      the same as a complete run from the first value
  next value 81  ->  101 3 ALARM   the same as a complete run from the first value
  next value 79  ->  101 0 OK      the same as a complete run from the first value
  started fresh on 81 alone, awk says:  1 1 OK
```

Each copy read one line and answers as an `awk` does that has read all 101.
The last line is the control: the same input without the saved state gives
another answer. [More about this example](docs/demo.md#one-moment-three-futures),
and a measurement of [when it pays](docs/demo.md#does-it-pay).

## What it is for

- **Move a running program to another machine** without restarting it, for
  maintenance or to continue a long computation elsewhere. It keeps its
  counters, buffers, open log files and timers.
- **Keep a snapshot and go back to it**, for instance to the moment before a
  risky step. Without `-k` the original runs on.
- **Continue one saved state more than once.** Freeze a program shortly before
  the thing you want to study, and replay what follows with different input.
- **Find out first.** `thaw freeze -n` lists what of a process would not come
  through. `thaw restore -n` says whether an image would run on a machine,
  without running anything of it.

Restoring does not rewind anything outside the process: a file it had written
keeps its newer contents, and two copies of one image write to the same files.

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

Or as one pipeline to another machine, which keeps the image in memory until
the process runs:

```sh
thaw freeze -k -o - tripmeter | ssh bravo thaw restore -
```

All options are in [docs/commands.md](docs/commands.md). An image is a copy of
a process's memory, keys and passwords included: treat it like a core dump,
and restore only images you trust.

### The demo in the recording

It needs two targets that can be reached over ssh. Two QEMU instances of the
QNX image will do; [docs/demo.md](docs/demo.md) says how to start them.

```sh
scripts/demo.sh setup              # copy the binaries, name the machines alpha and bravo
scripts/demo.sh run                # terminal 1: tripmeter on alpha
scripts/demo.sh dock               # terminal 2: bravo waits for a process
scripts/demo.sh move               # terminal 3: move it to the other machine
scripts/demo.sh whatif             # the awk example from above, on alpha
```

## Moving a process safely

`freeze -k` ends the original as soon as the image is written. Over a network
that is too early: nobody knows yet whether a copy runs. With `-s` the
original is left suspended instead, and the answer of the restore decides:

```sh
ssh alpha thaw freeze -s -o - NAME | ssh bravo thaw restore -d -
case $? in
0) ssh alpha thaw resume -k NAME ;;     # the copy runs: end the original
1) ssh alpha thaw resume NAME ;;        # no copy was made: the original carries on
*) echo "no answer from bravo: look there before NAME is resumed or ended" ;;
esac
```

There are three answers, not two, and the demo can show each of them:

| Answer | What is known | The original | See it |
|---|---|---|---|
| `0` | the copy runs | is ended | `demo.sh move` |
| `1` | no process was made, nothing is left behind | carries on as the same process | `demo.sh move --cut` (the image is cut off on the way) |
| anything else | nothing: the connection may have failed after the copy had started | stays suspended until someone has looked at the other machine | `demo.sh move --lost` (the answer is thrown away) |

An image made with `-k` or `-s` is complete only once its original is on hold,
and `thaw restore` refuses every image that is not complete.
[docs/moving-safely.md](docs/moving-safely.md) has the reasons, and what this
cannot rule out.

## What is carried over

| State | After the thaw |
|---|---|
| Memory: program data, heap, stacks, anonymous mappings | at the same addresses with the same contents, except for the words Thaw corrects on purpose: [lock owners](docs/how-it-works.md#lock-owners), which contain the process id, and on another machine the C library's [clock rate](docs/how-it-works.md#clock-rate) |
| Program and library text | mapped again from the same files (checked against a checksum taken at freeze time), or stored in the image with `freeze -a` |
| Threads | same thread ids, names, priorities, scheduling policies, signal masks, thread-local data |
| CPU state | all general and floating-point/vector registers of every thread |
| Threads blocked in the kernel | sleep, mutex, condition variable, semaphore, join, message receive, signal wait: each [continues correctly](docs/how-it-works.md#threads-that-were-inside-a-kernel-call) |
| Locks | held mutexes and write locks stay held by the same thread |
| Channels | same channel ids and flags |
| Connections to its own channels | same connection ids |
| Timers | same ids, same event, remaining time and interval |
| Regular files | reopened by path, same descriptor number, flags and file position; descriptors that shared a position still share it |
| Terminal, pipe or socket on descriptors 0-2 | replaced by the streams of `thaw restore` |
| Clocks | the program reads the clocks of the machine it is on now |
| Ignored signals, umask, user and group ids | the same |
| Name and arguments | the same in `pidin`, for `slay`, and for the next `thaw freeze NAME` |

A restored process can be frozen again; the tests run chains of ten
generations.

## How it works

1. **Stop.** `thaw freeze` becomes the process's debugger through
   `/proc/<pid>/as`, stops it and waits until every thread has come to rest.
2. **Read.** It saves threads and registers, descriptors, channels, timers and
   memory. If a thread finished a kernel call in the meantime, it reads again:
   only a pass in which no thread moved makes an image.
3. **Seal.** The last eight bytes of the image are a checksum. With `-k` and
   `-s` they are written only after the original is on hold.
4. **Rebuild.** QNX has no call to create a thread or map memory in another
   process, so a second copy of `thaw`, the *restorer*, rebuilds the process
   from the inside: the same addresses, thread ids, channels, timers and
   descriptors.
5. **Hand over.** The first copy, the *controller*, then loads every thread's
   registers from the outside, unmaps the restorer's own code, heap and parking
   stacks, and lets the process run. From that instruction on it is the frozen program.

[docs/how-it-works.md](docs/how-it-works.md) explains each step, the image
format, what happens to a thread that was inside a kernel call, and how lock
owners and the clock rate are corrected.

## Tests

`tests/victims/` holds programs that check their own invariants all the time.
`tests/run.sh` freezes each of them on the target, ends it, restores it, and
expects a new process id, counters that keep growing and no failed self-check.

```sh
scripts/test.sh                 # build, copy to the target, run everything (23 tests)
scripts/test.sh heap chain      # selected tests
scripts/test-migrate.sh         # needs two targets: moves seven programs from one to the other, and more
```

[docs/tests.md](docs/tests.md) says what each test proves.
[TESTING.md](TESTING.md) has the results, every failure found on the way and
what became of it, and what has not been tested.

## Limits

`thaw freeze` prints a warning for each thing it finds that it cannot carry
over, and `thaw freeze -n` shows the list without saving anything. The main
limits, each explained in [docs/limits.md](docs/limits.md):

- **Signal handlers** revert to the default action. Ignored signals and
  signal masks are restored.
- **Signals and pulses still queued** at the moment of the freeze are lost.
- **Sockets, pipes, connections to other processes' channels**, shared memory
  with other processes, name-space registrations and interrupt handlers are
  not carried over.
- **Files** are reopened by path. A file the process was writing is created if
  it is missing; any other missing file is an error unless `-f` is given.
- **Time.** A sleep starts again from the beginning, a timed wait returns
  `ETIMEDOUT` once, and the monotonic clock is that of the new machine.
- **Identity.** The process id changes; one the program stored is stale.
- **Same kind of machine.** The same architecture, the same floating-point
  state layout and identical library files are required. x86_64 only so far.
- **Statically linked programs** are refused on a machine whose cycle counter
  runs at another rate, unless `restore -c` is given.
- **Lock owners are found by pattern.** Data that looks exactly like a mutex
  locked by a thread of the old process is rewritten too.
- **Images are not signed.** The checksum finds damage, not intent.

## Layout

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
docs/            how it works, commands, demo, safe hand-over, tests, limits
```

## Licence

MIT, see [LICENSE](LICENSE). QNX is a trademark of its owner; this is an
independent project and is not affiliated with or endorsed by it.
