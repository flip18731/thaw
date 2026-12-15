#!/bin/sh
# Does it pay? A moment that takes long to reach, and three ways to go on from it.
#
# Runs on the QNX target:     sh bench.sh [DIRECTORY-THAW-IS-IN [NUMBER-OF-VALUES ...]]
# From the host, with the two demo machines up:     scripts/demo.sh bench [alpha] [NUMBER ...]
#
# The program is demo/replay.c: it works through a recorded log of sensor
# values and keeps a verdict. The interesting moment is the end of the log,
# where the next value decides: 79 leaves it at OK, 81 makes an alarm. Three
# next values are tried: 79, 81 and 79 once more.
#
# Without thaw, each try works through the whole log again. With thaw, the
# log is worked through once, the program is frozen where it waits for the
# next value, and each try is a restore of that image. Both ways are timed
# from start to finish, and each continuation's result must be the same, to
# the last digit of its digest, as that of the complete run with the same
# next value. The script exits with 1 if one is not.
#
# These are times of one run on whatever machine this is. Where the log is
# short, three complete runs are quicker than one freeze and three restores;
# the table shows where that turns.
DIR=${1:-$(dirname "$0")}
[ $# -gt 0 ] && shift
SIZES=${*:-1000 100000 1000000}
THAW=$DIR/thaw
PROG=$DIR/replay
W=${TMPDIR:-/tmp}/thaw-bench.$$
[ -x "$THAW" ] && [ -x "$PROG" ] || { echo "bench: thaw and replay are needed in $DIR" >&2; exit 2; }
case "$(date +%N 2> /dev/null)" in ''|*[!0-9]*) echo "bench: date cannot give nanoseconds here" >&2; exit 2 ;; esac
mkdir -p "$W" || exit 1
now() { date +%s%N; }
sec() { ms=$(( ($2 - $1) / 1000000 )); printf '%d.%02d' $((ms / 1000)) $((ms % 1000 / 10)); }
tidy() { rm -f "$W/hold"; sleep 0.2 2> /dev/null || sleep 1; rm -rf "$W"; }
r=0

printf '%10s  %-20s  %-58s  %s\n' values "three complete runs" "once, frozen, continued three times" results
for n in $SIZES; do
    "$PROG" -g "$n" > "$W/log" || { tidy; exit 1; }

    # Without thaw: the whole log, three times.
    t0=$(now)
    i=0
    for next in 79 81 79; do
        i=$((i + 1))
        (cat "$W/log"; echo $next) | "$PROG" > "$W/full.$i"
    done
    t1=$(now)

    # With thaw: the log once; the program waits for more and is frozen there; then three restores.
    # (The program's output goes through a pipe, so that each copy writes where its restore runs. What
    # goes to /dev/null is the shell's remark that one of its processes was ended, by "freeze -k".)
    : > "$W/hold"
    : > "$W/out"
    t2=$(now)
    ( (cat "$W/log"; while [ -e "$W/hold" ]; do sleep 0.2 2> /dev/null || sleep 1; done) |
        sh -c 'echo $$ > "$0"; exec "$1" -r "$2"' "$W/pid" "$PROG" "$n" | cat > "$W/out" ) 2> /dev/null &
    while ! grep -q "^READY" "$W/out" 2> /dev/null; do sleep 0.01 2> /dev/null; done
    t3=$(now)
    "$THAW" freeze -k -o "$W/moment.thaw" "$(cat "$W/pid")" 2> "$W/freeze.err" || { cat "$W/freeze.err" >&2; tidy; exit 1; }
    t4=$(now)
    rm -f "$W/hold"
    i=0
    for next in 79 81 79; do
        i=$((i + 1))
        echo $next | "$THAW" restore "$W/moment.thaw" > "$W/cont.$i" 2>> "$W/restore.err"
        eval "t$((4 + i))=\$(now)"
    done

    same=0
    for i in 1 2 3; do
        [ -s "$W/full.$i" ] && [ "$(tail -1 "$W/cont.$i")" = "$(cat "$W/full.$i")" ] && same=$((same + 1))
    done
    if [ $same = 3 ]; then verdict="all three the same as the complete runs"
    else verdict="ONLY $same OF 3 the same as the complete runs"; r=1; fi
    printf '%10s  %-20s  %-58s  %s\n' "$n" "$(sec $t0 $t1) s" \
        "$(sec $t2 $t7) s (log $(sec $t2 $t3), freeze $(sec $t3 $t4), restores $(sec $t4 $t5) $(sec $t5 $t6) $(sec $t6 $t7))" "$verdict"
    [ $same = 3 ] || { echo "  complete runs:"; cat "$W"/full.*; echo "  continuations:"; cat "$W"/cont.*; cat "$W/restore.err"; } >&2
    rm -f "$W"/full.* "$W"/cont.* "$W/restore.err" "$W/moment.thaw"
done
echo
echo "A complete run with 79 and one with 81 as the next value give (count, run, mean, digest, verdict):"
(cat "$W/log"; echo 79) | "$PROG"
(cat "$W/log"; echo 81) | "$PROG"
tidy
exit $r
