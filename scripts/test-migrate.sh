#!/bin/sh
# Move running test programs from one QNX machine to another and check that
# they carry on. Needs two targets (see scripts/demo.sh for how they are named).
#
#   scripts/test-migrate.sh [PROGRAM...]
#       default: v_sync v_fpu v_cpp v_signal v_clock v_heap tripmeter handover clockrate check
#
# For every program: start it on the first machine, freeze it there, stream
# the image through this host into "thaw restore -d -" on the second machine,
# and expect that restore to say the copy runs, the program's counters to go
# on from where they were under a new process id, every self-check to pass
# and the original to be gone. On top of that:
#
#   v_clock    must read the same clocks afterwards as a program started on
#              the second machine, and again after it has been sent back to
#              the first: a process that has been thawed once is laid out
#              differently in memory, and the two machines' cycle counters
#              run at different rates. What the program keeps of that rate
#              for itself must come through unchanged.
#   v_heap     all 13 workers must climb out of the recursion they were frozen
#              in on the other machine, each of the 533 stack frames checking
#              the words it holds.
#   tripmeter  must notice that it was moved, and says how long it stood still.
#
# Two entries are not programs:
#
#   handover   the move that cannot lose the process: the original is left
#              suspended and is ended only when the copy runs. Three times
#              with v_sync: the image is cut off on the way (no copy, and the
#              original carries on as the same process); it arrives whole; and
#              it arrives whole but the answer gets lost on the way back (then
#              nothing may be decided by guessing: the original stays
#              suspended beside the running copy until someone has looked).
#   clockrate  what happens to a number in the program's own memory that
#              equals the machine's cycle-counter rate: left alone by default,
#              changed by "restore -c"; and a program whose C library cannot
#              be located is refused without -c and carries on where it was.
#   check      "thaw restore -n" on the second machine, with images taken on
#              the first while the originals run on: a program started from
#              a file that only the first machine has must be refused for
#              that file, one it can run must be found restorable, with the
#              clock correction done as a restore would do it. No trial copy
#              may run or be left, and the originals carry on untouched.
#
# A check that gets no answer fails: a machine that cannot be asked, a status
# line without the number that is wanted, a clock that was not printed.
cd "$(dirname "$0")/.." || exit 1
. scripts/env.sh
ARCH=${ARCH:-x86_64}
PORT_A=$THAW_PORT
PORT_B=${THAW_PORT_B:-2233}
D=$THAW_DIR
W=/tmp/thaw-migrate
L=build/migrate-logs                # what "thaw freeze" said on its way, kept on this host
PROGRAMS=${*:-"v_sync v_fpu v_cpp v_signal v_clock v_heap tripmeter handover clockrate check"}

make ARCH=$ARCH > /dev/null || exit 1
mkdir -p $L
for p in $PORT_A $PORT_B; do
    tssh $p "rm -rf $W && mkdir -p $W && echo '0123456789 a file that v_heap maps' > $W/heap.dat" || exit 1
    tpush $p build/$ARCH/* || exit 1
done

num() { case "$1" in ''|*[!0-9]*) return 1 ;; esac; return 0; }     # a number, and not nothing
now() { t=$(date +%s.%N 2> /dev/null | cut -c1-14); case "$t" in ''|*N*) t=$(date +%s) ;; esac; echo "$t"; }
since() { awk -v a="$1" -v b="$(now)" 'BEGIN { printf "%.1f", b - a }'; }

# count PORT COMMAND: a number from that machine, or "?" when none came back.
# A question that was not answered is not the answer "none".
count() { n=$(tssh "$1" "$2" 2> /dev/null | tr -d ' \r\n'); if num "$n"; then echo "$n"; else echo "?"; fi; }
threads_of() { count "$1" "pidin -p $2 2> /dev/null | grep -c $3"; }                 # PORT PID NAME: 0 when that process is gone
named() { count "$1" "pidin 2> /dev/null | grep -c $2"; }                            # PORT NAME: 0 when no such process runs there
failures_in() { count "$1" "tr -d '\\000' < $2 | grep -c 'fails=[1-9]'"; }          # PORT FILE: status lines with a failed self-check
# A file that a moved program writes starts with a hole on the new machine, at the position the program had reached.
last_line() { tssh "$1" "tail -1 $2 2> /dev/null | tr -d '\\000'"; }                 # PORT FILE

pid_of() { echo "$1" | sed -n 's/.*pid=\([0-9]*\).*/\1/p'; }
value() { echo "$1" | sed -n "s/.* $2=\([0-9.]*\).*/\1/p"; }                        # LINE KEY
# The first number on a status line: "name pid=N counter=N ..." or "tripmeter host=X pid=N ticks=N ..."
first_counter() { echo "$1" | awk '{ for (i = 2; i <= NF; i++) if ($i !~ /^(pid|host)=/) { split($i, a, "="); print a[2]; exit } }'; }

# launch PORT PROGRAM OUTFILE [ARGUMENT]: start it there and give it time: until its first status line
# (the large one takes a moment), then three seconds more.
launch() {
    tssh $1 "cd $W && ($D/$2 $4 > $3 2>&1 < /dev/null &) ; i=0
        while [ \$i -lt 40 ] && ! grep -q pid= $3 2> /dev/null; do i=\$((i + 1)); sleep 0.5; done; sleep 3" > /dev/null
}

# send FROM TO WHO LOG [FREEZE-OPTIONS [RESTORE-OPTIONS]]: freeze WHO on FROM, ending it, and continue it on TO.
# The exit status is the one "thaw restore -d" gave. Sets $took (seconds for all of it, ssh included) and
# $held (milliseconds the process was stopped for the capture, as thaw freeze reports them).
send() {
    t0=$(now)
    tssh $1 "$D/thaw freeze -k $5 -o - $3" 2> $L/freeze.err | tssh $2 "cd $W && $D/thaw restore -d $6 - 2> $4"
    rc=$?
    took=$(since $t0)
    held=$(sed -n 's/.*held for \([0-9.]*\) ms.*/\1/p' $L/freeze.err | tail -1)
    return $rc
}

# hand_over FROM TO PID LOG [RESTORE-OPTIONS [FILTER [AFTERWARDS]]]: the move with the original left suspended.
# FILTER stands between the network and "thaw restore"; AFTERWARDS runs on TO after the restore and can
# make its answer get lost. This is the form the README gives, and it acts on the answer alone:
#   0  the restore said that the copy runs: the original is ended
#   1  the restore said that no process was made: the original is told to carry on
#   2  anything else: nothing is done, the original stays suspended
hand_over() {
    tssh $1 "$D/thaw freeze -s -o - $3" 2> $L/freeze.err |
        tssh $2 "cd $W && rm -f $W/copy.pid && ${6:-cat} | $D/thaw restore -d -p $W/copy.pid $5 - 2>> $4${7:+; $7}"
    case $? in
    0) tssh $1 "$D/thaw resume -k $3" > /dev/null 2>&1; return 0 ;;
    1) tssh $1 "$D/thaw resume $3" > /dev/null 2>&1; return 1 ;;
    *) return 2 ;;
    esac
}

# clocks PORT OUTFILE: does the moved v_clock (its output is OUTFILE) read the clocks of the machine it is on?
# A v_clock started there is asked at the same moment; both print four times a second. Sets $apart and
# $native_rate.
#
# corrected PORT LOG OLD-RATE: where the machines' rates differ, "thaw restore -v" must have said that it
# updated two variables of the C library: the one the library exports, found in its symbol table, and the
# runtime linker's private copy, found because the linker's code addresses it. Not more, and not fewer.
corrected() {
    [ "$3" = "$native_rate" ] && return 0
    tssh $1 "grep -q '): 2 variable(s) of the C library' $2"
}
clocks() {
    pair=$(tssh $1 "($D/v_clock > $W/native.out 2>&1 < /dev/null &) ; sleep 2; tail -1 $2 | tr -d '\\000'; tail -1 $W/native.out")
    np=$(echo "$pair" | sed -n '2s/.*pid=\([0-9]*\).*/\1/p')
    native_rate=$(value "$(echo "$pair" | sed -n 2p)" own)         # that machine's cycle-counter rate
    num "$np" && tssh $1 "kill -9 $np" 2> /dev/null
    apart=$(echo "$pair" | awk '
        { for (i = 1; i <= NF; i++) { if ($i ~ /^mono=[0-9]+\.[0-9]+$/) { m[NR] = substr($i, 6); seen++ }
                                      if ($i ~ /^real=[0-9]+\.[0-9]+$/) { w[NR] = substr($i, 6); seen++ } } }
        END { if (NR != 2 || seen != 4) { print "the two programs could not be asked"; exit }
              a = m[1] - m[2]; if (a < 0) a = -a
              b = w[1] - w[2]; if (b < 0) b = -b
              lead = (a < 0.5 && b < 0.5) ? "within" : "apart:"
              printf "%s %.2f s on the monotonic clock and %.2f s on the wall clock\n", lead, a, b }')
    case "$apart" in within*) return 0 ;; esac
    return 1
}

# rate_of PORT: the rate of that machine's cycle counter, as a program started there finds it
rate_of() {
    l=$(tssh $1 "($D/v_clock > $W/rate.out 2>&1 < /dev/null &) ; sleep 2; tail -1 $W/rate.out")
    p=$(pid_of "$l")
    num "$p" && tssh $1 "kill -9 $p" 2> /dev/null
    value "$l" own
}

# The same time of day on both machines, so that the seconds tripmeter counts while it is away mean something.
same_time() {
    t=$(date +%s.%N 2> /dev/null | cut -c1-14)
    case "$t" in ''|*N*) t=$(date +%s) ;; esac
    for p in $PORT_A $PORT_B; do tssh $p "date -u -s @$t > /dev/null 2>&1" & done
    wait
}

end_on() {          # PORT PID...: end what is left of these processes on that machine (and only there)
    port=$1; shift
    for p in "$@"; do
        num "$p" && tssh $port "kill -9 $p" 2> /dev/null
    done
    return 0
}

move_program() {
    prog=$1
    out=$W/$prog.out
    args=""; [ "$prog" = v_heap ] && args=$W/heap.dat
    [ "$prog" = tripmeter ] && same_time
    launch $PORT_A $prog $out $args
    before=$(last_line $PORT_A $out)
    p1=$(pid_of "$before"); c1=$(first_counter "$before"); p2=""; p3=""; after=""
    num "$p1" && num "$c1" || { echo "FAIL  $prog: it did not start on the first machine: $before"; return 1; }
    why=""; extra=""; ropt=""
    [ "$prog" = v_clock ] && ropt=-v
    send $PORT_A $PORT_B $p1 $W/$prog.log "" $ropt || why="the restore on the second machine did not say that the copy runs (exit status $rc)"
    stopped=$held; whole=$took
    sleep 5
    after=$(last_line $PORT_B $out)
    p2=$(pid_of "$after"); c2=$(first_counter "$after")
    [ -z "$why" ] && { num "$p2" && num "$c2" && [ "$p2" != "$p1" ] && [ "$c2" -gt "$c1" ] || why="no copy carried on"; }
    [ -z "$why" ] && { [ "$(failures_in $PORT_B $out)" = 0 ] || why="a self-check failed after the move, or the output could not be read"; }
    [ -z "$why" ] && { [ "$(threads_of $PORT_A $p1 $prog)" = 0 ] || why="the original is still there, or the first machine could not be asked"; }
    case "$prog" in
    tripmeter)
        [ -z "$why" ] && { [ "$(value "$after" moves)" = 1 ] || why="it did not notice that it was moved"; }
        extra="; by its own clock it stood still for $(value "$after" gap) s"
        ;;
    v_heap)
        i=0
        while [ -z "$why" ] && [ $i -lt 10 ] && [ "$(value "$(last_line $PORT_B $out)" unwound)" != 13 ]; do i=$((i + 1)); sleep 1; done
        after=$(last_line $PORT_B $out)
        [ -z "$why" ] && { [ "$(value "$after" unwound)" = 13 ] && [ "$(value "$after" crossed)" = 533 ] && [ "$(value "$after" threads)" = 13 ] ||
            why="not every one of the 533 stack frames from before the move was checked after it"; }
        [ -z "$why" ] && { [ "$(failures_in $PORT_B $out)" = 0 ] || why="a stack, lock or pattern check failed after the move"; }
        extra="; all 13 workers climbed out of the recursion they were frozen in, 533 stack frames checked"
        ;;
    v_clock)
        there=""
        if [ -z "$why" ]; then
            clocks $PORT_B $out || why="its clocks are off on the second machine ($apart)"
            there=$apart
        fi
        [ -z "$why" ] && { [ "$(value "$(last_line $PORT_B $out)" kept)" = 2 ] || why="the move changed what the program keeps of the clock rate for itself"; }
        [ -z "$why" ] && { corrected $PORT_B $W/$prog.log "$(value "$before" own)" ||
            why="the restore did not report the two variables of the C library it should have updated, and only those"; }
        if [ -z "$why" ]; then
            rate_b=$native_rate
            send $PORT_B $PORT_A $p2 $W/$prog.back.log "" -v || why="sent back, the restore did not say that the copy runs (exit status $rc)"
            sleep 3
            p3=$(pid_of "$(last_line $PORT_A $out)")
            [ -z "$why" ] && { num "$p3" && [ "$p3" != "$p1" ] || why="it did not carry on when sent back"; }
            [ -z "$why" ] && { clocks $PORT_A $out || why="sent back, its clocks are off on the first machine ($apart)"; }
            [ -z "$why" ] && { [ "$(value "$(last_line $PORT_A $out)" kept)" = 2 ] || why="sending it back changed what the program keeps of the clock rate"; }
            [ -z "$why" ] && { corrected $PORT_A $W/$prog.back.log "$rate_b" ||
                why="sent back, the restore did not report the two variables of the C library it should have updated"; }
            [ -z "$why" ] && { [ "$(failures_in $PORT_A $out)" = 0 ] || why="sent back, a self-check failed"; }
            extra="; its clocks agree with the second machine's ($there) and, sent back, with the first's ($apart); what it keeps of the clock rate for itself was left alone"
        fi
        ;;
    esac
    if [ -z "$why" ]; then
        echo "PASS  $prog: pid $p1 on the first machine, counter $c1 -> pid $p2 on the second, counter $c2$extra [stopped for ${stopped:-?} ms to be read; $whole s for the whole move, ssh included]"
        r=0
    else
        echo "FAIL  $prog: $why"
        echo "      before: $before"
        echo "      after:  $after"
        sed 's/^/      freeze:  /' $L/freeze.err
        tssh $PORT_B "cat $W/$prog.log" 2> /dev/null | sed 's/^/      restore: /'
        [ -n "$p3" ] && tssh $PORT_A "cat $W/$prog.back.log" 2> /dev/null | sed 's/^/      back:    /'
        r=1
    fi
    end_on $PORT_A "$p1" "$p3"
    end_on $PORT_B "$p2"
    return $r
}

handover() {
    out=$W/handover.out
    launch $PORT_A v_sync $out
    before=$(last_line $PORT_A $out)
    p1=$(pid_of "$before"); c1=$(first_counter "$before"); p2=""; p4=""; p5=""
    num "$p1" && num "$c1" || { echo "FAIL  handover: v_sync did not start"; return 1; }
    r=""

    # 1. The image is cut off on the way: no copy can be made.
    hand_over $PORT_A $PORT_B $p1 $W/handover.log "" "{ head -c 49152; cat > /dev/null; }"
    rc=$?
    [ $rc = 1 ] || r="a cut-off image: the move answered $rc, not 1 (no process was made)"
    sleep 3
    kept=$(last_line $PORT_A $out)
    c2=$(first_counter "$kept")
    [ -z "$r" ] && { [ "$(pid_of "$kept")" = "$p1" ] && num "$c2" && [ "$c2" -gt "$c1" ] || r="the original did not carry on after the failed move"; }
    [ -z "$r" ] && { [ "$(named $PORT_B v_sync)" = 0 ] || r="a copy runs although the image was cut off, or the second machine could not be asked"; }

    # 2. It arrives whole.
    if [ -z "$r" ]; then
        hand_over $PORT_A $PORT_B $p1 $W/handover.log
        rc=$?
        [ $rc = 0 ] || r="the whole image: the move answered $rc, not 0 (the copy runs)"
        sleep 4
        after=$(last_line $PORT_B $out)
        p2=$(pid_of "$after"); c3=$(first_counter "$after")
        said=$(tssh $PORT_B "cat $W/copy.pid 2> /dev/null")
        [ -z "$r" ] && { num "$p2" && [ "$p2" != "$p1" ] && num "$c3" && [ "$c3" -gt "$c2" ] || r="no copy carried on: $after"; }
        [ -z "$r" ] && { [ "$said" = "$p2" ] || r="restore -p named process \"$said\", the program says it is $p2"; }
        [ -z "$r" ] && { [ "$(threads_of $PORT_A $p1 v_sync)" = 0 ] || r="the original is still there after the copy took over"; }
        [ -z "$r" ] && { [ "$(failures_in $PORT_B $out)" = 0 ] && [ "$(failures_in $PORT_A $out)" = 0 ] || r="a self-check failed"; }
    fi
    end_on $PORT_A "$p1"
    end_on $PORT_B "$p2"

    # 3. It arrives whole and the copy runs, but the answer does not come back.
    if [ -z "$r" ]; then
        out=$W/handover2.out
        launch $PORT_A v_sync $out
        before=$(last_line $PORT_A $out)
        p4=$(pid_of "$before"); c4=$(first_counter "$before")
        num "$p4" && num "$c4" || r="v_sync did not start a second time"
    fi
    if [ -z "$r" ]; then
        hand_over $PORT_A $PORT_B $p4 $W/handover.log "" "" "exit 255"
        rc=$?
        [ $rc = 2 ] || r="with the answer lost, the move was taken for decided (answer $rc)"
        s1=$(last_line $PORT_A $out); sleep 3; s2=$(last_line $PORT_A $out)
        still=$(threads_of $PORT_A $p4 v_sync)
        [ -z "$r" ] && { [ -n "$s1" ] && [ "$s1" = "$s2" ] && num "$still" && [ "$still" != 0 ] ||
            r="with the answer lost, the original did not stay suspended"; }
        p5=$(tssh $PORT_B "cat $W/copy.pid 2> /dev/null")
        b1=$(first_counter "$(last_line $PORT_B $out)"); sleep 2; b2=$(first_counter "$(last_line $PORT_B $out)")
        [ -z "$r" ] && { num "$p5" && num "$b1" && num "$b2" && [ "$b2" -gt "$b1" ] || r="with the answer lost, no copy runs on the second machine"; }
        # What an operator does then: look. A copy runs, and "restore -p" has named it. So the original is ended.
        if [ -z "$r" ]; then
            tssh $PORT_A "$D/thaw resume -k $p4" > /dev/null 2>&1
            [ "$(threads_of $PORT_A $p4 v_sync)" = 0 ] || r="the original could not be ended once the copy had been found"
        fi
        sleep 2
        b3=$(first_counter "$(last_line $PORT_B $out)")
        [ -z "$r" ] && { num "$b3" && [ "$b3" -gt "$b2" ] && [ "$(pid_of "$(last_line $PORT_B $out)")" = "$p5" ] || r="the copy stopped when the original was ended"; }
        [ -z "$r" ] && { [ "$(failures_in $PORT_B $out)" = 0 ] || r="a self-check failed"; }
    fi
    end_on $PORT_A "$p4"
    end_on $PORT_B "$p5"
    if [ -z "$r" ]; then
        echo "PASS  handover: a cut-off image made no copy and the original (pid $p1) carried on; sent whole, it continues as pid $p2, and only then was the original ended; with the answer lost on the way back, the original (pid $p4) stayed suspended beside the running copy (pid $p5) until that had been looked at"
        return 0
    fi
    echo "FAIL  handover: $r"
    tssh $PORT_B "cat $W/handover.log" 2> /dev/null | sed 's/^/      /'
    return 1
}

clockrate() {
    ra=$(rate_of $PORT_A); rb=$(rate_of $PORT_B)
    num "$ra" && num "$rb" || { echo "FAIL  clockrate: the machines' cycle-counter rates could not be read (\"$ra\", \"$rb\")"; return 1; }
    if [ "$ra" = "$rb" ]; then
        echo "SKIP  clockrate: both machines count $ra cycles per second, so there is nothing to correct between them"
        return 0
    fi
    r=""; p1=""; p2=""; p3=""; p4=""; p5=""

    # 1. restore -c changes every word that holds the old rate: the program's own two as well.
    out=$W/rate-c.out
    launch $PORT_A v_clock $out
    l=$(last_line $PORT_A $out)
    p1=$(pid_of "$l")
    num "$p1" && [ "$(value "$l" own)" = "$ra" ] && [ "$(value "$l" kept)" = 2 ] || r="v_clock did not start as expected: $l"
    if [ -z "$r" ]; then
        send $PORT_A $PORT_B $p1 $W/rate-c.log "" -c || r="restore -c did not say that the copy runs (exit status $rc)"
        sleep 3
        l=$(last_line $PORT_B $out)
        p2=$(pid_of "$l")
        [ -z "$r" ] && { num "$p2" && [ "$(value "$l" kept)" = 0 ] && [ "$(value "$l" own)" = "$rb" ] ||
            r="after restore -c the program's own copies should hold the second machine's rate $rb: $l"; }
        [ -z "$r" ] && { clocks $PORT_B $out || r="after restore -c its clocks are off ($apart)"; }
        [ -z "$r" ] && { tssh $PORT_B "grep -q 'now hold' $W/rate-c.log" || r="restore -c did not report that it changed words of the program"; }
    fi

    # 2. A program whose C library cannot be located: it was restored from a self-contained image, so
    #    its memory no longer says which file it came from. Sent on without -c, it is refused, and stays.
    if [ -z "$r" ]; then
        out=$W/rate-a.out
        launch $PORT_A v_clock $out
        p3=$(pid_of "$(last_line $PORT_A $out)")
        num "$p3" || r="a second v_clock did not start"
    fi
    if [ -z "$r" ]; then
        send $PORT_A $PORT_B $p3 $W/rate-a.log -a || r="the self-contained image was not accepted (exit status $rc)"
        sleep 3
        l=$(last_line $PORT_B $out)
        p4=$(pid_of "$l"); c4=$(first_counter "$l")
        [ -z "$r" ] && { num "$p4" && num "$c4" && [ "$(value "$l" kept)" = 2 ] || r="the self-contained move went wrong: $l"; }
        [ -z "$r" ] && { clocks $PORT_B $out || r="after the self-contained move its clocks are off ($apart)"; }
    fi
    if [ -z "$r" ]; then
        hand_over $PORT_B $PORT_A $p4 $W/rate-back.log
        rc=$?
        [ $rc = 1 ] || r="sent back without -c it should be refused with answer 1, but the answer was $rc"
        [ -z "$r" ] && { tssh $PORT_A "grep -q 'where the C library' $W/rate-back.log" || r="the refusal did not give its reason"; }
        sleep 3
        l=$(last_line $PORT_B $out)
        c5=$(first_counter "$l")
        [ -z "$r" ] && { [ "$(pid_of "$l")" = "$p4" ] && num "$c5" && [ "$c5" -gt "$c4" ] || r="after the refusal the original did not carry on: $l"; }
        [ -z "$r" ] && { [ "$(named $PORT_A v_clock)" = 0 ] || r="the refused restore left a process behind"; }
    fi

    # 3. With -c it goes across, and its clocks are right.
    if [ -z "$r" ]; then
        hand_over $PORT_B $PORT_A $p4 $W/rate-back.log -c
        rc=$?
        [ $rc = 0 ] || r="sent back with -c, the move answered $rc, not 0"
        sleep 3
        l=$(last_line $PORT_A $out)
        p5=$(pid_of "$l")
        [ -z "$r" ] && { num "$p5" && [ "$p5" != "$p3" ] || r="sent back with -c it did not carry on: $l"; }
        [ -z "$r" ] && { clocks $PORT_A $out || r="sent back with -c its clocks are off ($apart)"; }
        [ -z "$r" ] && { [ "$(failures_in $PORT_A $out)" = 0 ] || r="a self-check failed"; }
    fi
    end_on $PORT_A "$p1" "$p3" "$p5"
    end_on $PORT_B "$p2" "$p4"
    if [ -z "$r" ]; then
        echo "PASS  clockrate: the machines count $ra and $rb cycles per second. restore -c changed the program's own copies of the rate along with the library's; a program whose C library could not be located was refused without -c and carried on where it was, then went across with -c; its clocks were right each time"
        return 0
    fi
    echo "FAIL  clockrate: $r"
    for f in rate-c.log rate-a.log; do tssh $PORT_B "cat $W/$f" 2> /dev/null | sed "s/^/      $f: /"; done
    tssh $PORT_A "cat $W/rate-back.log" 2> /dev/null | sed 's/^/      rate-back.log: /'
    return 1
}

check() {
    out=$W/check.out; out2=$W/check2.out
    tssh $PORT_A "rm -rf $W/only-here && mkdir -p $W/only-here && cp $D/v_clock $W/only-here/v_clock"
    tssh $PORT_B "rm -rf $W/only-here"
    launch $PORT_A v_clock $out
    tssh $PORT_A "cd $W && ($W/only-here/v_clock > $out2 2>&1 < /dev/null &) ; i=0
        while [ \$i -lt 40 ] && ! grep -q pid= $out2 2> /dev/null; do i=\$((i + 1)); sleep 0.5; done; sleep 3" > /dev/null
    l1=$(last_line $PORT_A $out); l2=$(last_line $PORT_A $out2)
    p1=$(pid_of "$l1"); p2=$(pid_of "$l2"); n1=$(value "$l1" n); n2=$(value "$l2" n)
    num "$p1" && num "$p2" && num "$n1" && num "$n2" || { echo "FAIL  check: v_clock did not start twice"; end_on $PORT_A "$p1" "$p2"; return 1; }
    r=""
    t0=$(now)
    tssh $PORT_A "$D/thaw freeze -o - $p2" 2> $L/freeze.err | tssh $PORT_B "cd $W && $D/thaw restore -n - > $W/check.log 2>&1"
    rc=$?
    took1=$(since $t0)
    [ $rc = 1 ] || r="the image of the copy that only the first machine has: restore -n answered $rc, not 1"
    [ -z "$r" ] && { tssh $PORT_B "grep -q 'only-here/v_clock: No such file or directory' $W/check.log" || r="restore -n did not name the missing file"; }
    if [ -z "$r" ]; then
        t0=$(now)
        tssh $PORT_A "$D/thaw freeze -o - $p1" 2> $L/freeze.err | tssh $PORT_B "cd $W && $D/thaw restore -n -v - >> $W/check.log 2>&1"
        rc=$?
        took2=$(since $t0)
        [ $rc = 0 ] || r="an image the second machine can run: restore -n answered $rc, not 0"
        [ -z "$r" ] && { tssh $PORT_B "grep -q 'check: v_clock can be restored here' $W/check.log" || r="restore -n did not say that it can be restored"; }
        [ -z "$r" ] && { [ "$(rate_of $PORT_A)" = "$(rate_of $PORT_B)" ] || tssh $PORT_B "grep -q '): 2 variable(s) of the C library' $W/check.log" ||
            r="restore -n did not do the clock correction as a restore would"; }
    fi
    sleep 2
    [ -z "$r" ] && { [ "$(named $PORT_B v_clock)" = 0 ] || r="a trial copy was left on the second machine, or it could not be asked"; }
    l1=$(last_line $PORT_A $out); l2=$(last_line $PORT_A $out2)
    [ -z "$r" ] && { [ "$(pid_of "$l1")" = "$p1" ] && [ "$(pid_of "$l2")" = "$p2" ] && num "$(value "$l1" n)" && num "$(value "$l2" n)" &&
        [ "$(value "$l1" n)" -gt "$n1" ] && [ "$(value "$l2" n)" -gt "$n2" ] || r="the originals did not run on as the same processes"; }
    [ -z "$r" ] && { [ "$(failures_in $PORT_A $out)" = 0 ] && [ "$(failures_in $PORT_A $out2)" = 0 ] || r="a self-check failed"; }
    end_on $PORT_A "$p1" "$p2"
    tssh $PORT_A "rm -rf $W/only-here"
    if [ -z "$r" ]; then
        echo "PASS  check: the image of a program started from a file that only the first machine has was refused on the second for that file ($took1 s); one it can run was found restorable there, its clock correction included ($took2 s); no trial copy ran or was left, and both originals (pids $p1, $p2) ran on"
        return 0
    fi
    echo "FAIL  check: $r"
    tssh $PORT_B "cat $W/check.log" 2> /dev/null | sed 's/^/      /'
    return 1
}

failed=""
for prog in $PROGRAMS; do
    case "$prog" in
    handover) handover || failed="$failed handover" ;;
    clockrate) clockrate || failed="$failed clockrate" ;;
    check) check || failed="$failed check" ;;
    *) move_program $prog || failed="$failed $prog" ;;
    esac
done
[ -z "$failed" ] || { echo; echo "failed:$failed"; exit 1; }
echo
echo "all moves went as they should"
