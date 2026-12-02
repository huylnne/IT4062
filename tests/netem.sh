#!/usr/bin/env bash
# tests/netem.sh — SPEC 10.3 netem.sh: network-emulation comparison of
# fixed window (W=8) vs RWND (1 and 4 streams) across 4 network profiles.
# Requires root (for `tc qdisc`) and the `tc` binary; not part of `make test`.
#
# NOTES.md "netem.sh profile values": SPEC 10.3 says delay/rate come from
# "báo cáo mục 7" (the project report's section 7), which is not part of
# this spec document and was not available to this implementation. The
# four profiles below (LAN/Wi-Fi/4G/VPN) use commonly-cited reference
# RTT/bandwidth figures for those link types; substitute the report's own
# numbers here if they differ. This script has NOT been run end-to-end in
# the environment this was written in (no passwordless root), so treat it
# as implemented-but-unverified -- see the final report / NOTES.md.
set -u

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TRACKER_BIN="${TRACKER_BIN:-$REPO_ROOT/bin/tracker}"
PEER_BIN="${PEER_BIN:-$REPO_ROOT/bin/peer}"
IFACE="lo"
FILE_SIZE=20000000

if [ "$(id -u)" -ne 0 ]; then
    echo "netem.sh: must run as root (needs tc qdisc on $IFACE)" >&2
    exit 1
fi
if ! command -v tc >/dev/null 2>&1; then
    echo "netem.sh: tc not found" >&2
    exit 1
fi

TEST_TMP="$(mktemp -d /tmp/btl-netem-XXXXXX)"
cleanup() {
    tc qdisc del dev "$IFACE" root 2>/dev/null || true
    jobs -p | xargs -r kill -9 2>/dev/null || true
    rm -rf "$TEST_TMP"
}
trap cleanup EXIT

# name  rtt_ms  rate_mbit   (delay applied = rtt/4 each way, rate = 2x target)
CONFIGS=(
    "LAN 1 1000"
    "WiFi 10 100"
    "4G 60 40"
    "VPN 80 20"
)

apply_netem() {
    local rtt="$1" rate="$2"
    local delay=$((rtt / 4))
    local burst_rate=$((rate * 2))
    tc qdisc del dev "$IFACE" root 2>/dev/null || true
    tc qdisc add dev "$IFACE" root netem delay "${delay}ms" rate "${burst_rate}mbit"
}

run_one() {
    local cfg_name="$1" rtt="$2" rate="$3" mode="$4"
    apply_netem "$rtt" "$rate"

    local dir="$TEST_TMP/${cfg_name}_${mode}"
    mkdir -p "$dir/share" "$dir/dl"
    head -c "$FILE_SIZE" /dev/urandom > "$dir/share/f.bin" 2>/dev/null
    local orig; orig="$(sha256sum "$dir/share/f.bin" | cut -d' ' -f1)"

    local port=$((21000 + RANDOM % 9000))
    "$TRACKER_BIN" --port "$port" > "$dir/tracker.log" 2>&1 &
    local tpid=$!
    local waited=0
    while [ "$waited" -lt 50 ]; do grep -q TRACKER_READY "$dir/tracker.log" 2>/dev/null && break; sleep 0.1; waited=$((waited+1)); done

    local streams=4 fixed_env=""
    case "$mode" in
        w8_1stream) streams=1; fixed_env="PEER_FIXED_WINDOW=8" ;;
        rwnd_1stream) streams=1 ;;
        rwnd_4stream) streams=4 ;;
    esac

    mkfifo "$dir/src.in" "$dir/dst.in"
    ( exec 3<>"$dir/src.in"; env $fixed_env "$PEER_BIN" --tracker "127.0.0.1:$port" --user src --dl "$dir/dl_src" <&3 >"$dir/src.log" 2>"$dir/src.err" & )
    exec 4>"$dir/src.in"
    ( exec 3<>"$dir/dst.in"; "$PEER_BIN" --tracker "127.0.0.1:$port" --user dst --dl "$dir/dl" --streams "$streams" <&3 >"$dir/dst.log" 2>"$dir/dst.err" & )
    exec 5>"$dir/dst.in"

    waited=0
    while [ "$waited" -lt 50 ]; do grep -q "^READY" "$dir/src.log" 2>/dev/null && break; sleep 0.1; waited=$((waited+1)); done
    echo "share $dir/share/f.bin" >&4
    waited=0
    while [ "$waited" -lt 50 ]; do grep -q "^SHARED f.bin" "$dir/src.log" 2>/dev/null && break; sleep 0.1; waited=$((waited+1)); done

    local t0; t0=$(date +%s.%N)
    echo "get src f.bin" >&5
    local done=0
    waited=0
    while [ "$waited" -lt 300 ]; do
        if grep -q "^DOWNLOADED\|^FAILED" "$dir/dst.log" 2>/dev/null; then done=1; break; fi
        sleep 0.2
        waited=$((waited+1))
    done
    local t1; t1=$(date +%s.%N)
    local time_s; time_s=$(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.2f", b-a}')

    local sha="BAD"
    if [ "$done" = "1" ] && grep -q "^DOWNLOADED" "$dir/dst.log"; then
        local got; got="$(sha256sum "$dir/dl/f.bin" 2>/dev/null | cut -d' ' -f1)"
        [ "$got" = "$orig" ] && sha="OK"
    fi
    local mb_s; mb_s=$(awk -v s="$FILE_SIZE" -v t="$time_s" 'BEGIN{ if (t>0) printf "%.2f", (s/1e6)/t; else print "0.00" }')
    local nack; nack=$(grep -oE 'nack=[0-9]+' "$dir/dst.log" | tail -1 | cut -d= -f2)
    local rr; rr=$(grep -oE 'req_range=[0-9]+' "$dir/dst.log" | tail -1 | cut -d= -f2)

    echo "RESULT cfg=$cfg_name mode=$mode time_s=$time_s mb_s=$mb_s nack=${nack:-0} req_range=${rr:-0} sha=$sha"

    exec 4>&- 5>&-
    kill -9 "$tpid" 2>/dev/null
    pkill -9 -f "$PEER_BIN --tracker 127.0.0.1:$port" 2>/dev/null
    wait 2>/dev/null
}

for cfg in "${CONFIGS[@]}"; do
    read -r name rtt rate <<< "$cfg"
    for mode in w8_1stream rwnd_1stream rwnd_4stream; do
        run_one "$name" "$rtt" "$rate" "$mode"
    done
done

tc qdisc del dev "$IFACE" root 2>/dev/null || true
