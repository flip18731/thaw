#!/bin/sh
# Move running test programs from one QNX machine to another and check that
# they carry on. Needs two targets (see scripts/demo.sh for how they are named).
#
#   scripts/test-migrate.sh [PROGRAM...]        default: v_sync v_fpu v_cpp v_signal v_clock tripmeter
#
# For every program: start it on the first machine, freeze it there, stream
# the image through this host into "thaw restore -" on the second machine, and
# expect its counters to go on from where they were, under a new process id,
# with every self-check still passing. v_clock must also read the same time
# afterwards as a program started on the second machine, and again after it
# has been sent back to the first: a process that has been thawed once is laid
# out differently in memory, and the two machines' clocks run at different rates.
cd "$(dirname "$0")/.." || exit 1
. scripts/env.sh
ARCH=${ARCH:-x86_64}
PORT_A=$THAW_PORT
PORT_B=${THAW_PORT_B:-2233}
D=$THAW_DIR
W=/tmp/thaw-migrate
PROGRAMS=${*:-"v_sync v_fpu v_cpp v_signal v_clock tripmeter"}

make ARCH=$ARCH > /dev/null || exit 1
for p in $PORT_A $PORT_B; do
    tssh $p "rm -rf $W && mkdir -p $W" || exit 1
    tpush $p build/$ARCH/* || exit 1
done

# clocks_apart PORT OUTFILE: seconds between the monotonic clock that the moved v_clock (output in OUTFILE)
# reads and the one a v_clock started on that machine reads. Both print four times a second.
clocks_apart() {
    pair=$(tssh $1 "($D/v_clock > $W/native.out 2>&1 < /dev/null &) ; sleep 2; tail -1 $2 | tr -d '\\000'; tail -1 $W/native.out")
    np=$(echo "$pair" | sed -n '2s/.*pid=\([0-9]*\).*/\1/p')
    [ -n "$np" ] && tssh $1 "kill -9 $np" 2> /dev/null
    echo "$pair" | awk '{ for (i = 1; i <= NF; i++) if ($i ~ /^mono=/) m[NR] = substr($i, 6) }
                       END { d = m[1] - m[2]; if (d < 0) d = -d; if (NR < 2) d = 999; printf "%.2f", d }'
}

# The first number on a status line: "name pid=N counter=N ..." or "tripmeter host=X pid=N ticks=N ..."
counter='awk "{ for (i = 2; i <= NF; i++) if (\$i !~ /^(pid|host)=/) { split(\$i, a, \"=\"); print a[2]; exit } }"'
failed=""
for prog in $PROGRAMS; do
    out=$W/$prog.out
    tssh $PORT_A "cd $W && ($D/$prog > $out 2>&1 < /dev/null &) ; sleep 4; tail -1 $out" > /dev/null
    before=$(tssh $PORT_A "tail -1 $out")
    tssh $PORT_A "$D/thaw freeze -k -o - $prog" 2> /dev/null | tssh $PORT_B "cd $W && $D/thaw restore -d - 2> $W/$prog.log"
    after=$(tssh $PORT_B "sleep 5; tail -1 $out 2> /dev/null")
    c1=$(echo "$before" | eval "$counter")
    c2=$(echo "$after" | eval "$counter")
    p1=$(echo "$before" | sed -n 's/.*pid=\([0-9]*\).*/\1/p')
    p2=$(echo "$after" | sed -n 's/.*pid=\([0-9]*\).*/\1/p')
    # the output file starts at the position the program had reached, so it begins with a hole
    bad=$(tssh $PORT_B "tr -d '\\000' < $out 2> /dev/null | grep -c 'fails=[1-9]'")
    gone=$(tssh $PORT_A "pidin -p $p1 2> /dev/null | grep -c $prog")
    moved=yes
    case "$prog" in tripmeter) case "$after" in *moves=1*) ;; *) moved=no ;; esac ;; esac   # it must have noticed
    clock=""; p3=""
    if [ "$prog" = v_clock ] && [ -n "$p2" ]; then
        there=$(clocks_apart $PORT_B $out)
        tssh $PORT_B "$D/thaw freeze -k -o - $p2" 2> /dev/null | tssh $PORT_A "cd $W && $D/thaw restore -d - 2>> $W/$prog.back.log"
        back=$(clocks_apart $PORT_A $out)
        p3=$(tssh $PORT_A "tail -1 $out | tr -d '\\000'" | sed -n 's/.*pid=\([0-9]*\).*/\1/p')
        badback=$(tssh $PORT_A "tr -d '\\000' < $out 2> /dev/null | grep -c 'fails=[1-9]'")
        case "$there/$back" in
        0.[0-4]*/0.[0-4]*) clock="; its clocks agree with the second machine (within $there s) and, sent back, with the first (within $back s)" ;;
        *) moved=no; clock="its clocks are $there s off on the second machine and $back s off back on the first" ;;
        esac
        if [ -z "$p3" ] || [ "$p3" = "$p1" ] || [ "${badback:-0}" != 0 ]; then moved=no; clock="it did not carry on when sent back"; fi
    fi
    if [ -n "$c1" ] && [ -n "$c2" ] && [ "$c2" -gt "$c1" ] && [ "$p1" != "$p2" ] && [ "${bad:-0}" = 0 ] && [ "${gone:-0}" = 0 ] &&
       [ $moved = yes ]; then
        echo "PASS  $prog: pid $p1 on the first machine, counter $c1 -> pid $p2 on the second, counter $c2$clock"
    else
        echo "FAIL  $prog $clock"
        echo "      before: $before"
        echo "      after:  $after"
        tssh $PORT_B "cat $W/$prog.log" | sed 's/^/      /'
        [ -n "$p3" ] && tssh $PORT_A "cat $W/$prog.back.log" | sed 's/^/      /'
        failed="$failed $prog"
    fi
    [ -n "$p2" ] && tssh $PORT_B "kill -9 $p2" 2> /dev/null
    [ -n "$p1" ] && tssh $PORT_A "kill -9 $p1" 2> /dev/null
    [ -n "$p3" ] && tssh $PORT_A "kill -9 $p3" 2> /dev/null
done
[ -z "$failed" ] || { echo; echo "failed:$failed"; exit 1; }
echo
echo "all programs moved and carried on"
