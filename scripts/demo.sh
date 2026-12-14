#!/bin/sh
# The two-machine demo: a running program moves between two QNX machines.
#
#   scripts/demo.sh setup                copy thaw and tripmeter to both machines and name them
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

port() {
    case "$1" in
    alpha) echo "$PORT_A" ;;
    bravo) echo "$PORT_B" ;;
    *) echo "demo.sh: machines are called alpha and bravo, not '$1'" >&2; exit 2 ;;
    esac
}

# The loop a machine sits in while it has no process: wait for an image, continue it here.
dock="cd $D; while :; do
    printf '\\033[2J\\033[H  %s: no process here. Waiting for one to arrive ...\\033[14;1H' \$(hostname)
    while [ ! -f arriving.thaw ]; do sleep 0.2 2>/dev/null || sleep 1; done
    mv arriving.thaw current.thaw
    ./thaw restore current.thaw
done"

case "${1:-}" in
setup)
    make ARCH=$ARCH > /dev/null || exit 1
    for m in alpha bravo; do
        p=$(port $m)
        tpush $p build/$ARCH/thaw build/$ARCH/tripmeter || exit 1
        tssh $p "rm -f $D/arriving.* $D/current.thaw $D/trip.log; hostname $m; echo \"\$(hostname): \$(uname -sr), thaw \$($D/thaw -V 2>&1)\""
    done
    ;;
run)
    p=$(port "${2:-alpha}") || exit 2
    "$_ssh" -t -p "$p" $_sshopts "root@$THAW_HOST" "cd $D; ./tripmeter $D/trip.log; $dock"
    ;;
dock)
    p=$(port "${2:-bravo}") || exit 2
    "$_ssh" -t -p "$p" $_sshopts "root@$THAW_HOST" "$dock"
    ;;
move)
    from=${2:-alpha}; to=${3:-bravo}
    pf=$(port "$from") || exit 2
    pt=$(port "$to") || exit 2
    tssh "$pf" "$D/thaw freeze -k -o - tripmeter" |
        tssh "$pt" "cat > $D/arriving.part; if [ -s $D/arriving.part ]; then mv $D/arriving.part $D/arriving.thaw; else rm -f $D/arriving.part; exit 1; fi" &&
        echo "demo: tripmeter left $from and is continuing on $to"
    ;;
shell)
    p=$(port "${2:-alpha}") || exit 2
    "$_ssh" -t -p "$p" $_sshopts "root@$THAW_HOST"
    ;;
*)
    sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
    ;;
esac
