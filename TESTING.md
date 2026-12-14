# Test results

State: **14 Dec 2026, evening (CET)**, for the code in this commit.

## Environment

- QNX OS 8.0.0, x86_64, the QNX QEMU image, as root
- two instances of QEMU 11.1.0, software emulation (TCG) on a Windows-on-ARM
  host: `-cpu max -smp 2 -m 256M`, disk with `snapshot=on` ("alpha" on ssh
  port 2231, "bravo" on 2233)
- built with `qcc -Vgcc_ntox86_64 -O2` from QNX SDP 8.0

All figures are measurements of Thaw itself, under emulation.

## Results with the code as committed

| Run | Result |
|---|---|
| complete suite, `scripts/test.sh` (15 tests, one machine) | 15 of 15 passed |
| `heap` round trips in a loop (8.3 MB, 15 threads) | 20 of 20 restored, no failed self-check, nothing left behind (run before the last change to the clock handling, which only acts between machines) |
| `scripts/test-migrate.sh`: six programs moved from alpha to bravo through a pipe | 6 of 6 passed; `v_clock`, sent there and back, read the same clocks as a program started on each machine (0.00 s and 0.08 s apart; the comparison resolves a quarter of a second) |
| the demo, scripted (`demo.sh setup`, `run`, `dock`, then three moves: there, back, there) | 3 of 3 moves; the program's log over both machines has sequence numbers 1 to 59, none missing, none twice; the time away that the program shows (0.7, 0.6 and 0.2 s) is the one `thaw restore` reports |

What the suite checks is listed in the README. In short: after each
freeze-and-restore the program must have a new process id, its counters must
keep growing, and no status line it ever printed may report a failed
self-check; `full` and `handover` also require that the program's own log has
every sequence number exactly once.

Time a process is held stopped while it is read, in the suite run:

| Program | Threads | Memory | Freezes | Held stopped |
|---|---|---|---|---|
| `v_full` | 5 | 252 KB | 16 | 31 to 200 ms, mean 106 ms |
| `v_sync` | 13 | 292 KB | 15 | 65 to 202 ms, mean 121 ms |
| `v_heap` | 15 | 8.3 MB | 1 | 160 ms (167 to 432 ms, mean 244 ms, in the loop of 20, which shared the host with a suite run) |
| `v_cpp`, `v_fpu`, `v_signal`, `v_stdin` | 2 to 4 | about 100 to 190 KB | 1 each | 23 to 46 ms |
| `tripmeter` (demo) | 3 | 112 to 144 KB | 3 | 50 to 79 ms |

That is only the time the original stands still while Thaw reads it. The time
until the copy runs is longer: the demo program, moved between the two virtual
machines through two ssh connections, saw 0.2 to 0.7 s pass.

## Failures found on the way, and what became of them

1. **The original could not be ended** (`signal`, first complete run). Thaw
   was still attached to the process as its debugger when the process began
   to end, and the process then waited for a debugger that had gone. Thaw
   now puts every thread on hold, detaches, and only then sends the signal.
   Not seen since.
2. **"cannot load thread 1's registers" / "thread 1 is not where it should
   be"** (`heap`, in roughly one restore out of six). Thaw looked at the
   threads of the new process immediately after asking for it to be stopped;
   a thread that was executing at that moment had not come to rest yet.
   Thaw now waits until every thread shows as stopped. In the restores since,
   the wait was actually needed several times (it is reported with `-v`) and
   none failed.
3. **One failed self-check after a restore** (`heap`, once, early on). Not
   reproduced, and the test program could not yet say which check had failed
   (it can now). Two things that could have caused it have been closed
   since: lock owners were then recognised by a looser rule that would hit a
   data word in about 2 % of restores of this program, and the process was
   read without checking that no thread finished a kernel call in the
   meantime (now it is read again when that happens). Not seen in any run
   listed above, but the cause was never proven.
4. **The demo program reported being away for 2.5 s when the move took
   0.5 s**, and after the move back for less than no time. A program moved to
   another machine kept computing its clocks with the cycle-counter rate of
   the first machine (README: clock rate), so they were off by an amount that
   grows with the uptime of the new machine. The restorer now replaces the
   copies of the old rate. A first version of that only held for the first
   move: it looked for the copies in the static data of the libraries, and a
   process that has been thawed once has no memory labelled as such any more,
   so on the way back nothing was corrected (the demo then showed 12.4 s for
   a move of 0.8 s). The copies are now found by value. `test-migrate.sh`
   sends `v_clock` to the second machine and back and compares the clocks it
   reads with those of a program started on each machine; with the build from
   before this change that test fails (12.9 s apart after the way back).
   Looking for this also showed that the check for "a good moment" counted
   pulses that had only arrived because of the stop itself; the channels are
   now looked at first, directly after the stop.
5. **A check in the test script that could not fail.** The `stress` test's
   "no processes left behind" check used a pattern that the target's `grep`
   does not understand, so it always counted zero. Fixed; the results above
   are with the working check.
6. **The suite did not return.** The `stdin` test left two helper processes
   behind that kept the connection of `scripts/test.sh` open for ten minutes
   after the last result had been printed. They now end with the test.

## Not tested

- anything but x86_64 under emulation: no real hardware, no AArch64
- a non-root user
- processes larger than 8 MB, or with more than 15 threads
- programs with their own resource managers, sockets or shared memory (these
  are reported as not carried over, see README: limits)
- a lock owner id that sits in a register or stack slot at the moment of the
  freeze: the code for it exists, no test hits that window on purpose
- moving between machines with different libraries or CPUs

## How to run

```sh
scripts/test.sh                 # complete suite on the target at ssh port 2231
scripts/test.sh heap heap heap  # repeat single tests
scripts/test-migrate.sh         # second target at ssh port 2233
```
