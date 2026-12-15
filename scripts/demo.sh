#!/bin/sh
# The two-machine demo: a running program moves between two QNX machines.
#
#   scripts/demo.sh setup                copy thaw and tripmeter to both machines, name them alpha and bravo,
#                                        set their clocks alike and end tripmeter processes left from before
#   scripts/demo.sh run   [alpha]        terminal 1: start tripmeter there
#   scripts/demo.sh dock  [bravo]        terminal 2: wait there for a process to arrive
#   scripts/demo.sh move  [FROM [TO]]    terminal 3: freeze tripmeter on the machine it is on, thaw it on
#                                        the other one
#   scripts/demo.sh move --cut [FROM [TO]]
#                                        the same, but the image is damaged on the way: no copy can be
#                                        made, and the original carries on where it was
#   scripts/demo.sh move --lost [FROM [TO]]
#                                        the same, but the other machine's answer to the transfer is thrown
#                                        away, as if the connection had failed just then: nothing is decided
#                                        by guessing, the original stays suspended until someone has looked
#   scripts/demo.sh look  [MACHINE]      what the operating system itself lists for tripmeter, wherever it
#                                        is: its threads, its channel and its timer, as pidin shows them
#   scripts/demo.sh whatif [alpha]       another kind of demo, on one machine: the awk that is there is frozen
#                                        once and continued three times (examples/whatif.sh)
#   scripts/demo.sh bench [alpha [N...]] does it pay? A moment at the end of a log of N values, continued three
#                                        times: three complete runs against one run, a freeze and three
#                                        restores, timed, with the results compared (examples/bench.sh)
#   scripts/demo.sh shell [alpha]        a shell on a machine
#
# alpha is the target on ssh port $THAW_PORT (default 2231), bravo the one on
# $THAW_PORT_B (default 2233), see scripts/env.sh. Start two with scripts/vm.ps1
# or point the variables at real machines.
#
# A move never leaves the program without a process that can run:
#
#   1. ssh alpha thaw freeze -s -o - tripmeter | ssh bravo 'cat > /dev/shmem/thaw-demo.image'
#      The original is saved and left suspended. Its image goes through one
#      pipeline into the memory of the other machine, not onto a disk.
#   2. The dock on the other machine runs "thaw restore -p FILE" in its own
#      terminal, so that the program's screen appears there. FILE gets the new
#      process id once the copy runs.
#   3. Only when the copy runs, and has written its next line to the trip
#      log, is the original ended (thaw resume -k). If no copy could be made,
#      the original is told to carry on (thaw resume). And if neither is
#      known, nothing is done: the original stays suspended until someone
#      has looked.
cd "$(dirname "$0")/.." || exit 1
. scripts/env.sh
ARCH=${ARCH:-x86_64}
PORT_A=$THAW_PORT
PORT_B=${THAW_PORT_B:-2233}
D=$THAW_DIR
T=/dev/shmem/thaw-demo             # where an image waits on the receiving machine: in memory
M=$D/demo                          # and the notes the two sides leave for each other: .ready, .pid, .failed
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

# The loop a machine sits in while it has no process: wait for an image, continue it here, and say
# whether that worked: $M.pid holds the process id of a copy that runs, $M.failed means there is none.
# An image is complete when $M.ready appears, and belongs to whoever removes that file. The dock clears
# its notes from an earlier arrival before it takes an image, and nobody else removes them: a mover that
# sees $M.ready gone can rely on what it then reads, and the dock on its own $M.pid.
dock="cd $D; while :; do
    printf '\\033[2J\\033[H  %s: no process here. Waiting for one to arrive ...\\033[15;1H' \$(hostname)
    while [ ! -f $M.ready ]; do sleep 0.2 2>/dev/null || sleep 1; done
    rm -f $M.pid $M.failed
    rm $M.ready 2>/dev/null || continue
    ./thaw restore -p $M.pid $T.image
    rm -f $T.image
    if [ ! -s $M.pid ]; then
        : > $M.failed
        printf '\\n  %s: no process could be made from what arrived. Nothing runs here.\\n' \$(hostname)
        i=0; while [ \$i -lt 40 ] && [ ! -f $M.ready ]; do i=\$((i + 1)); sleep 0.2 2>/dev/null || sleep 1; done
    fi
done"

case "${1:-}" in
setup)
    make ARCH=$ARCH > /dev/null || exit 1
    for m in alpha bravo; do
        p=$(port $m)
        tssh $p "slay -f tripmeter > /dev/null 2>&1; rm -f $T.* $M.* $D/trip.log; hostname $m" || exit 1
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
    cut=""; lost=""
    case "${2:-}" in
    --cut) cut=yes; shift ;;
    --lost) lost=yes; shift ;;
    esac
    from=${2:-}; to=${3:-}
    if [ -z "$from" ]; then             # no machine named: from wherever tripmeter is
        for m in alpha bravo; do
            n=$(tssh $(port $m) "pidin -F %N 2> /dev/null | grep -c tripmeter; true")
            [ "${n:-0}" = 0 ] || from="$from$m"
        done
        case "$from" in
        alpha|bravo) ;;
        "") echo "demo: there is no tripmeter on either machine (\"demo.sh run\" starts one)" >&2; exit 2 ;;
        *) echo "demo: there is a tripmeter on both machines; say which one to move" >&2; exit 2 ;;
        esac
    fi
    [ -n "$to" ] || { to=bravo; [ "$from" = bravo ] && to=alpha; }
    pf=$(port "$from") || exit 2
    pt=$(port "$to") || exit 2
    [ "$from" != "$to" ] || { echo "demo.sh: a move needs two machines" >&2; exit 2; }
    # Is the other machine free, and how many lines has the trip log there now? (A copy counts as running
    # only when it has added a line to them.)
    there=$(tssh "$pt" "n=\$(pidin -F %N 2> /dev/null | grep -c tripmeter); [ \"\$n\" = 0 ] && rm -f $M.ready $T.image
        echo \$n \$({ tr -d '\\000' < $D/trip.log; } 2> /dev/null | wc -l)")
    [ -n "$there" ] || { echo "demo: $to cannot be reached" >&2; exit 2; }
    lines=${there#* }; there=${there%% *}
    [ "$there" = 0 ] || { echo "demo: there is a tripmeter on $to already; nothing done" >&2; exit 2; }
    case "$lines" in ''|*[!0-9]*) echo "demo: cannot read the trip log on $to" >&2; exit 2 ;; esac
    same_time
    land="cat > $T.image"
    if [ -n "$cut" ]; then
        echo "demo: on purpose, only the first 48 KB of the image are let through to $to this time"
        land="head -c 49152 > $T.image; cat > /dev/null"
    fi

    # 1. save the original and leave it suspended; the image goes into the other machine's memory.
    #    The last word of this pipeline is the other machine's: 0, an image is there and announced to the
    #    dock; 1, nothing arrived and nothing is announced. Anything else is not an answer (ssh itself
    #    exits with 255 when the connection fails), and the image may be there and announced all the same.
    tssh "$pf" "$D/thaw freeze -s -o - tripmeter" | tssh "$pt" "$land; [ -s $T.image ] && : > $M.ready"
    sent=$?
    if [ -n "$lost" ] && [ "$sent" = 0 ]; then
        echo "demo: on purpose, the answer of $to to the transfer is thrown away this time"
        sent=255
    fi
    case "$sent" in
    0) ;;
    1)
        tssh "$pf" "$D/thaw resume tripmeter" 2> /dev/null
        echo "demo: no image reached $to; a tripmeter on $from carries on there"
        exit 1
        ;;
    *)
        echo "demo: no answer from $to to the transfer (status $sent). The image may have arrived all the same, and a"
        echo "      copy may be running there. Nothing was decided: the original on $from was not told to carry on."
        echo "      Look at both machines (\"demo.sh look\"), then on $from (\"demo.sh shell $from\") continue it"
        echo "      with \"$D/thaw resume tripmeter\" or end it with \"$D/thaw resume -k tripmeter\"."
        exit 2
        ;;
    esac

    # 2. wait for the other side to say what became of it
    verdict=$(tssh "$pt" "i=0
        while [ -e $M.ready ] && [ \$i -lt 75 ]; do i=\$((i + 1)); sleep 0.2 2>/dev/null || sleep 1; done
        if rm $M.ready 2>/dev/null; then rm -f $T.image; echo unclaimed; exit 0; fi
        i=0
        while [ \$i -lt 150 ]; do
            if [ -s $M.pid ]; then
                p=\$(cat $M.pid); rm -f $T.image; j=0
                while [ \$j -lt 50 ]; do      # a process id is not yet a program that works: wait for a new log line of its own
                    kill -0 \$p 2>/dev/null || { echo died \$p; exit 0; }
                    tr -d '\\000' < $D/trip.log 2>/dev/null | awk -v n=$lines -v p=pid=\$p 'NR > n && \$NF == p { f = 1 } END { exit !f }' &&
                        { echo runs \$p; exit 0; }
                    j=\$((j + 1)); sleep 0.2 2>/dev/null || sleep 1
                done
                echo silent \$p
                exit 0
            fi
            [ -e $M.failed ] && { rm -f $T.image; echo failed; exit 0; }
            i=\$((i + 1)); sleep 0.2 2>/dev/null || sleep 1
        done
        echo unknown")

    # 3. end the original only if the copy runs
    case "$verdict" in
    runs*)
        tssh "$pf" "$D/thaw resume -k tripmeter" || exit 2
        echo "demo: tripmeter runs on $to as pid ${verdict#runs } and has written to its log; only then was the original on $from ended"
        ;;
    silent*)
        echo "demo: a process was made on $to (pid ${verdict#silent }), but it has not written to its log in ten seconds."
        echo "      tripmeter is still suspended on $from. Look at $to, then continue the original with"
        echo "      \"thaw resume tripmeter\" or end it with \"thaw resume -k tripmeter\"."
        exit 2
        ;;
    failed)
        tssh "$pf" "$D/thaw resume tripmeter" || exit 2
        echo "demo: no copy runs on $to, so the original on $from was told to carry on: nothing is lost"
        exit 1
        ;;
    died*)
        echo "demo: a copy was started on $to (pid ${verdict#died }) and has ended since. It may have done part of its work,"
        echo "      so nothing was decided: tripmeter is still suspended on $from. There (\"demo.sh shell $from\"), continue"
        echo "      the original with \"$D/thaw resume tripmeter\" or end it with \"$D/thaw resume -k tripmeter\"."
        exit 2
        ;;
    unclaimed)
        tssh "$pf" "$D/thaw resume tripmeter" || exit 2
        echo "demo: nobody on $to took the image (is \"demo.sh dock $to\" running?); tripmeter carries on on $from"
        exit 1
        ;;
    *)
        echo "demo: no word from $to. tripmeter is still suspended on $from. Look whether a copy runs on $to, then"
        echo "      continue the original with \"thaw resume tripmeter\" or end it with \"thaw resume -k tripmeter\"."
        exit 2
        ;;
    esac
    ;;
look)
    for m in ${2:-alpha bravo}; do
        p=$(port "$m") || exit 2
        tssh "$p" "p=\$(pidin 2> /dev/null | awk '/tripmeter/ { print \$1; exit }')
            if [ -n \"\$p\" ]; then
                echo \"== \$(hostname): tripmeter is process \$p. The system lists for it:\"
                pidin -p \$p threads; pidin -p \$p channels; pidin -p \$p timers
            else
                echo \"== \$(hostname): no tripmeter here\"
            fi"
    done
    ;;
whatif)
    p=$(port "${2:-alpha}") || exit 2
    make ARCH=$ARCH > /dev/null || exit 1
    tpush "$p" build/$ARCH/thaw examples/whatif.sh || exit 1
    tssh "$p" "cd $D && sh ./whatif.sh $D"
    ;;
bench)
    p=$(port "${2:-alpha}") || exit 2
    [ $# -gt 2 ] && shift 2 || shift $#
    make ARCH=$ARCH > /dev/null || exit 1
    tpush "$p" build/$ARCH/thaw build/$ARCH/replay examples/bench.sh || exit 1
    tssh "$p" "cd $D && sh ./bench.sh $D $*"
    ;;
shell)
    p=$(port "${2:-alpha}") || exit 2
    "$_ssh" $tty -p "$p" $_sshopts "root@$THAW_HOST"
    ;;
*)
    sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
    ;;
esac
