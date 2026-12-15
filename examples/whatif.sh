#!/bin/sh
# What if? One moment of a running program, continued three times.
#
# Runs on the QNX target:      sh whatif.sh [DIRECTORY-THAW-IS-IN]
# From the host, with the two demo machines up:      scripts/demo.sh whatif [alpha]
#
# The program is the awk that is on the target. Nobody wrote it for this and
# it is not prepared in any way. It reads sensor values, one per line, and
# counts how many in a row were over 80; three in a row are an alarm. After
# 100 values, the last two of them over 80, it waits for the next one.
#
# That moment is frozen once. The image is then continued three times: with
# 79 as the next value, with 81, and with 79 once more, to show that a
# continuation leaves the image as it was. Each copy of awk finishes the run
# from the state it had built up: values read, high ones in a row, verdict.
# For comparison the script also runs awk from the first value each time,
# and once from nothing on the value 81 alone.
THAW=${1:-$(dirname "$0")}/thaw
W=${TMPDIR:-/tmp}/thaw-whatif.$$
[ -x "$THAW" ] || { echo "whatif: $THAW not found (give the directory thaw is in)" >&2; exit 2; }
command -v awk > /dev/null 2>&1 || { echo "whatif: there is no awk on this machine" >&2; exit 2; }
mkdir -p "$W" || exit 1
pause() { sleep 0.2 2> /dev/null || sleep 1; }
tidy() { rm -f "$W/hold"; pause; rm -rf "$W"; }

rule='{ run = ($1 > 80 ? run + 1 : 0); if (NR == 100) { print "READY", NR, run; fflush() } }
      END { print NR, run, (run >= 3 ? "ALARM" : "OK") }'
awk 'BEGIN { for (i = 0; i < 98; i++) print 60; print 81; print 81 }' > "$W/values"

# awk gets the 100 values through a pipe that stays open, so it waits for more. (The shell in the middle
# only writes down its process id and then becomes awk; awk's output goes through a pipe as well, so that
# each copy writes to wherever "thaw restore" was started. What goes to /dev/null is the shell's remark
# that one of its processes was ended, which is what "freeze -k" does to the original.)
: > "$W/hold"
( (cat "$W/values"; while [ -e "$W/hold" ]; do pause; done) |
    sh -c 'echo $$ > "$0"; exec awk "$1"' "$W/pid" "$rule" 2>&1 | cat > "$W/out" ) 2> /dev/null &
i=0
while ! grep -q "^READY" "$W/out" 2> /dev/null && [ $i -lt 100 ]; do i=$((i + 1)); pause; done
pid=$(cat "$W/pid" 2> /dev/null)
if ! grep -q "^READY 100 2$" "$W/out" || [ -z "$pid" ]; then
    echo "whatif: awk did not get as far as its 100th value" >&2
    tidy
    exit 1
fi
echo "awk (process $pid) has read 100 values, the last two over 80, and waits for the next one."
"$THAW" freeze -k -o "$W/moment.thaw" "$pid" || { tidy; exit 1; }
rm -f "$W/hold"

echo
echo "The same moment, continued three times (values read, high ones in a row, verdict):"
r=0
for next in 79 81 79; do
    got=$(echo $next | "$THAW" restore "$W/moment.thaw" 2> "$W/restore.err")
    whole=$( (cat "$W/values"; echo $next) | awk "$rule" | tail -1)
    if [ -n "$got" ] && [ "$got" = "$whole" ]; then
        printf '  next value %s  ->  %-13s the same as a complete run from the first value\n' "$next" "$got"
    else
        echo "  next value $next  ->  \"$got\"   BUT a complete run from the first value says \"$whole\""
        cat "$W/restore.err" >&2
        r=1
    fi
done
echo "  started fresh on 81 alone, awk says:  $(echo 81 | awk "$rule")"
tidy
exit $r
