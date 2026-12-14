#!/bin/sh
# Move running test programs from one QNX machine to another and check that
# they carry on. Needs two targets (see scripts/demo.sh for how they are named).
#
#   scripts/test-migrate.sh [PROGRAM...]        default: v_sync v_fpu v_cpp v_signal tripmeter
#
# For every program: start it on the first machine, freeze it there, stream
# the image through this host into "thaw restore -" on the second machine, and
# expect its counters to go on from where they were, under a new process id,
# with every self-check still passing.
cd "$(dirname "$0")/.." || exit 1
. scripts/env.sh
ARCH=${ARCH:-x86_64}
PORT_A=$THAW_PORT
PORT_B=${THAW_PORT_B:-2233}
D=$THAW_DIR
W=/tmp/thaw-migrate
PROGRAMS=${*:-"v_sync v_fpu v_cpp v_signal tripmeter"}

make ARCH=$ARCH > /dev/null || exit 1
for p in $PORT_A $PORT_B; do
    tssh $p "rm -rf $W && mkdir -p $W" || exit 1
    tpush $p build/$ARCH/* || exit 1
done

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
    if [ -n "$c1" ] && [ -n "$c2" ] && [ "$c2" -gt "$c1" ] && [ "${bad:-0}" = 0 ] && [ "${gone:-0}" = 0 ]; then
        echo "PASS  $prog: pid $p1 on the first machine, counter $c1 -> pid $p2 on the second, counter $c2"
    else
        echo "FAIL  $prog"
        echo "      before: $before"
        echo "      after:  $after"
        tssh $PORT_B "cat $W/$prog.log" | sed 's/^/      /'
        failed="$failed $prog"
    fi
    [ -n "$p2" ] && tssh $PORT_B "kill -9 $p2" 2> /dev/null
done
[ -z "$failed" ] || { echo; echo "failed:$failed"; exit 1; }
echo
echo "all programs moved and carried on"
