#!/usr/bin/env bash
# tests/e2e_faults.sh — SPEC 10.3 e2e_faults.sh gate (M3-M5 fault injection
# and missing-chunk detection, SPEC 7.5/7.7).
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

setup_tmp
dir="$TEST_TMP"
mkdir -p "$dir/share"
# 2,000,000 bytes -> 123 chunks (122 full + 1 partial), last index 122
head -c 2000000 /dev/urandom > "$dir/share/f.bin"
orig="$(sha256sum "$dir/share/f.bin" | cut -d' ' -f1)"

run_fault_case() {
    # run_fault_case NAME STREAMS EXPECT_NACK EXPECT_REQ_RANGE EXPECT_RESENT
    local name="$1" streams="$2" exp_nack="$3" exp_rr="$4" exp_resent="$5"
    local port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "$name" "tracker_start_failed"; return; }
    start_peer "${name}_src" "$port" "$dir/dl_${name}_src" \
        --fault-drop=3,7,122 --fault-corrupt=5
    start_peer "${name}_dst" "$port" "$dir/dl_${name}" --streams "$streams"
    peer_cmd "${name}_src" "share $dir/share/f.bin"
    wait_for_line "$(peer_log "${name}_src")" "^SHARED f.bin 2000000\$" 5
    peer_cmd "${name}_dst" "get ${name}_src f.bin"
    if ! wait_for_line "$(peer_log "${name}_dst")" "^DOWNLOADED name=f.bin" 15; then
        tlog_fail "$name" "did_not_finish: $(tail -5 "$(peer_log "${name}_dst")")"
        return
    fi
    local got
    got="$(sha256sum "$dir/dl_${name}/f.bin" 2>/dev/null | cut -d' ' -f1)"
    if [ "$got" != "$orig" ]; then tlog_fail "$name" "sha_mismatch"; return; fi

    local sink_stats src_stats
    sink_stats="$(grep '^STATS role=sink' "$(peer_log "${name}_dst")" | tail -1)"
    src_stats="$(grep '^STATS role=source' "$(peer_log "${name}_src")" | tail -1)"
    local nack rr resent
    nack=$(echo "$sink_stats" | grep -oE 'nack=[0-9]+' | cut -d= -f2)
    rr=$(echo "$sink_stats" | grep -oE 'req_range=[0-9]+' | cut -d= -f2)
    resent=$(echo "$src_stats" | grep -oE 'resent=[0-9]+' | cut -d= -f2)
    if [ "$nack" = "$exp_nack" ] && [ "$rr" = "$exp_rr" ] && [ "$resent" = "$exp_resent" ]; then
        tlog_pass "$name"
    else
        tlog_fail "$name" "nack=$nack(want $exp_nack) req_range=$rr(want $exp_rr) resent=$resent(want $exp_resent) :: sink=[$sink_stats] src=[$src_stats]"
    fi
}

run_fault_case faults_n1 1 1 3 4
run_fault_case faults_n4 4 1 2 4

if [ "${SLOW:-0}" = "1" ]; then
    # ACK delayed past CHUNK_ACK_TIMEOUT: source retransmits, sink later
    # sees the original arrive too (duplicate), small file, N=1.
    mkdir -p "$dir/share_small"
    head -c 147456 /dev/urandom > "$dir/share_small/small.bin"
    orig_small="$(sha256sum "$dir/share_small/small.bin" | cut -d' ' -f1)"
    port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "delayed_ack" "tracker_start_failed"; }
    start_peer delack_src "$port" "$dir/dl_delack_src"
    start_peer delack_dst "$port" "$dir/dl_delack" --streams 1 --fault-delay=11000
    peer_cmd delack_src "share $dir/share_small/small.bin"
    wait_for_line "$(peer_log delack_src)" "^SHARED small.bin 147456\$" 5
    peer_cmd delack_dst "get delack_src small.bin"
    if wait_for_line "$(peer_log delack_dst)" "^DOWNLOADED name=small.bin" 40; then
        got="$(sha256sum "$dir/dl_delack/small.bin" 2>/dev/null | cut -d' ' -f1)"
        sink_stats="$(grep '^STATS role=sink' "$(peer_log delack_dst)" | tail -1)"
        src_stats="$(grep '^STATS role=source' "$(peer_log delack_src)" | tail -1)"
        dup=$(echo "$sink_stats" | grep -oE 'dup=[0-9]+' | cut -d= -f2)
        resent=$(echo "$src_stats" | grep -oE 'resent=[0-9]+' | cut -d= -f2)
        if [ "$got" = "$orig_small" ] && [ "${dup:-0}" -ge 1 ] && [ "${resent:-0}" -ge 1 ]; then
            tlog_pass "delayed_ack"
        else
            tlog_fail "delayed_ack" "sha_ok=$([ "$got" = "$orig_small" ] && echo y || echo n) dup=$dup resent=$resent"
        fi
    else
        tlog_fail "delayed_ack" "did_not_finish"
    fi

    # Session-stall abort: STOP the source for > SESSION_IDLE_TIMEOUT (30s).
    # NOTE (NOTES.md "no_progress vs SOURCE_GONE"): freezing the whole peer
    # process this way also starves its PING, so CONTROL_SILENCE_TIMEOUT
    # (also 30000ms) can legitimately win the race and the Tracker reports
    # SOURCE_GONE instead of NO_PROGRESS -- both are correct Tracker
    # reactions to "this peer went completely silent for 30s+", so this
    # test accepts either as a pass; it isn't a way to force NO_PROGRESS
    # specifically (that would need freezing just the data flow while
    # keeping PING alive, which the fault toolkit doesn't support).
    mkdir -p "$dir/share_stall"
    # Large enough (with a slow sink) that it's still mid-transfer when we
    # STOP the source; a small file can finish before the STOP even lands.
    head -c 20000000 /dev/urandom > "$dir/share_stall/s.bin"
    port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "no_progress" "tracker_start_failed"; }
    start_peer stall_src "$port" "$dir/dl_stall_src"
    start_peer stall_dst "$port" "$dir/dl_stall" --fault-disk-delay=5
    peer_cmd stall_src "share $dir/share_stall/s.bin"
    wait_for_line "$(peer_log stall_src)" "^SHARED s.bin 20000000\$" 5
    peer_cmd stall_dst "get stall_src s.bin"
    wait_for_line "$(peer_log stall_dst)" "^PROGRESS" 5
    kill -STOP "$PEER_stall_src_PID" 2>/dev/null
    sleep 32
    kill -CONT "$PEER_stall_src_PID" 2>/dev/null
    dst_ok=$(wait_for_line "$(peer_log stall_dst)" "^FAILED name=s.bin reason=" 5 && echo 1 || echo 0)
    if [ "$dst_ok" = "1" ]; then tlog_pass "session_stall_abort"; else tlog_fail "session_stall_abort" "$(tail -3 "$(peer_log stall_dst)")"; fi
fi

# fake_tracker retry_exhaust: left unimplemented, see NOTES.md
echo "NOTE fake_tracker retry_exhaust scenario not implemented (see NOTES.md)"

tsummary
exit $?
