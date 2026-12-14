#!/bin/sh
# The two-machine demo: a running program moves between two QNX machines.
#
#   scripts/demo.sh setup                copy thaw and tripmeter to both machines, name them alpha and bravo,
#                                        set their clocks alike and end tripmeter processes left from before
#   scripts/demo.sh run   [alpha]        terminal 1: start tripmeter there
#   scripts/demo.sh dock  [bravo]        terminal 2: wait there for a process to arrive
#   scripts/demo.sh move  [alpha bravo]  terminal 3: freeze tripmeter on one machine, thaw it on the other
#   scripts/demo.sh shell [alpha]        a shell on a machine
#
# alpha is the target on ssh port $THAW_PORT (default 2231), bravo the one on
# $THAW_PORT_B (default 2233), see scripts/env.sh. Start two with scripts/vm.ps1
# or point the variables at real machines.
#
# "move" is one pipeline, with the image never touching a disk on the way:
#
#   ssh alpha thaw freeze -k -o - tripmeter | ssh bravo 'cat > arriving.thaw'
#
# and the dock on the other side runs "thaw restore arriving.thaw" in its own
# terminal, so that the program's screen output appears there.
cd "$(dirname "$0")/.." || exit 1
. scripts/env.sh
ARCH=${ARCH:-x86_64}
PORT_A=$THAW_PORT
PORT_B=${THAW_PORT_B:-2233}
D=$THAW_DIR
tty=-t; [ -t 0 ] || tty=-tt        # the dashboard needs a terminal on the other side

port() {
    case "$1" in
    alpha) echo "$PORT_A" ;;
    bravo) echo "$PORT_B" ;;
    *) echo "demo.sh: machines are called alpha and bravo, not '$1'" >&2; exit 2 ;;
    esac
}

# The same time of day on both machines, so that "frozen for 2.1 s" on the dashboard means something.
# Two machines do not agree on the time by themselves, and the clocks of emulated ones soon drift apart,
# so this is done again before every move.
same_time() {
    now=$(date +%s.%N | cut -c1-14)     # to the millisecond, so that a running program sees no jump worth the name
    case "$now" in *N*) now=$(date +%s) ;; esac
    for m in alpha bravo; do tssh $(port $m) "date -u -s @$now > /dev/null 2>&1" & done
    wait
}

# The loop a machine sits in while it has no process: wait for an image, continue it here.
dock="cd $D; while :; do
    printf '\\033[2J\\033[H  %s: no process here. Waiting for one to arrive ...\\033[15;1H' \$(hostname)
    while [ ! -f arriving.thaw ]; do sleep 0.2 2>/dev/null || sleep 1; done
    mv arriving.thaw current.thaw
    ./thaw restore current.thaw
done"

case "${1:-}" in
setup)
    make ARCH=$ARCH > /dev/null || exit 1
    for m in alpha bravo; do
        p=$(port $m)
        tssh $p "slay -f tripmeter > /dev/null 2>&1; rm -f $D/arriving.* $D/current.thaw $D/trip.log; hostname $m" || exit 1
        tpush $p build/$ARCH/thaw build/$ARCH/tripmeter || exit 1
    done
    same_time
    for m in alpha bravo; do
        tssh $(port $m) "echo \"\$(hostname): \$(uname -sr), \$($D/thaw -V 2>&1), \$(date -u +%H:%M:%S) UTC\""
    done
    ;;
run)
    p=$(port "${2:-alpha}") || exit 2
    "$_ssh" $tty -p "$p" $_sshopts "root@$THAW_HOST" "cd $D; ./tripmeter $D/trip.log; $dock"
    ;;
dock)
    p=$(port "${2:-bravo}") || exit 2
    "$_ssh" $tty -p "$p" $_sshopts "root@$THAW_HOST" "$dock"
    ;;
move)
    from=${2:-alpha}; to=${3:-bravo}
    pf=$(port "$from") || exit 2
    pt=$(port "$to") || exit 2
    same_time
    tssh "$pf" "$D/thaw freeze -k -o - tripmeter" |
        tssh "$pt" "cat > $D/arriving.part; if [ -s $D/arriving.part ]; then mv $D/arriving.part $D/arriving.thaw; else rm -f $D/arriving.part; exit 1; fi" &&
        echo "demo: tripmeter left $from and is continuing on $to"
    ;;
shell)
    p=$(port "${2:-alpha}") || exit 2
    "$_ssh" $tty -p "$p" $_sshopts "root@$THAW_HOST"
    ;;
*)
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
    ;;
esac
