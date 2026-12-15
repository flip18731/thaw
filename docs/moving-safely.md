# Moving a process safely

[README](../README.md) · [commands](commands.md)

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
hold (see [The image](how-it-works.md#the-image)): a freeze that breaks off earlier lets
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
