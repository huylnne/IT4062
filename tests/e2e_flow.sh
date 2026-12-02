#!/usr/bin/env bash
# tests/e2e_flow.sh — SPEC 10.3 e2e_flow.sh gate (M4: RWND and backpressure).
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

setup_tmp
dir="$TEST_TMP"
mkdir -p "$dir/share"
head -c 20000000 /dev/urandom > "$dir/share/f.bin"
orig="$(sha256sum "$dir/share/f.bin" | cut -d' ' -f1)"

# Slow disk on the sink, N=1: this should drive the sink's single channel
# down to 0 free slots (rwnd_min=0) and prove the source recovers via the
# WINDOW_UPDATE ACK rather than stalling forever.
{
    port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "slow_disk_rwnd" "tracker_start_failed"; }
    start_peer sd_src "$port" "$dir/dl_sd_src"
    start_peer sd_dst "$port" "$dir/dl_sd" --streams 1 --fault-disk-delay=5
    peer_cmd sd_src "share $dir/share/f.bin"
    wait_for_line "$(peer_log sd_src)" "^SHARED f.bin 20000000\$" 5
    peer_cmd sd_dst "get sd_src f.bin"
    if ! wait_for_line "$(peer_log sd_dst)" "^DOWNLOADED name=f.bin" 60; then
        tlog_fail "slow_disk_rwnd" "did_not_finish: $(tail -5 "$(peer_log sd_dst)")"
    else
        got="$(sha256sum "$dir/dl_sd/f.bin" 2>/dev/null | cut -d' ' -f1)"
        sink_stats="$(grep '^STATS role=sink' "$(peer_log sd_dst)" | tail -1)"
        src_stats="$(grep '^STATS role=source' "$(peer_log sd_src)" | tail -1)"
        rwnd_min=$(echo "$sink_stats" | grep -oE 'rwnd_min=[0-9]+' | cut -d= -f2)
        max_used=$(echo "$sink_stats" | grep -oE 'max_used_slots=[0-9]+' | cut -d= -f2)
        max_inflight=$(echo "$src_stats" | grep -oE 'max_inflight=[0-9]+' | cut -d= -f2)
        if [ "$got" = "$orig" ] && [ "${rwnd_min:-99}" -eq 0 ] && [ "${max_used:-0}" -eq 32 ] \
           && [ "${max_inflight:-99}" -le 32 ]; then
            tlog_pass "slow_disk_rwnd"
        else
            tlog_fail "slow_disk_rwnd" "sha_ok=$([ "$got" = "$orig" ] && echo y || echo n) rwnd_min=$rwnd_min max_used=$max_used max_inflight=$max_inflight"
        fi
    fi
}

# fake_peer backpressure + relay_integrity: not implemented yet in
# fake_peer.c (see NOTES.md); documented here rather than silently absent.
echo "NOTE fake_peer backpressure/relay_integrity scenarios not implemented (see NOTES.md)"

tsummary
exit $?
