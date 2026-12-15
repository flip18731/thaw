# The demo and the examples

[README](../README.md) · the scripts are in [`scripts/`](../scripts) and [`examples/`](../examples)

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
[Moving a process safely](moving-safely.md): the original is left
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
handlers over; see [Limits](limits.md). Nothing in this run depends on it.)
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
program. ([TESTING.md](../TESTING.md) has all three runs.)
