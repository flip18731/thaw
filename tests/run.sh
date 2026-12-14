#!/bin/sh
# Thaw regression tests. Runs on the QNX target, next to the binaries.
#
#   run.sh [BINDIR [WORKDIR [TEST...]]]
#
# Every test program checks its own invariants and prints status lines of
# the form "v_name pid=N counter=N ... fails=N". A test freezes the program,
# ends it, restores it from the image and expects: a new process id, the
# first counter still growing, and fails=0 on every line ever printed.

BIN=${1:-$(dirname "$0")}
W=${2:-/tmp/thaw-tests}
[ $# -ge 2 ] && shift 2 || shift $#
TESTS=${*:-"full sync signal fpu cpp heap stdin chain selfcontained keep suspend handover pipe badimage stress"}
THAW=$BIN/thaw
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

healthy() {         # OUTFILE: no line ever reported a failed self-check
    if grep "^v_.* fails=" "$1" | grep -qv " fails=0"; then
        why="self-check failed: $(grep "^v_.* fails=" "$1" | grep -v " fails=0" | head -1)"
        return 1
    fi
    return 0
}

# cycle OUTFILE IMAGE WHO [freeze options]: freeze (ending the original), restore, check.
# WHO is a process id or name; "" takes the pid from the last output line.
cycle() {
    out=$1; img=$2; who=$3; shift 3
    before=$(last "$out")
    oldpid=$(field "$before" pid)
    [ -n "$who" ] || who=$oldpid
    "$THAW" freeze -k "$@" -o "$img" "$who" 2>> "$W/log" || { why="freeze failed (see $W/log)"; return 1; }
    if kill -0 "$oldpid" 2> /dev/null; then why="the original is still there after freeze -k"; return 1; fi
    [ -n "$AFTER_FREEZE" ] && eval "$AFTER_FREEZE"
    n1=$(lines "$out")
    "$THAW" restore "$img" >> "$W/log" 2>&1 < /dev/null &
    wait_lines "$out" $((n1 + 3)) 40 || { why="no output after the restore (see $W/log)"; return 1; }
    after=$(last "$out")
    newpid=$(field "$after" pid)
    if [ -z "$newpid" ] || [ "$newpid" = "$oldpid" ]; then why="no new process: $after"; return 1; fi
    if [ "$(counter "$after")" -le "$(counter "$before")" ]; then why="not making progress: $after"; return 1; fi
    healthy "$out"
}

log_is_continuous() {   # the logger thread of v_full numbers its lines: no gap, no repeat
    awk -F= 'NR > 1 && $2 != prev + 1 { bad++ } { prev = $2 } END { exit bad ? 1 : 0 }' "$1" && return 0
    why="the log file has a gap or a repeated line"
    return 1
}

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

t_heap() {
    echo "0123456789 a file that gets mapped" > "$W/heap.dat"
    start heap "$W/heap.dat" && cycle "$W/heap.out" "$W/heap.img" "" && {
        nthr=$(field "$(last "$W/heap.out")" threads)
        [ "$nthr" = 13 ] || { why="expected 13 worker threads after the restore, found $nthr"; false; }
    }
    r=$?; finish "$W/heap.out"; return $r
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

# The hand-over that cannot lose the process: suspend it, start the copy, and only then end the original.
t_handover() {
    start full "$W" || return 1
    pid=$(field "$(last "$W/full.out")" pid)
    r=0
    "$THAW" freeze -s -o "$W/handover.img" "$pid" 2>> "$W/log" || { why="freeze failed"; r=1; }
    n=$(lines "$W/full.out")
    if [ $r = 0 ]; then
        "$THAW" restore "$W/handover.img" >> "$W/log" 2>&1 < /dev/null &
        wait_lines "$W/full.out" $((n + 3)) 40 || { why="no output from the copy (see $W/log)"; r=1; }
    fi
    [ $r = 0 ] && { kill -0 "$pid" 2> /dev/null || { why="the suspended original went away too early"; r=1; }; }
    [ $r = 0 ] && { "$THAW" resume -k "$pid" 2>> "$W/log" || { why="resume -k failed"; r=1; }; }
    if [ $r = 0 ] && kill -0 "$pid" 2> /dev/null; then why="the original is still there after resume -k"; r=1; fi
    newpid=$(field "$(last "$W/full.out")" pid)
    [ $r = 0 ] && { [ -n "$newpid" ] && [ "$newpid" != "$pid" ] || { why="no new process"; r=1; }; }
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
    n=$(pidin 2> /dev/null | grep -E -c "v_full|v_sync")
    [ $r = 0 ] && [ "$n" != 0 ] && { why="$n thread(s) of ended processes are still there"; r=1; }
    return $r
}

# A damaged image must be refused cleanly and leave no process behind.
t_badimage() {
    start sync || return 1
    pid=$(field "$(last "$W/sync.out")" pid)
    "$THAW" freeze -o "$W/good.img" "$pid" 2>> "$W/log"
    finish "$W/sync.out"
    dd if="$W/good.img" of="$W/bad.img" bs=1024 count=60 2> /dev/null
    r=0
    if "$THAW" restore "$W/bad.img" >> "$W/log" 2>&1 < /dev/null; then why="a cut-off image was accepted"; r=1; fi
    echo "this is not an image" > "$W/junk.img"
    if "$THAW" restore "$W/junk.img" >> "$W/log" 2>&1 < /dev/null; then why="a junk file was accepted"; r=1; fi
    sleep 1
    if pidin 2> /dev/null | grep -q "v_sync"; then why="a process was left behind"; r=1; fi
    return $r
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
