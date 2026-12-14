# Source me. Sets up the QNX SDP 8.0 toolchain and helpers to reach a test target.
#   QNX_SDP       SDP install dir                    (default: ~/qnx800)
#   THAW_HOST     target address                     (default: 127.0.0.1)
#   THAW_PORT     target ssh port                    (default: 2231)
#   THAW_KEY      ssh private key known to the image (default: ~/.ssh/id_ed25519)
#   THAW_DIR      where binaries go on the target    (default: /data/thaw)
QNX_SDP=${QNX_SDP:-$HOME/qnx800}
THAW_HOST=${THAW_HOST:-127.0.0.1}
THAW_PORT=${THAW_PORT:-2231}
THAW_KEY=${THAW_KEY:-$HOME/.ssh/id_ed25519}
THAW_DIR=${THAW_DIR:-/data/thaw}

if ! command -v qcc >/dev/null 2>&1; then
    case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        # Git Bash on Windows: the SDP's env script expects a Linux shell, so set the variables here
        _sdp=$(cygpath -m "$QNX_SDP")
        export QNX_TARGET=$_sdp/target/qnx
        export QNX_HOST=$_sdp/host/win64/x86_64
        export QNX_CONFIGURATION=${QNX_CONFIGURATION:-$(cygpath -m "$HOME")/.qnx}
        export QNX_CONFIGURATION_EXCLUSIVE=$QNX_CONFIGURATION
        export PATH=$PATH:$(cygpath -u "$QNX_HOST")/usr/bin:$(cygpath -u "$_sdp")/host/common/bin
        ;;
    *)
        . "$QNX_SDP/qnxsdp-env.sh" >/dev/null
        ;;
    esac
fi

_ssh=ssh; [ -x /usr/bin/ssh ] && _ssh=/usr/bin/ssh
_scp=scp; [ -x /usr/bin/scp ] && _scp=/usr/bin/scp
_sshopts="-i $THAW_KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=30"
# tssh [port] command...   (port defaults to $THAW_PORT when the first argument is not a number)
tssh() { local p=$THAW_PORT; case "$1" in ''|*[!0-9]*) ;; *) p=$1; shift;; esac; "$_ssh" -p "$p" $_sshopts "root@$THAW_HOST" "$@"; }
tscp() { local p=$THAW_PORT; case "$1" in ''|*[!0-9]*) ;; *) p=$1; shift;; esac; "$_scp" -P "$p" $_sshopts "$@"; }
# tpush [port] file...     copy programs into $THAW_DIR on the target (also over ones that are still running there)
tpush() {
    local p=$THAW_PORT; case "$1" in ''|*[!0-9]*) ;; *) p=$1; shift;; esac
    tssh "$p" "mkdir -p $THAW_DIR/.in" && tscp "$p" "$@" "root@$THAW_HOST:$THAW_DIR/.in/" > /dev/null &&
        tssh "$p" "cd $THAW_DIR && chmod +x .in/* && mv -f .in/* . && rmdir .in"
}
