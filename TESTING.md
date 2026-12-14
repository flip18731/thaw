# Test results

State: **14 Dec 2026, 21:35 CET. Work in progress.** The results below are
from before two changes made this evening (Thaw now waits until every thread
of a stopped process has come to rest, and reads the process again if a
thread finished a kernel call meanwhile). The complete suite is being run
again with that code; this file is rewritten when it is through.

## Environment

- QNX OS 8.0.0, x86_64, the QNX QEMU image, as root
- QEMU 11.1.0, software emulation (TCG) on a Windows-on-ARM host:
  `-cpu max -smp 2 -m 512M`, disk with `snapshot=on`
- Built with `qcc -Vgcc_ntox86_64 -O2` from QNX SDP 8.0

All numbers below are measurements of Thaw itself under emulation.

## What has been run

**Round trips by hand, `v_full`** (five threads: timer pulses on an own
channel, semaphore with timeout, CPU-bound thread, append-mode log, input
file). Four generations in a row of the same process: the program's log had
301 numbered lines with no gap and no repeated line, and no self-check
failed. Image size 140 to 197 KB; the process was held stopped for 30 to 70 ms.

**Complete suite, first run** (12 tests, before the fixes below): 10 passed
(`full sync fpu cpp stdin chain selfcontained keep suspend badimage`), 2
failed:

| Test | Failure | Cause | State |
|---|---|---|---|
| `signal` | the original was still there after `freeze -k`, and could not be removed | Thaw was still attached to the process as its debugger at the moment the process ended, and the process then waited for a debugger that had gone | fixed: Thaw now holds all threads, detaches, and only then sends the signal; `signal` passes |
| `heap` | `thaw restore` stopped with "cannot load thread 1's registers: Invalid argument" | not known, see open issues | not reproduced since |

**After the fixes:** `signal` 1 of 1. `sync`, extended so that three mutex
types and a write lock are held with waiters queued at the moment of the
freeze: 3 of 3. `heap` (8.3 MB in 2,130 pages, 15 threads, held stopped for
140 to 280 ms): 8 runs with 4 passes, then 8 of 8, then 3 of 3, plus 22
round trips outside the runner without a failure.

## Open issues

1. **Register load refused.** In 4 of the first 9 `heap` runs the kernel
   refused the general registers of the first thread
   (`DCMD_PROC_SETGREG`, `EINVAL`). It has not happened in the 33 `heap`
   round trips since, and never with another test program. The cause is not
   known. When it happens the restore fails cleanly: the half-built process
   is removed and the error is reported. `thaw restore` now retries the load
   and says so if a retry was needed.
2. **One failed self-check after a restore.** One restored `v_heap` (1 of 16
   successful restores in the runner at that point) reported a failed check.
   The program could not yet say which check; it can now. A likely cause is
   that owner words of locks were then found with a looser rule, which with
   8 MB of pattern data is expected to hit a data word in about 2 % of
   restores. The rule has since been tightened (README: lock owners). Not
   seen in the 3 `heap` runs since; that is too few to call it fixed.

## Not yet run with the current code

- the complete suite in one go, including the new `stress` test (ten
  generations of two programs)
- `scripts/test-migrate.sh`: moving programs between two machines
- `scripts/demo.sh` on real terminals
- an image arriving on standard input (`thaw restore -`), `freeze -o -`
- `thaw resume -k`
- the renaming of a lock owner held in a register or stack slot (added last;
  no test hits that window on purpose)
- a non-root user, AArch64

## How to run

```sh
scripts/test.sh                 # complete suite on the target at ssh port 2231
scripts/test.sh heap heap heap  # repeat single tests
scripts/test-migrate.sh         # second target at ssh port 2233
```
