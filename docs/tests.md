# The tests

[README](../README.md) · [results](../TESTING.md)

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
