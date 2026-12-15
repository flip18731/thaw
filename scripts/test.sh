#!/bin/sh
# Build, copy everything to the target and run the regression tests there.
#
#   scripts/test.sh [TEST...]          e.g. scripts/test.sh full chain
#
# The target is reached with ssh (see scripts/env.sh for the settings).
cd "$(dirname "$0")/.." || exit 1
. scripts/env.sh
ARCH=${ARCH:-x86_64}
make ARCH=$ARCH > /dev/null || exit 1
tpush build/$ARCH/* tests/run.sh examples/bench.sh || exit 1
tssh "cd $THAW_DIR && ./run.sh $THAW_DIR /tmp/thaw-tests $*"
