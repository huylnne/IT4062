#!/usr/bin/env bash
# tests/lib.sh — shared helpers for e2e_*.sh scripts (SPEC 10.3).
# Not executable on its own; sourced by the other scripts.

set -u

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TRACKER_BIN="${TRACKER_BIN:-$REPO_ROOT/bin/tracker}"
PEER_BIN="${PEER_BIN:-$REPO_ROOT/bin/peer}"
FAKE_PEER_BIN="${FAKE_PEER_BIN:-$REPO_ROOT/tests/fake_peer}"
FAKE_TRACKER_BIN="${FAKE_TRACKER_BIN:-$REPO_ROOT/tests/fake_tracker}"

PASS_COUNT=0
FAIL_COUNT=0
TEST_TMP=""
TRACKER_PID=""
declare -a BG_PIDS=()

tlog_pass() { echo "PASS $1"; PASS_COUNT=$((PASS_COUNT+1)); }
tlog_fail() { echo "FAIL $1 $2"; FAIL_COUNT=$((FAIL_COUNT+1)); }

tsummary() {
    local total=$((PASS_COUNT+FAIL_COUNT))
    echo "SUMMARY $PASS_COUNT/$total"
    [ "$FAIL_COUNT" -eq 0 ]
}

random_free_port() {
    # ask the kernel for a free TCP port by binding to :0 and reading it back
    python3 - <<'EOF' 2>/dev/null || {
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.bind(("127.0.0.1", 0))
print(s.getsockname()[1])
s.close()
EOF
    echo $((20000 + RANDOM % 20000))
    }
}

setup_tmp() {
    TEST_TMP="$(mktemp -d /tmp/btl-test-XXXXXX)"
}

cleanup_all() {
    for pid in "${BG_PIDS[@]:-}"; do
        kill -9 "$pid" >/dev/null 2>&1 || true
    done
    wait >/dev/null 2>&1 || true
    [ -n "$TEST_TMP" ] && rm -rf "$TEST_TMP"
}
trap cleanup_all EXIT

start_tracker() {
    local port="$1"
    local logfile="$TEST_TMP/tracker_$port.log"
    "$TRACKER_BIN" --port "$port" >"$logfile" 2>&1 &
    local pid=$!
    BG_PIDS+=("$pid")
    TRACKER_PID="$pid"
    wait_for_line "$logfile" "TRACKER_READY" 5 || return 1
    return 0
}

# wait_for_line FILE PATTERN TIMEOUT_SECS
wait_for_line() {
    local file="$1" pattern="$2" timeout="${3:-5}"
    local waited=0
    while [ "$waited" -lt $((timeout*10)) ]; do
        if [ -f "$file" ] && grep -q -- "$pattern" "$file" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
        waited=$((waited+1))
    done
    return 1
}

# wait_for_absence FILE TIMEOUT_SECS -- true if FILE does not exist within
# the timeout (polls, since teardown can finish a hair after its own log
# line is flushed and visible to us).
wait_for_absence() {
    local file="$1" timeout="${2:-2}"
    local waited=0
    while [ "$waited" -lt $((timeout*10)) ]; do
        [ -e "$file" ] || return 0
        sleep 0.1
        waited=$((waited+1))
    done
    [ -e "$file" ] && return 1
    return 0
}

start_peer() {
    # start_peer NAME PORT DL_DIR [EXTRA_ARGS...]
    local name="$1" port="$2" dl="$3"; shift 3
    local logfile="$TEST_TMP/peer_${name}.log"
    local fifo="$TEST_TMP/peer_${name}.in"
    mkfifo "$fifo"
    # The final `exec` replaces the subshell's own process image with the
    # peer binary, so $! below is the real peer's PID (not a wrapper whose
    # death would orphan the actual binary instead of killing it).
    ( exec 3<>"$fifo"; exec "$PEER_BIN" --tracker "127.0.0.1:$port" --user "$name" --dl "$dl" "$@" <&3 >"$logfile" 2>>"$TEST_TMP/peer_${name}.err" ) &
    local pid=$!
    BG_PIDS+=("$pid")
    eval "PEER_${name}_PID=$pid"
    eval "PEER_${name}_FIFO=$fifo"
    eval "PEER_${name}_LOG=$logfile"
    # keep the write end open for the lifetime of the test
    eval "exec {PEER_${name}_FD}>\"$fifo\""
    wait_for_line "$logfile" "READY user=$name" 5
}

peer_cmd() {
    local name="$1"; shift
    local fdvar="PEER_${name}_FD"
    local fd="${!fdvar}"
    echo "$*" >&"$fd"
}

peer_log() {
    local name="$1"
    local logvar="PEER_${name}_LOG"
    echo "${!logvar}"
}
