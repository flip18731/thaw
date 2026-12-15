#!/bin/sh
# Thaw regression tests. Runs on the QNX target, next to the binaries.
#
#   run.sh [BINDIR [WORKDIR [TEST...]]]
#
# Every test program checks its own invariants and prints status lines of
# the form "v_name pid=N counter=N ... fails=N". A test freezes the program,
# ends it, restores it from the image and expects: a new process id, the
# first counter still growing, and fails=0 on every line ever printed.
#
# A check that finds nothing to look at fails: an empty log, a status line
# without the number that is asked for, a damaged copy that was not made.

BIN=${1:-$(dirname "$0")}
W=${2:-/tmp/thaw-tests}
[ $# -ge 2 ] && shift 2 || shift $#
TESTS=${*:-"full sync signal fpu cpp heap clock stdin branch whatif chain selfcontained keep suspend takeback handover pipe objects badimage dryrun check bench stress"}
THAW=$BIN/thaw
[ -x "$THAW" ] || { echo "run.sh: $THAW is not there" >&2; exit 2; }
# Several tests count processes with pidin; without it they would count none and pass for nothing.
pidin -p $$ > /dev/null 2>&1 || { echo "run.sh: pidin is needed and does not work on this machine" >&2; exit 2; }
passed=0
failed=""
why=""

mkdir -p "$W" || exit 1
: > "$W/log"
sleep 0.1 2>/dev/null && TICK=0.2 || TICK=1

lines() { n=$(grep -c "^v_.* fails=" "$1" 2>/dev/null); echo "${n:-0}"; }
last() { grep "^v_.* fails=" "$1" 2>/dev/null | tail -1; }
field() { echo "$1" | sed -n "s/.* $2=\([0-9]*\).*/\1/p"; }
counter() { echo "$1" | awk '{ split($3, a, "="); print a[2] }'; }
num() { case "$1" in ''|*[!0-9]*) return 1 ;; esac; return 0; }     # a number, and not nothing
size_of() { [ -f "$1" ] || { echo 0; return; }; n=$(wc -c < "$1"); echo $((${n:-0} + 0)); }

wait_field() {      # FILE KEY VALUE SECONDS: until the last status line says KEY=VALUE
    i=0
    while [ "$(field "$(last "$1")" "$2")" != "$3" ]; do
        i=$((i + 1))
        [ $i -gt $(($4 * 5)) ] && return 1
        sleep $TICK
    done
    return 0
}

wait_lines() {      # FILE COUNT SECONDS
    i=0
    while [ "$(lines "$1")" -lt "$2" ]; do
        i=$((i + 1))
        [ $i -gt $(($3 * 5)) ] && return 1
        sleep $TICK
    done
    return 0
}

start() {           # NAME [ARGS...]: run v_NAME with its output in $W/NAME.out
    name=$1; shift
    : > "$W/$name.out"
    "$BIN/v_$name" "$@" > "$W/$name.out" 2>&1 < /dev/null &
    wait_lines "$W/$name.out" 3 30 || { why="v_$name did not start"; return 1; }
}

finish() {            # OUTFILE: end whichever process printed the last line
    pid=$(field "$(last "$1")" pid)
    [ -n "$pid" ] && kill -9 "$pid" 2> /dev/null
    sleep 1
}

hold() {            # FILE: keep running (and so keep a pipe open) for as long as FILE exists
    while [ -e "$1" ]; do sleep $TICK; done
}

healthy() {         # OUTFILE: there are status lines, and none ever reported a failed self-check
    [ "$(lines "$1")" -gt 0 ] || { why="no status line in $1"; return 1; }
    if grep "^v_.* fails=" "$1" | grep -qv " fails=0"; then
        why="self-check failed: $(grep "^v_.* fails=" "$1" | grep -v " fails=0" | head -1)"
        return 1
    fi
    return 0
}

# swap OUTFILE IMAGE WHO [freeze options]: freeze (ending the original), restore, and expect a new
# process that makes progress. WHO is a process id or name; "" takes the pid from the last output line.
swap() {
    out=$1; img=$2; who=$3; shift 3
    before=$(last "$out")
    oldpid=$(field "$before" pid)
    num "$oldpid" || { why="no process id in the last status line: $before"; return 1; }
    [ -n "$who" ] || who=$oldpid
    "$THAW" freeze -k "$@" -o "$img" "$who" 2>> "$W/log" || { why="freeze failed (see $W/log)"; return 1; }
    if kill -0 "$oldpid" 2> /dev/null; then why="the original is still there after freeze -k"; return 1; fi
    [ -n "$AFTER_FREEZE" ] && eval "$AFTER_FREEZE"
    n1=$(lines "$out")
    "$THAW" restore "$img" >> "$W/log" 2>&1 < /dev/null &
    wait_lines "$out" $((n1 + 3)) 40 || { why="no output after the restore (see $W/log)"; return 1; }
    after=$(last "$out")
    newpid=$(field "$after" pid)
    if ! num "$newpid" || [ "$newpid" = "$oldpid" ]; then why="no new process: $after"; return 1; fi
    c1=$(counter "$before"); c2=$(counter "$after")
    num "$c1" && num "$c2" && [ "$c2" -gt "$c1" ] || { why="not making progress: $after"; return 1; }
    return 0
}

# cycle: swap, and no self-check may have failed
cycle() { swap "$@" && healthy "$1"; }

# The logger thread of v_full numbers its lines. The log must be there, start at 1 and count up by one:
# no gap, no repeat, nothing else in it.
log_is_continuous() {
    awk -F= '$1 != "seq" || $2 != prev + 1 { bad++ } { prev = $2 } END { exit (bad || NR < 4) ? 1 : 0 }' "$1" 2> /dev/null && return 0
    why="the log file $1 is missing or short, does not start at 1, or has a gap or a repeated line"
    return 1
}

# refused FILE WORDS WHAT: "thaw restore -d" must turn FILE down with exit status 1 and say WORDS, write no
# process id, and "thaw info" must turn it down as well.
refused() {
    [ -s "$1" ] || { why="$3 was not made, so nothing was tried"; return 1; }
    rm -f "$W/refused.pid"
    msg=$("$THAW" restore -d -p "$W/refused.pid" "$1" 2>&1 < /dev/null)
    rc=$?
    echo "$msg" >> "$W/log"
    [ $rc != 0 ] || { why="$3 was accepted"; return 1; }
    [ $rc = 1 ] || { why="$3 was turned down with exit status $rc, not 1"; return 1; }
    echo "$msg" | grep -q "$2" || { why="$3 was turned down, but not for its real fault: $msg"; return 1; }
    [ ! -e "$W/refused.pid" ] || { why="a restore of $3 failed and still named a process"; return 1; }
    if "$THAW" info "$1" > /dev/null 2>&1; then why="thaw info found nothing wrong with $3"; return 1; fi
    return 0
}

# How many processes of that name there are (pidin prints one line per thread).
processes() { pidin 2> /dev/null | awk -v n="$1" 'index($0, n) { print $1 }' | sort -u | grep -c .; }

t_full() {
    start full "$W" && cycle "$W/full.out" "$W/full.img" "" && log_is_continuous "$W/v_full.log"
    r=$?; finish "$W/full.out"; return $r
}

t_sync() { start sync && cycle "$W/sync.out" "$W/sync.img" ""; r=$?; finish "$W/sync.out"; return $r; }
t_fpu() { start fpu && cycle "$W/fpu.out" "$W/fpu.img" ""; r=$?; finish "$W/fpu.out"; return $r; }
t_cpp() { start cpp && cycle "$W/cpp.out" "$W/cpp.img" ""; r=$?; finish "$W/cpp.out"; return $r; }

t_signal() {
    start signal && cycle "$W/signal.out" "$W/signal.img" "" && {
        pid=$(field "$(last "$W/signal.out")" pid)
        kill -HUP "$pid"                # was ignored before the freeze and must still be
        n=$(lines "$W/signal.out")
        wait_lines "$W/signal.out" $((n + 2)) 20 || { why="died of a signal it had ignored"; false; }
    } && healthy "$W/signal.out"
    r=$?; finish "$W/signal.out"; return $r
}

# After the restore every worker that stayed climbs out of the recursion it was frozen in, and each of its 41
# stack frames checks the 64 words it holds: 13 workers, 533 frames. Then the control: the same once more,
# with one word of one frame changed on purpose after the restore. That must come out as exactly one failure.
t_heap() {
    echo "0123456789 a file that gets mapped" > "$W/heap.dat"
    start heap "$W/heap.dat" && cycle "$W/heap.out" "$W/heap.img" "" && {
        nthr=$(field "$(last "$W/heap.out")" threads)
        [ "$nthr" = 13 ] || { why="expected 13 worker threads after the restore, found $nthr"; false; }
    } && {
        wait_field "$W/heap.out" unwound 13 20 ||
            { why="not all 13 workers climbed out of the recursion they were frozen in: $(last "$W/heap.out")"; false; }
    } && {
        [ "$(field "$(last "$W/heap.out")" crossed)" = 533 ] ||
            { why="expected 533 stack frames from before the freeze to be checked after it: $(last "$W/heap.out")"; false; }
    } && healthy "$W/heap.out"
    r=$?; finish "$W/heap.out"
    [ $r = 0 ] || return $r
    start heap "$W/heap.dat" spoil && swap "$W/heap.out" "$W/heap-control.img" "" && {
        wait_field "$W/heap.out" unwound 13 20 || { why="the control run did not get as far as checking its stacks"; false; }
    } && {
        l=$(last "$W/heap.out")
        [ "$(field "$l" fails)" = 1 ] && echo "$l" | grep -q "stack 1," ||
            { why="the control failed: one changed word in one stack frame must show as one stack failure, but: $l"; false; }
    }
    r=$?; finish "$W/heap.out"; return $r
}

# The clocks of a restored process read what the clocks of this machine say, and what the program keeps for
# itself of the machine's timing is untouched. (Between two machines: scripts/test-migrate.sh.)
t_clock() {
    start clock && cycle "$W/clock.out" "$W/clock.img" "" || { finish "$W/clock.out"; return 1; }
    r=0
    : > "$W/clock2.out"
    "$BIN/v_clock" > "$W/clock2.out" 2>&1 < /dev/null &
    wait_lines "$W/clock2.out" 3 30 || { why="a second v_clock did not start"; r=1; }
    if [ $r = 0 ]; then
        apart=$( { last "$W/clock.out"; last "$W/clock2.out"; } | awk '
            { for (i = 1; i <= NF; i++) { if ($i ~ /^mono=[0-9.]+$/) { m[NR] = substr($i, 6); seen++ }
                                          if ($i ~ /^real=[0-9.]+$/) { w[NR] = substr($i, 6); seen++ } } }
            END { if (NR != 2 || seen != 4) { print "unknown"; exit }
                  a = m[1] - m[2]; if (a < 0) a = -a; b = w[1] - w[2]; if (b < 0) b = -b
                  v = (a < 0.6 && b < 0.6) ? "close" : sprintf("apart by %.2f s and %.2f s", a, b)
                  print v }')
        [ "$apart" = close ] || { why="the restored process and a fresh one read different clocks ($apart)"; r=1; }
    fi
    [ $r = 0 ] && { [ "$(field "$(last "$W/clock.out")" kept)" = 2 ] || { why="the program's own copies of the clock rate were changed: $(last "$W/clock.out")"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/clock.out" || r=1; }
    finish "$W/clock.out"; finish "$W/clock2.out"
    return $r
}

# The main thread is frozen inside read() on a pipe; after the restore the same read
# must deliver what arrives on the standard input of "thaw restore".
t_stdin() {
    : > "$W/stdin.out"
    : > "$W/stdin.hold"         # the writers of the two pipes stay for as long as this file exists
    (hold "$W/stdin.hold" | "$BIN/v_stdin" > "$W/stdin.out" 2>&1) &
    r=0
    wait_lines "$W/stdin.out" 3 30 || { why="v_stdin did not start"; r=1; }
    if [ $r = 0 ]; then
        oldpid=$(field "$(last "$W/stdin.out")" pid)
        "$THAW" freeze -k -o "$W/stdin.img" "$oldpid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    fi
    if [ $r = 0 ]; then
        n1=$(lines "$W/stdin.out")
        (sleep 3; echo "hello after the thaw"; hold "$W/stdin.hold") | "$THAW" restore "$W/stdin.img" >> "$W/log" 2>&1 &
        wait_lines "$W/stdin.out" $((n1 + 10)) 40
        grep -q 'input="hello after the thaw"' "$W/stdin.out" || { why="the blocked read did not get the new input"; r=1; }
    fi
    rm -f "$W/stdin.hold"
    finish "$W/stdin.out"
    return $r
}

# One image, two continuations. The program is frozen once, inside a read(); the image is restored twice,
# and each copy is given a different line to read. Both start from the same saved state and then differ.
t_branch() {
    : > "$W/branch.out"
    : > "$W/branch.hold"
    ( (echo ready; hold "$W/branch.hold") | "$BIN/v_stdin" 2>&1 | cat > "$W/branch.out") &
    r=0
    wait_lines "$W/branch.out" 3 30 || { why="v_stdin did not start"; r=1; }
    if [ $r = 0 ]; then
        oldpid=$(field "$(last "$W/branch.out")" pid)
        "$THAW" freeze -k -o "$W/branch.img" "$oldpid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    fi
    if [ $r = 0 ]; then
        sleep 1
        tick=$(field "$(last "$W/branch.out")" tick)
        for side in left right; do
            : > "$W/branch-$side.out"
            (sleep 2; echo "$side"; hold "$W/branch.hold") | "$THAW" restore "$W/branch.img" > "$W/branch-$side.out" 2>> "$W/log" &
        done
        wait_lines "$W/branch-left.out" 8 40 && wait_lines "$W/branch-right.out" 8 40 || { why="a copy did not carry on (see $W/log)"; r=1; }
        pl=$(field "$(last "$W/branch-left.out")" pid)
        pr=$(field "$(last "$W/branch-right.out")" pid)
        [ $r = 0 ] && { [ -n "$pl" ] && [ -n "$pr" ] && [ "$pl" != "$pr" ] && [ "$pl" != "$oldpid" ] && [ "$pr" != "$oldpid" ] ||
            { why="the copies are not two new processes ($oldpid -> $pl, $pr)"; r=1; }; }
        [ $r = 0 ] && { grep -q 'input="left"' "$W/branch-left.out" && grep -q 'input="right"' "$W/branch-right.out" ||
            { why="a copy did not get its own input"; r=1; }; }
        [ $r = 0 ] && { if grep -q 'input="right"' "$W/branch-left.out" || grep -q 'input="left"' "$W/branch-right.out"; then
            why="a copy got the input of the other"; r=1; fi; }
        for side in left right; do      # each starts where the original was: next tick, one line read so far
            first=$(grep "^v_stdin.* tick=" "$W/branch-$side.out" | head -1)
            tk=$(field "$first" tick)
            [ $r = 0 ] && { [ -n "$tk" ] && [ "$tk" -gt "$tick" ] && [ "$tk" -le $((tick + 2)) ] && [ "$(field "$first" lines)" = 1 ] ||
                { why="the $side copy did not start from the saved state (tick $tick): $first"; r=1; }; }
            [ $r = 0 ] && { healthy "$W/branch-$side.out" || r=1; }
        done
    fi
    rm -f "$W/branch.hold"
    finish "$W/branch-left.out"
    finish "$W/branch-right.out"
    return $r
}

# A program that was not written for any of this: the awk that is on the target. It has read 100 values,
# keeps a count of how many in a row were over the limit, and waits in read() for the next one. From one
# image of that moment come three futures, one per value it might read next, and each must be exactly what
# a complete run from the first value gives. Started fresh on the last value alone, awk says something else.
t_whatif() {
    command -v awk > /dev/null 2>&1 || { why="there is no awk on this machine"; return 1; }
    rule='{ run = ($1 > 80 ? run + 1 : 0); if (NR == 100) { print "READY", NR, run; fflush() } }
          END { print NR, run, (run >= 3 ? "ALARM" : "OK") }'
    awk 'BEGIN { for (i = 0; i < 98; i++) print 60; print 81; print 81 }' > "$W/whatif.in"
    : > "$W/whatif.out"
    : > "$W/whatif.hold"
    rm -f "$W/whatif.pid"
    ( (cat "$W/whatif.in"; hold "$W/whatif.hold") | sh -c 'echo $$ > "$0"; exec awk "$1"' "$W/whatif.pid" "$rule" 2>&1 |
        cat > "$W/whatif.out") &
    r=0; i=0
    while ! grep -q "^READY 100 2$" "$W/whatif.out" && [ $i -lt 100 ]; do i=$((i + 1)); sleep $TICK; done
    pid=$(cat "$W/whatif.pid" 2> /dev/null)
    grep -q "^READY 100 2$" "$W/whatif.out" && num "$pid" || { why="awk did not get as far as its 100th value"; r=1; }
    [ $r = 0 ] && { "$THAW" freeze -k -o "$W/whatif.img" "$pid" 2>> "$W/log" || { why="freeze failed (see $W/log)"; r=1; }; }
    rm -f "$W/whatif.hold"
    for next in 79 81 79; do
        [ $r = 0 ] || break
        got=$(echo $next | "$THAW" restore "$W/whatif.img" 2>> "$W/log")
        replay=$( (cat "$W/whatif.in"; echo $next) | awk "$rule" | tail -1)
        want="101 0 OK"; [ $next = 81 ] && want="101 3 ALARM"
        [ "$got" = "$want" ] && [ "$replay" = "$want" ] ||
            { why="continued with $next the image says \"$got\", a complete run says \"$replay\", expected \"$want\""; r=1; }
    done
    [ $r = 0 ] && { cold=$(echo 81 | awk "$rule"); [ "$cold" = "1 1 OK" ] || { why="the control is off: awk started on 81 alone says \"$cold\""; r=1; }; }
    num "$pid" && kill -9 "$pid" 2> /dev/null
    return $r
}

# Three generations: each restored process is frozen and restored again, found by name.
t_chain() {
    start full "$W" || return 1
    r=0
    cycle "$W/full.out" "$W/chain1.img" "" && cycle "$W/full.out" "$W/chain2.img" v_full &&
        cycle "$W/full.out" "$W/chain3.img" v_full && log_is_continuous "$W/v_full.log" || r=1
    finish "$W/full.out"
    return $r
}

# With -a the image holds the program text too: the restore works without the program file.
t_selfcontained() {
    start sync || return 1
    AFTER_FREEZE="mv '$BIN/v_sync' '$BIN/v_sync.away'"
    cycle "$W/sync.out" "$W/sync-a.img" "" -a
    r=$?
    AFTER_FREEZE=""
    [ -f "$BIN/v_sync.away" ] && mv "$BIN/v_sync.away" "$BIN/v_sync"
    finish "$W/sync.out"
    return $r
}

# Without -k the original is only paused for the capture and runs on.
t_keep() {
    start sync || return 1
    pid=$(field "$(last "$W/sync.out")" pid)
    r=0
    "$THAW" freeze -o "$W/keep.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    n=$(lines "$W/sync.out")
    [ $r = 0 ] && { wait_lines "$W/sync.out" $((n + 3)) 20 || { why="the original did not run on"; r=1; }; }
    [ $r = 0 ] && { [ "$(field "$(last "$W/sync.out")" pid)" = "$pid" ] || { why="pid changed"; r=1; }; }
    [ $r = 0 ] && { "$THAW" info "$W/keep.img" | grep -q "thread(s)" || { why="thaw info cannot read the image"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/sync.out" || r=1; }
    finish "$W/sync.out"
    return $r
}

# With -s the original stays suspended until "thaw resume".
t_suspend() {
    start full "$W" || return 1
    pid=$(field "$(last "$W/full.out")" pid)
    r=0
    "$THAW" freeze -s -o "$W/suspend.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    n=$(lines "$W/full.out")
    sleep 3
    [ $r = 0 ] && { [ "$(lines "$W/full.out")" = "$n" ] || { why="the suspended process kept printing"; r=1; }; }
    [ $r = 0 ] && { "$THAW" resume "$pid" 2>> "$W/log" || { why="resume failed"; r=1; }; }
    [ $r = 0 ] && { wait_lines "$W/full.out" $((n + 3)) 20 || { why="no output after resume"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/full.out" && log_is_continuous "$W/v_full.log" || r=1; }
    finish "$W/full.out"
    return $r
}

# A hand-over that fails. The image reaches the other side cut short, so no copy can be made; the suspended
# original is then told to carry on, and does: the same process, nothing lost and nothing done twice.
t_takeback() {
    start full "$W" || return 1
    pid=$(field "$(last "$W/full.out")" pid)
    r=0
    "$THAW" freeze -s -o "$W/takeback.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    n=$(lines "$W/full.out")
    rm -f "$W/takeback-cut.img"
    dd if="$W/takeback.img" of="$W/takeback-cut.img" bs=1024 count=48 2> /dev/null
    [ $r = 0 ] && { [ "$(size_of "$W/takeback-cut.img")" = 49152 ] && [ "$(size_of "$W/takeback.img")" -gt 49152 ] ||
        { why="the cut-off copy of the image was not made as intended"; r=1; }; }
    [ $r = 0 ] && { refused "$W/takeback-cut.img" "cut short" "a cut-off image" || r=1; }
    # The whole image, but the copy has nowhere to write its process id: it must not be started at all.
    if [ $r = 0 ]; then
        msg=$("$THAW" restore -d -p "$W/no-such-directory/pid" "$W/takeback.img" 2>&1 < /dev/null)
        rc=$?
        echo "$msg" >> "$W/log"
        [ $rc = 1 ] && echo "$msg" | grep -q "process id" ||
            { why="a copy that could not say which process it is: exit status $rc, $msg"; r=1; }
        sleep 1
        [ $r = 0 ] && { [ "$(processes v_full)" = 1 ] || { why="a copy was left behind although it could not be announced"; r=1; }; }
    fi
    [ $r = 0 ] && { [ "$(lines "$W/full.out")" = "$n" ] || { why="the suspended original ran before it was told to"; r=1; }; }
    [ $r = 0 ] && { "$THAW" resume "$pid" 2>> "$W/log" || { why="resume failed"; r=1; }; }
    [ $r = 0 ] && { wait_lines "$W/full.out" $((n + 3)) 20 || { why="the original did not carry on"; r=1; }; }
    [ $r = 0 ] && { [ "$(field "$(last "$W/full.out")" pid)" = "$pid" ] || { why="it is not the original that carries on"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/full.out" && log_is_continuous "$W/v_full.log" || r=1; }
    finish "$W/full.out"
    kill -9 "$pid" 2> /dev/null
    return $r
}

# The hand-over that cannot lose the process: suspend it, start the copy, and only then end the original.
# "restore -p" says when the copy runs, and under which process id.
t_handover() {
    start full "$W" || return 1
    pid=$(field "$(last "$W/full.out")" pid)
    r=0
    "$THAW" freeze -s -o "$W/handover.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    n=$(lines "$W/full.out")
    if [ $r = 0 ]; then
        rm -f "$W/handover.pid"
        "$THAW" restore -p "$W/handover.pid" "$W/handover.img" >> "$W/log" 2>&1 < /dev/null &
        i=0
        while [ ! -s "$W/handover.pid" ] && [ $i -lt 200 ]; do i=$((i + 1)); sleep $TICK; done
        copy=$(cat "$W/handover.pid" 2> /dev/null)
        [ -n "$copy" ] && kill -0 "$copy" 2> /dev/null || { why="restore -p did not name a running process (see $W/log)"; r=1; }
        [ $r = 0 ] && { wait_lines "$W/full.out" $((n + 3)) 40 || { why="no output from the copy (see $W/log)"; r=1; }; }
    fi
    [ $r = 0 ] && { kill -0 "$pid" 2> /dev/null || { why="the suspended original went away too early"; r=1; }; }
    [ $r = 0 ] && { "$THAW" resume -k "$pid" 2>> "$W/log" || { why="resume -k failed"; r=1; }; }
    if [ $r = 0 ] && kill -0 "$pid" 2> /dev/null; then why="the original is still there after resume -k"; r=1; fi
    newpid=$(field "$(last "$W/full.out")" pid)
    [ $r = 0 ] && { [ -n "$newpid" ] && [ "$newpid" != "$pid" ] || { why="no new process"; r=1; }; }
    [ $r = 0 ] && { [ "$newpid" = "$copy" ] || { why="restore -p wrote $copy, the program says it is $newpid"; r=1; }; }
    n=$(lines "$W/full.out")
    [ $r = 0 ] && { wait_lines "$W/full.out" $((n + 3)) 20 || { why="the copy stopped when the original was ended"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/full.out" && log_is_continuous "$W/v_full.log" || r=1; }
    finish "$W/full.out"
    kill -9 "$pid" 2> /dev/null
    return $r
}

# The image never touches a disk: "thaw freeze -o - | thaw restore -".
t_pipe() {
    start sync || return 1
    pid=$(field "$(last "$W/sync.out")" pid)
    n=$(lines "$W/sync.out")
    r=0
    "$THAW" freeze -k -o - "$pid" 2>> "$W/log" | "$THAW" restore -d -  >> "$W/log" 2>&1 ||
        { why="the pipeline failed (see $W/log)"; r=1; }
    [ $r = 0 ] && { wait_lines "$W/sync.out" $((n + 3)) 40 || { why="no output after the restore (see $W/log)"; r=1; }; }
    newpid=$(field "$(last "$W/sync.out")" pid)
    [ $r = 0 ] && { [ -n "$newpid" ] && [ "$newpid" != "$pid" ] || { why="no new process"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/sync.out" || r=1; }
    finish "$W/sync.out"
    return $r
}

# Ten generations in a row of two programs, then: nothing lost, nothing left behind.
t_stress() {
    start full "$W" || return 1
    : > "$W/sync.out"
    "$BIN/v_sync" > "$W/sync.out" 2>&1 < /dev/null &
    wait_lines "$W/sync.out" 3 30 || { why="v_sync did not start"; return 1; }
    r=0; gen=0
    while [ $gen -lt 10 ] && [ $r = 0 ]; do
        gen=$((gen + 1))
        cycle "$W/full.out" "$W/stress.img" "" && cycle "$W/sync.out" "$W/stress.img" "" || { r=1; why="generation $gen: $why"; }
    done
    [ $r = 0 ] && { log_is_continuous "$W/v_full.log" || r=1; }
    finish "$W/full.out"; finish "$W/sync.out"
    n=$(( $(processes v_full) + $(processes v_sync) ))
    [ $r = 0 ] && [ "$n" != 0 ] && { why="$n ended process(es) are still there"; r=1; }
    return $r
}

# What the operating system itself says about the process, before and after: pidin, which knows nothing of
# thaw, must list the same threads under the same numbers and names, the same channel and the same timer.
# (What changes by nature is left out: the process id, a thread's state at that instant, the time a timer has left.)
kernel_view() {     # PID
    pidin -p "$1" threads 2> /dev/null | awk -v p="$1" '$1 == p { print "thread", $2, $4 }'
    pidin -p "$1" channels 2> /dev/null | awk '$2 == "flags" { print "channel", $1, $2, $3 }'
    pidin -p "$1" timers 2> /dev/null | awk -v p="$1" '$1 != p && /[0-9]\/[0-9]/ {
        for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+\/[0-9]+$/) sub(/^[0-9]+/, "*", $i)
        $1 = $1; print "timer", $0 }'
}

t_objects() {
    start full "$W" || return 1
    pid=$(field "$(last "$W/full.out")" pid)
    kernel_view "$pid" > "$W/objects.before"
    r=0
    for kind in thread channel timer; do
        grep -q "^$kind " "$W/objects.before" || { why="pidin shows no $kind of v_full (or in a form this test does not know)"; r=1; }
    done
    [ $r = 0 ] && { [ "$(grep -c "^thread " "$W/objects.before")" = 5 ] || { why="expected the 5 threads of v_full in pidin"; r=1; }; }
    [ $r = 0 ] && { cycle "$W/full.out" "$W/objects.img" "" || r=1; }
    if [ $r = 0 ]; then
        newpid=$(field "$(last "$W/full.out")" pid)
        kernel_view "$newpid" > "$W/objects.after"
        cmp -s "$W/objects.before" "$W/objects.after" ||
            { why="pidin lists other threads, channels or timers after the restore (compare $W/objects.before and .after)"; r=1; }
    fi
    finish "$W/full.out"
    return $r
}

# A damaged image must be refused, for the right reason, before anything is made of it, and leave no
# process behind: cut short, not an image at all, the last eight bytes missing, and four copies of the
# full length with four bytes changed (in the header, in the tables, in the saved memory, in the checksum).
# A change in the saved memory is one that only the checksum can find.
t_badimage() {
    start sync || return 1
    pid=$(field "$(last "$W/sync.out")" pid)
    r=0
    "$THAW" freeze -o "$W/good.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    finish "$W/sync.out"
    size=$(size_of "$W/good.img")
    [ $r = 0 ] && { [ "$size" -gt 131072 ] || { why="the image to damage is missing or small ($size bytes)"; r=1; }; }
    [ $r = 0 ] && { "$THAW" info "$W/good.img" 2>> "$W/log" | grep -q "the image is whole" || { why="thaw info does not find the undamaged image whole"; r=1; }; }

    rm -f "$W"/bad-*.img
    dd if="$W/good.img" of="$W/bad-cut.img" bs=1024 count=60 2> /dev/null
    [ $r = 0 ] && { [ "$(size_of "$W/bad-cut.img")" = 61440 ] || { why="the cut-off copy was not made as intended"; r=1; }; }
    [ $r = 0 ] && { refused "$W/bad-cut.img" "cut short" "a cut-off image" || r=1; }

    echo "this is not an image" > "$W/bad-junk.img"
    [ $r = 0 ] && { refused "$W/bad-junk.img" "not a thaw image" "a file that is no image" || r=1; }

    head -c $((size - 8)) "$W/good.img" > "$W/bad-unsealed.img"
    [ $r = 0 ] && { [ "$(size_of "$W/bad-unsealed.img")" = $((size - 8)) ] || { why="the copy without its last 8 bytes was not made as intended"; r=1; }; }
    [ $r = 0 ] && { refused "$W/bad-unsealed.img" "cut short" "an image without its checksum" || r=1; }

    for spot in "300 checksum" "20000 damaged" "$((size - 6000)) checksum" "$((size - 5)) checksum"; do
        [ $r = 0 ] || break
        where=${spot% *}; words=${spot#* }
        cp "$W/good.img" "$W/bad-$where.img"
        printf 'tHaW' | dd of="$W/bad-$where.img" bs=1 seek=$where conv=notrunc 2> /dev/null
        [ "$(size_of "$W/bad-$where.img")" = "$size" ] && ! cmp -s "$W/good.img" "$W/bad-$where.img" ||
            { why="the copy with changed bytes at $where was not made as intended"; r=1; break; }
        refused "$W/bad-$where.img" "$words" "an image of the right length with 4 bytes changed at $where" || r=1
    done
    sleep 1
    [ $r = 0 ] && { [ "$(processes v_sync)" = 0 ] || { why="a process was left behind"; r=1; }; }
    return $r
}

# "freeze -n" ends with what would not come through, and its exit status says whether there is anything:
# 0 for v_clock, which has nothing Thaw cannot carry over; 3 for v_full, whose signal handlers are lost.
# Both programs must run on as the same processes.
t_dryrun() {
    start clock || return 1
    start full "$W" || { finish "$W/clock.out"; return 1; }
    pc=$(field "$(last "$W/clock.out")" pid); pf=$(field "$(last "$W/full.out")" pid)
    r=0
    "$THAW" freeze -n "$pc" > "$W/dryrun.clock" 2>> "$W/log"; rc=$?
    [ $rc = 0 ] || { why="freeze -n of v_clock exited with $rc, not 0"; r=1; }
    [ $r = 0 ] && { sed -n '/^not carried over/,$p' "$W/dryrun.clock" | grep -q "nothing that thaw can see" ||
        { why="freeze -n of v_clock did not say that nothing is lost"; r=1; }; }
    "$THAW" freeze -n "$pf" > "$W/dryrun.full" 2>> "$W/log"; rc=$?
    [ $r = 0 ] && { [ $rc = 3 ] || { why="freeze -n of v_full exited with $rc, not 3"; r=1; }; }
    [ $r = 0 ] && { sed -n '/^not carried over/,$p' "$W/dryrun.full" | grep -q "signal handlers" ||
        { why="freeze -n of v_full did not list its signal handlers as not carried over"; r=1; }; }
    for p in clock full; do
        n=$(lines "$W/$p.out")
        [ $r = 0 ] && { wait_lines "$W/$p.out" $((n + 2)) 20 || { why="v_$p did not run on after freeze -n"; r=1; }; }
    done
    [ $r = 0 ] && { [ "$(field "$(last "$W/clock.out")" pid)" = "$pc" ] && [ "$(field "$(last "$W/full.out")" pid)" = "$pf" ] ||
        { why="a process id changed"; r=1; }; }
    [ $r = 0 ] && { healthy "$W/clock.out" && healthy "$W/full.out" || r=1; }
    finish "$W/clock.out"; finish "$W/full.out"
    return $r
}

# "restore -n" builds the process and removes it before its first instruction. For a copy of v_clock at a
# path of its own: found restorable while the file is there; refused when the file is gone, and when another
# file is at its place; restorable again with the same file back. The trial copies must never run: the
# output file, which they would have reopened, gets lines from the original alone, and nothing is left.
t_check() {
    rm -f "$W/v_copy"; cp "$BIN/v_clock" "$W/v_copy" || { why="cannot copy v_clock"; return 1; }
    : > "$W/check.out"
    "$W/v_copy" > "$W/check.out" 2>&1 < /dev/null &
    wait_lines "$W/check.out" 3 30 || { why="the copy of v_clock did not start"; return 1; }
    pid=$(field "$(last "$W/check.out")" pid)
    r=0
    "$THAW" freeze -o "$W/check.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    if [ $r = 0 ]; then
        "$THAW" restore -n "$W/check.img" > "$W/check.said" 2>&1; rc=$?
        cat "$W/check.said" >> "$W/log"
        [ $rc = 0 ] && grep -q "can be restored here" "$W/check.said" || { why="restore -n of a restorable image: exit $rc"; r=1; }
    fi
    n=$(lines "$W/check.out")
    [ $r = 0 ] && { wait_lines "$W/check.out" $((n + 2)) 20 || { why="the original did not run on"; r=1; }; }
    [ $r = 0 ] && { [ "$(processes v_copy)" = 1 ] || { why="restore -n left a process (or the original is gone)"; r=1; }; }
    kill -9 "$pid" 2> /dev/null; sleep 1
    if [ $r = 0 ]; then
        rm -f "$W/v_copy"
        "$THAW" restore -n "$W/check.img" > "$W/check.said" 2>&1; rc=$?
        cat "$W/check.said" >> "$W/log"
        [ $rc = 1 ] && grep -q "v_copy: No such file or directory" "$W/check.said" || { why="restore -n without the program's file: exit $rc"; r=1; }
    fi
    if [ $r = 0 ]; then
        cp "$BIN/v_heap" "$W/v_copy"
        "$THAW" restore -n "$W/check.img" > "$W/check.said" 2>&1; rc=$?
        cat "$W/check.said" >> "$W/log"
        [ $rc = 1 ] && grep -q "is not the file the process was using" "$W/check.said" || { why="restore -n with another file in its place: exit $rc"; r=1; }
    fi
    if [ $r = 0 ]; then
        rm -f "$W/v_copy"; cp "$BIN/v_clock" "$W/v_copy"
        "$THAW" restore -n "$W/check.img" > "$W/check.said" 2>&1; rc=$?
        cat "$W/check.said" >> "$W/log"
        [ $rc = 0 ] || { why="restore -n with the same file back: exit $rc"; r=1; }
    fi
    [ $r = 0 ] && { [ "$(grep "^v_clock " "$W/check.out" | grep -vc " pid=$pid ")" = 0 ] || { why="a trial copy ran and wrote to the output"; r=1; }; }
    [ $r = 0 ] && { [ "$(processes v_copy)" = 0 ] || { why="a process was left behind"; r=1; }; }
    rm -f "$W/v_copy"
    return $r
}

# examples/bench.sh with a short log: one moment of demo/replay, continued three times, each result the
# same as that of a complete run with the same next value. (The times it prints are not checked.)
t_bench() {
    [ -f "$BIN/bench.sh" ] && [ -x "$BIN/replay" ] || { why="bench.sh and replay are needed next to thaw"; return 1; }
    TMPDIR=$W sh "$BIN/bench.sh" "$BIN" 20000 > "$W/bench.out" 2>&1; rc=$?
    cat "$W/bench.out" >> "$W/log"
    [ $rc = 0 ] && grep -q "all three the same as the complete runs" "$W/bench.out" || { why="bench.sh exited with $rc (see $W/log)"; return 1; }
    return 0
}

for t in $TESTS; do
    why=""
    echo "=== $t" >> "$W/log"
    if t_$t; then
        echo "PASS  $t"
        passed=$((passed + 1))
    else
        echo "FAIL  $t: $why"
        failed="$failed $t"
    fi
done
echo
if [ -z "$failed" ]; then
    echo "all $passed tests passed"
    exit 0
fi
echo "$passed passed, failed:$failed (details in $W/log)"
exit 1
