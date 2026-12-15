# Test results

State: **15 Dec 2026, morning (CET)**. Every run listed under "Results" was
made with the programs and scripts of this commit, on two virtual machines
started that morning.

## Environment

- QNX OS 8.0.0, x86_64, the QNX QEMU image, as root
- two instances of QEMU 11.1.0, software emulation (TCG) on a Windows-on-ARM
  host: `-cpu max -smp 2 -m 256M`, disk with `snapshot=on` ("alpha" on ssh
  port 2231, "bravo" on 2233). Each machine measures the rate of its cycle
  counter when it starts: 995,740,170 and 1,003,409,318 cycles per second
  this time, 0.8 % apart. The clock tests between the two machines live on
  that difference.
- built with `qcc -Vgcc_ntox86_64 -O2` from QNX SDP 8.0

All figures are measurements of Thaw itself, under emulation.

## Results

| Run | Result |
|---|---|
| complete suite, `scripts/test.sh` (23 tests, one machine) | 23 of 23 passed |
| `heap` round trips in a loop, on the second machine while the suite ran on the first (8.4 MB, 15 threads) | 10 of 10 restored; each time all 13 workers climbed out of their recursion and all 533 stack frames were checked; no failed self-check; nothing left behind |
| `scripts/test-migrate.sh`: seven programs moved from alpha to bravo through a pipe, then the entries `handover`, `clockrate` and `check` | 10 of 10 passed (details below) |
| `examples/whatif.sh`: the target's `awk`, one image, three continuations | `101 0 OK`, `101 3 ALARM`, `101 0 OK`, each equal to a complete run from the first value; started fresh on the last value alone: `1 1 OK`. The transcript in the README is from this run |
| `scripts/demo.sh`, driven by a script (10:57 to 11:03): `setup`, `run`, `dock`, `look`, `move --cut`, `move`, `look`, `move`, `move --cut`, a move to the machine the program is on, `move --lost`, `look`, settling that by hand, `move`, `look`, `whatif` | Each command did what it should. Both `--cut` moves made no copy, and the original carried on (exit status 1). The three moves went through, and each original was ended only once its copy had added a line to the log (0). The move to the machine the program was on did nothing (2). With the answer thrown away (2), the copy ran on the other machine while the original stayed suspended: `pidin` listed its three threads as stopped, and its log did not grow, until it was ended by hand. `look` showed the same three threads, the same channel and the same 20 ms timer before and after each move. The trip log over both machines: 150 lines, sequence numbers 1 to 150, each once. Nothing of the demo was left running when the terminals were closed |
| `scripts/demo.sh bench bravo`, three times (11:04 to 11:05), with logs of 1,000, 100,000 and 1,000,000 values | Every continuation equal, digest included, to the complete run with the same next value, in all three runs. Three complete runs against one run, a freeze and three restores: 1,000 values 0.16 to 0.23 s against 0.87 to 1.30 s; 100,000 values 0.85 to 1.13 s against 1.37 to 1.41 s; 1,000,000 values 5.34, 7.08 and 7.50 s against 3.29, 3.79 and 2.80 s. A freeze took 0.15 to 0.27 s, a restore 0.11 to 0.29 s. No other test ran at the time; one virtual machine that is not part of these tests was running on the same host |

What the suite checks is listed in [docs/tests.md](docs/tests.md). In short: after each
freeze-and-restore the program must have a new process id, its counters must
keep growing, and no status line it ever printed may report a failed
self-check; `full`, `takeback` and `handover` also require that the
program's own log has every sequence number exactly once. The eight damaged
or incomplete images of `badimage` and `takeback` were each refused for
their real fault ("image is cut short", "not a thaw image", "image is
damaged (its checksum does not match its contents)"), and the copy that had
nowhere to write its process id was not started. In `check`, `restore -n`
said "can be restored here" twice and refused twice, once because the
program's file was gone ("No such file or directory ... it is needed at the
same path") and once because another file was in its place ("is not the
file the process was using when it was frozen").

### Time a process is held stopped while it is read

From Thaw's own reports in the suite run and in the two runs beside it:

| Program | Threads | Memory saved | Freezes | Held stopped |
|---|---|---|---|---|
| `v_full` | 5 | 108 to 252 KB | 18 | 80 to 187 ms, mean 129 ms |
| `v_sync` | 13 | 148 KB to 1.1 MB (the largest with `-a`) | 15 | 109 to 199 ms, mean 151 ms |
| `v_heap` | 15 | 8.4 MB | 2, and 10 in the loop | 350 and 360 ms; in the loop 303 to 479 ms, mean 344 ms |
| `v_cpp`, `v_fpu`, `v_signal`, `v_stdin`, `v_clock` and its copy in `check` | 1 to 4 | 88 to 188 KB | 1 each, `v_stdin` 2 | 55 to 113 ms |
| the target's `awk` (`whatif`) | 1 | 164 KB | 1, and 1 in the example | 101 ms; in the example 101 ms |

That is only the time the original stands still while Thaw reads it. The time
until a copy runs elsewhere is longer; the next table has both.

### The two-machine test in detail

Run of 15 Dec, 10:48 to 10:57. Each program is started on the first machine
and sent to the second in one pipeline, `thaw freeze -k -o - PID | ssh ...
thaw restore -d -`.

| Program | Stopped to be read | Whole move | Result |
|---|---|---|---|
| `v_sync` | 130.7 ms | 2.7 s | carried on under a new process id, every self-check passing |
| `v_fpu` | 71.6 ms | 30.2 s | carried on under a new process id, every self-check passing |
| `v_cpp` | 116.8 ms | 2.2 s | carried on under a new process id, every self-check passing |
| `v_signal` | 69.6 ms | 2.2 s | carried on under a new process id, every self-check passing |
| `v_clock` | 64.1 ms | 3.3 s | its clocks agree with the second machine's (within 0.00 s on the monotonic clock and 0.00 s on the wall clock, to two decimals) and, sent back, with the first's (within 0.03 s on both); what it keeps of the clock rate for itself was left alone; each restore reported the two variables of the C library it updated, and no more |
| `v_heap` | 378.7 ms | 7.7 s | all 13 workers climbed out of the recursion they were frozen in, 533 stack frames checked |
| `tripmeter` | 92.8 ms | 2.1 s | noticed the move; by its own clock it stood still for 0.65 s |

For every program the test requires that the restore on the second machine
says that the copy runs, that the program has a new process id there, that
its counter has gone on from where it was, that no status line reports a
failed self-check, and that the original is gone from the first machine.

"Whole move" runs from the first command to the answer of the restore and
includes an ssh login on each machine, so it says more about the test
set-up than about Thaw. `v_fpu` has three threads in tight loops on a
machine with two virtual CPUs; a login to such a machine takes long under
emulation, and that is where the time of its move goes.

Under emulation these times vary a good deal from run to run. In the four
complete runs of this test in this round, `v_heap` was stopped for 211,
616, 267 and 379 ms, and the six small programs for 41 to 68, 89 to 218, 80
to 247 and 64 to 131 ms. They are measurements of single runs, not bounds.

The two entries that are not programs, in the test's own words:

- `handover`: "a cut-off image made no copy and the original (pid
  108007446) carried on; sent whole, it continues as pid 56205333, and only
  then was the original ended; with the answer lost on the way back, the
  original (pid 108437526) stayed suspended beside the running copy (pid
  56418325) until that had been looked at"
- `clockrate`: "the machines count 995740170 and 1003409318 cycles per
  second. restore -c changed the program's own copies of the rate along with
  the library's; a program whose C library could not be located was refused
  without -c and carried on where it was, then went across with -c; its
  clocks were right each time"
- `check`: "the image of a program started from a file that only the first
  machine has was refused on the second for that file (2.1 s); one it can
  run was found restorable there, its clock correction included (1.8 s); no
  trial copy ran or was left, and both originals (pids 109715478,
  109850647) ran on". The times include the freeze, both ssh logins and the
  transfer. Before the correction for failure 17, the second check took
  40.8 s.

## How the test round went

After commit `1704563` the code changed in two rounds, and nothing was run
until both were written. Then:

1. **14 Dec, 23:55.** The complete suite for the first time with the new
   code: 20 of 20. Ten `heap` round trips: 10 of 10.
2. **15 Dec, 00:00.** The two-machine test: 7 of 9. `v_clock` and
   `clockrate` failed, both for the reason described as failure 14 below.
3. **00:14.** The two failed entries again, with the correction. `v_clock`
   passed. While `clockrate` was in its last step, the host computer went
   into standby; that step reported clocks 5,369 s apart and the run ended
   there. The host was restarted in the morning, which ended both virtual
   machines.
4. **09:23**, on freshly started machines, the same two entries with the
   same build: both passed. We take the 5,369 s for an effect of the standby
   on the emulated machines' clocks; that was not looked into further.
5. **09:25 to 09:38.** With one more change to the same function (when no
   word in the library's memory holds the old rate, the restore goes on with
   a warning instead of being refused): the complete suite, 20 of 20; ten
   `heap` round trips, 10 of 10; the complete two-machine test, 9 of 9.
6. **09:40 to 09:53.** Two more changes to that function: a library that
   holds the old rate, but in no word that is recognisably its variable, is
   refused even when the other library's variable was found; and the warning
   about words that are left alone was reworded. With that build: the
   complete suite, 20 of 20; ten `heap` round trips, 10 of 10; the complete
   two-machine test, 9 of 9.
7. **Meanwhile, from outside.** A further review, made by someone else on a
   copy of the working tree and with virtual machines of its own, reported
   failure 15 in the demo script. `scripts/demo.sh` was corrected before the
   scripted demo run began at 09:53. That run went through, the new case
   included: the trip log over both machines had 139 lines, every sequence
   number once.
8. **10:00.** The same demo run had shown failure 16, a warning that did not
   deserve the name. It became a detail of `restore -v`. With that build,
   10:01 to 10:19: the complete suite, 20 of 20; ten `heap` round trips, 10
   of 10; the complete two-machine test, 9 of 9; the scripted demo, with a
   trip log of 126 lines, every sequence number once.
9. **10:25 to 10:42.** A later report of the same outside review suggested
   three additions, and they went in: the dry run of `freeze` ends with one
   list of what would not come through and says in its exit status whether
   there is anything on it; `restore -n` checks on a machine whether an
   image would run there; and `examples/bench.sh` measures when continuing
   a saved moment is quicker than starting over. Three suite tests and one
   entry of the two-machine test came with them. The first run of the new
   check showed failure 17, which was corrected at once. Then everything
   once more: the runs under "Results", 10:43 to 11:05, are all of that build
   and of the scripts as they are in this commit.

So in this round the complete suite has passed five times out of five, the
two-machine test four times as a whole since the correction for failure 14,
and the scripted demo three times since the correction for failure 15. The
three new suite tests and the new entry of the two-machine test have passed
in every run since they were written: once each before the final run, and
in it. Nothing was run more often than that, except what is listed as a
loop.

During steps 5 to 7 the other review kept between one and four more virtual
machines busy on the same host, and during the runs under "Results" one
virtual machine that is not part of these tests was running there. The
times measured differ from run to run (see the note under the two-machine
table).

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
   the wait was actually needed several times (it is reported with `-v`; in
   4 of the 10 round trips of the loop above) and none failed.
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
   the first machine (docs/how-it-works.md: clock rate), so they were off by an amount that
   grows with the uptime of the new machine. The restorer now replaces the
   library's copies of the old rate. Which words those are took three
   attempts to get right: see 9 and 14. `test-migrate.sh` sends `v_clock` to
   the second machine and back and compares the clocks it reads with those of
   a program started on each machine; with a build from before the first
   correction that test fails (12.9 s apart after the way back). Looking for
   this also showed that the check for "a good moment" counted pulses that
   had only arrived because of the stop itself; the channels are now looked
   at first, directly after the stop.
5. **A check in the test script that could not fail.** The `stress` test's
   "no processes left behind" check used a pattern that the target's `grep`
   does not understand, so it always counted zero. Fixed.
6. **The suite did not return.** The `stdin` test left two helper processes
   behind that kept the connection of `scripts/test.sh` open for ten minutes
   after the last result had been printed. They now end with the test.
7. **The hand-over in the demo did not hear that the copy ran** (first
   scripted run of `move`). The two sides leave each other notes in files,
   and those were kept in `/dev/shmem`, where a file cannot be renamed:
   `thaw restore -p` could not finish its file ("Function not implemented").
   The copy ran, the script never learned its process id, and, as it is
   meant to when it does not know, it left the original suspended and said
   so. Used again in that state, the script then woke the original next to
   its copy, and the program's log got every line twice from there on. Three
   changes: `restore -p` writes the file in a single write where it cannot
   rename; the demo keeps its notes on a disk file system and only the image
   in memory; and `move` refuses to start when the target machine already
   has the program. A try by hand had not shown the problem, because the
   shell's `mv` quietly copies where it cannot rename.
8. **A wrong failure message in the demo** (the scripted run after that). A
   `move` that was refused had already cleared the notes on its target, among
   them the process id the dock there relies on; when the program later left
   that machine, the dock reported that no process could be made. The mover
   now clears nothing before it knows that it will send an image, and the
   notes about an arrival are cleared by the dock alone. In the two scripted
   runs of the final round (09:53 and 10:13), a refused move to alpha was
   again followed by the program leaving alpha, and alpha's terminal did not
   show that message.

The following were found by reading, in an outside review of commit
`1704563` and in going through the code again because of it. None of them
showed in a test, which is the point of several of them. What was changed
for them has run now, in the runs listed above.

9. **The clock correction could change the program's own data.** Copies of
   the old machine's cycle-counter rate were recognised by their value
   anywhere in writable memory (failure 4). The reviewer's test program kept
   the rate in a variable of its own and once as text; after a move the
   variable held the new machine's rate and the text still the old one. A
   number in the program's memory had been changed because it looked like a
   library's. The correction then went by place: the writable data of the C
   library and of the runtime linker, as their own headers describe it.
   `v_clock` got two such copies of its own, and the tests look at them.
   That is how the next failure of the same kind was found: see 14.
10. **Checks that could not fail**, four in the scripts found by the
    reviewer and one more of the same kind. The log check accepted an empty
    log and one that did not start at 1. The clock comparison printed 0.00
    when a clock value was missing. A count that could not be fetched from
    the other machine counted as zero. A cut-off copy of an image was used
    without a look whether it had been made. And the check that a restored
    program makes progress passed when no counter could be read at all.
11. **A stack check that never ran.** `v_heap` put data on thirteen stacks,
    41 frames deep, and each frame compares its data when the function
    returns. The thirteen workers never returned. Their stacks were restored
    in every run and compared in none. Now they return after every restore:
    533 frames are checked each time, and a control run changes one word on
    purpose and must find exactly it.
12. **A hand-over that took every failure for "no copy".** The README gave
    the hand-over as an `if`: resume the original whenever the restore did
    not exit with 0. `ssh` exits with 255 when the connection fails, and it
    can fail after the copy has started. The script would then have woken
    the original next to its copy. A second way to the same end: `restore
    -p` only warned when it could not write the process id, so the copy ran
    and the side that waited for the file concluded that there was none.
    The hand-over now acts on three answers, and the two-machine test loses
    the answer on purpose.
13. **Successes that were none.** `thaw freeze -k` and `-s` exited with 0
    when a thread could not be put on hold or the original would not end,
    and an image was written, with a warning, even when no pass over the
    process had gone through without a thread moving. No logged run ever
    printed one of these warnings.

And one that the tests found themselves, in the final round:

14. **The clock correction still changed the program's data** (the
    two-machine test, the first time it ran with the changes for 9:
    `v_clock` and `clockrate` failed). `v_clock` keeps the rate once in a
    static variable and once in a block from `malloc()`. After the move the
    static variable was untouched and the block held the new machine's
    rate. The block lay inside the writable data of the C library: the
    library serves the first small allocations from a pool it keeps there.
    "In the library's data" does not mean "the library's". A self-contained
    image of `v_clock`, searched on the host, had five words holding the
    rate: the library's variable, the runtime linker's private copy of it,
    and three that are no variable of either (the program's static
    variable, its heap block and a word on its stack). A word is now changed
    only if the library itself identifies it as its variable: its table of
    exported symbols lists an 8-byte object at exactly that address, or its
    own code addresses that word directly. That makes the first two of the
    five. The two-machine test requires both of the program's copies to come
    through unchanged and `thaw restore -v` to report exactly two variables
    updated, on the way there and on the way back. `v_clock` has passed in
    all six runs since. `clockrate` has passed in five; in the other one,
    the first, which the host's standby cut off, it reported the clocks
    apart in its last step (see "How the test round went").

And one that an outside check found while that round was running:

15. **The demo's `move` woke the original although a copy was starting**
    (15 Dec, another outside review, made on a copy of the working tree
    with virtual machines of its own). `move` sends the image and then asks
    the other machine what became of it. When the sending step itself
    failed, the script took that for "no image has arrived" and told the
    original to carry on. The reviewer replaced the answer of that step by
    the status 255 that `ssh` gives when a connection fails, at a moment
    when the image had arrived and been announced. The dock started the
    copy, `move` woke the original, and both wrote to their logs: sequence
    numbers 21 to 29 twice. It is failure 12 again, in the one place of the
    demo script that had kept the two-way form; the two-machine test did not
    see it, because it tests the hand-over as the README gives it, not the
    demo's. Now the sending step has three outcomes as well: the other
    machine says that an image is there, it says that nothing arrived, or
    there is no answer, and then nothing is decided and the original is not
    woken. `move --lost` throws the answer away on purpose, and the scripted
    demo run includes it (see "Results"). Two smaller things from the same
    review went in with it: a copy counts as running only when it has added
    a line to the log, not when its process id appears anywhere in it; and a
    copy that started and has ended again is no longer treated like one that
    was never made, because it may have done part of its work. Then, too,
    nothing is decided.

And the last one, found by the scripted demo run that followed:

16. **A warning about Thaw's own leftovers.** From the second move on, the
    dock's terminal showed "warning: N other word(s) of the process hold"
    the old machine's clock rate and "are left as they are", with N growing
    from 1 to 4. The demo program keeps no copy of the rate. A
    self-contained image of it, made after a move there and back and
    searched on the host, showed where such words are: two in what a
    restorer leaves of its stack, and one in the page that it leaves of its
    own C library's data, which is that library's variable for the rate.
    The count was right and the warning was not: nothing uses those words.
    It is now a detail that `thaw restore -v` prints, and docs/limits.md
    says what the leftovers hold. The words themselves are still there.

And one that a new test found at once, on the morning of 15 Dec:

17. **A restore that gave up took about 40 seconds to say so.** The first
    run of `restore -n` on the second machine needed 43.7 s for a program
    of 88 KB. A trial copy, like every new process that a restore gives up
    after it exists, is removed by ending it from outside, and Thaw then
    waits until it is gone. But that process is Thaw's own child: once
    ended, it waits to be collected by Thaw, and the test for "gone" did
    not count that, so the wait ran to its limit of 3,000 rounds, which
    take about 40 s under emulation. Now a child of Thaw's that has ended
    counts as gone: the same check took 0.14 s. By the code, every restore
    that gave up after its new process existed had the same wait before it
    reported, the copy in the `takeback` test that has nowhere to write its
    process id among them; no test measured that time, and none failed
    because of it.

## Not tested

- anything but x86_64 under emulation: no real hardware, no AArch64
- a non-root user
- processes larger than 8 MB, or with more than 15 threads
- programs with their own resource managers, sockets or shared memory (these
  are reported as not carried over, see docs/limits.md)
- a lock owner id that sits in a register or stack slot at the moment of the
  freeze: the code for it exists, no test hits that window on purpose
- a connection that really breaks in the middle of a hand-over: the
  two-machine test and `demo.sh move --lost` only make an answer get lost
- a copy that starts and ends again before its original is given up: the
  demo script has a branch for it that no run has taken
- `thaw restore` or `thaw freeze` being killed half-way
- a statically linked program (the refusal for a library that cannot be
  located is tested with a program restored from a self-contained image)
- a library that holds the old rate only in words it neither exports nor
  addresses: that refusal has never been triggered
- the search for a direct reference in a library's code on anything but the
  runtime linker and the C library of this one system image
- two machines whose cycle counters run at exactly the same rate: the
  `clockrate` entry then has nothing to test and says so
- an image altered on purpose with its checksum recomputed: the checksum is
  no signature
- a program that keeps a copy of a locked mutex as data: the outside review
  of 15 Dec built one, and Thaw changed the copy in each of three restores
  (docs/limits.md, lock owners). Thaw's own tests only have words that
  nearly look like a held lock and must stay as they are
- moving between machines with different libraries or CPUs
- a host that goes to sleep in the middle of a run, other than by accident
  (see "How the test round went")
- `restore -n` for an image whose process had a pipe or FIFO open for
  writing by path, where a restore would wait for a reader: the check has a
  branch for it that no test takes
- that a machine found fit by `restore -n` is still fit at the moment of
  the move: the check speaks for the moment it is made
- the benchmark on anything but these two emulated machines, and with any
  program but `demo/replay`: its figures say where continuing pays for that
  program there, not in general

## How to run

```sh
scripts/test.sh                 # complete suite on the target at ssh port 2231
scripts/test.sh heap heap heap  # repeat single tests
scripts/test-migrate.sh         # second target at ssh port 2233
scripts/demo.sh whatif          # the awk example, on the first target
scripts/demo.sh bench           # the benchmark, on the first target
```
