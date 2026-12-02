#!/usr/bin/env bash
# tests/e2e_channels.sh — SPEC 10.3 e2e_channels.sh gate (M5).
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

setup_tmp
dir="$TEST_TMP"
mkdir -p "$dir/share"
head -c 2000000 /dev/urandom > "$dir/share/f.bin"
orig="$(sha256sum "$dir/share/f.bin" | cut -d' ' -f1)"

for n in 1 2 4 8; do
    port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "streams_$n" "tracker_start_failed"; continue; }
    start_peer "src_$n" "$port" "$dir/dl_src_$n"
    start_peer "dst_$n" "$port" "$dir/dl_$n" --streams "$n"
    peer_cmd "src_$n" "share $dir/share/f.bin"
    wait_for_line "$(peer_log "src_$n")" "^SHARED f.bin 2000000\$" 5
    peer_cmd "dst_$n" "get src_$n f.bin"
    if wait_for_line "$(peer_log "dst_$n")" "^GET_STARTED tid=[0-9]* name=f.bin size=2000000 chunks=[0-9]* streams=$n\$" 5 \
       && wait_for_line "$(peer_log "dst_$n")" "^DOWNLOADED name=f.bin" 15; then
        got="$(sha256sum "$dir/dl_$n/f.bin" 2>/dev/null | cut -d' ' -f1)"
        [ "$got" = "$orig" ] && tlog_pass "streams_$n" || tlog_fail "streams_$n" "sha_mismatch"
    else
        tlog_fail "streams_$n" "did_not_finish: $(tail -3 "$(peer_log "dst_$n")")"
    fi
done

# streams threshold: just under 1 MiB forces N=1 even if 4 requested;
# exactly 1 MiB (and above) honors the requested N=4
{
    mkdir -p "$dir/share_thresh"
    head -c $((1048576 - 1)) /dev/urandom > "$dir/share_thresh/below.bin"
    head -c 1048576 /dev/urandom > "$dir/share_thresh/at.bin"
    port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "streams_threshold" "tracker_start_failed"; }
    start_peer th_src "$port" "$dir/dl_th_src"
    start_peer th_dst "$port" "$dir/dl_th"
    peer_cmd th_src "share $dir/share_thresh/below.bin"
    wait_for_line "$(peer_log th_src)" "^SHARED below.bin" 5
    peer_cmd th_src "share $dir/share_thresh/at.bin"
    wait_for_line "$(peer_log th_src)" "^SHARED at.bin" 5

    peer_cmd th_dst "get th_src below.bin"
    below_ok=$(wait_for_line "$(peer_log th_dst)" "name=below.bin .* streams=1\$" 5 && echo 1 || echo 0)
    wait_for_line "$(peer_log th_dst)" "^DOWNLOADED name=below.bin" 10

    peer_cmd th_dst "get th_src at.bin"
    at_ok=$(wait_for_line "$(peer_log th_dst)" "name=at.bin .* streams=4\$" 5 && echo 1 || echo 0)
    wait_for_line "$(peer_log th_dst)" "^DOWNLOADED name=at.bin" 10

    if [ "$below_ok" = "1" ] && [ "$at_ok" = "1" ]; then
        tlog_pass "streams_threshold"
    else
        tlog_fail "streams_threshold" "below_ok=$below_ok at_ok=$at_ok"
    fi
}

# --fault-close-channel: source closes one data channel mid-transfer; the
# downloader must report CHANNEL_LOST, the source SENT_ABORTED, and -
# crucially - the CONTROL channel must be unaffected (list/status still work)
{
    mkdir -p "$dir/share_fc"
    head -c 2000000 /dev/urandom > "$dir/share_fc/fc.bin"
    port=$((20000 + RANDOM % 20000))
    start_tracker "$port" || { tlog_fail "fault_close_channel" "tracker_start_failed"; }
    start_peer fc_src "$port" "$dir/dl_fc_src" --fault-close-channel=2
    start_peer fc_dst "$port" "$dir/dl_fc"
    peer_cmd fc_src "share $dir/share_fc/fc.bin"
    wait_for_line "$(peer_log fc_src)" "^SHARED fc.bin 2000000\$" 5
    peer_cmd fc_dst "get fc_src fc.bin"
    dst_ok=$(wait_for_line "$(peer_log fc_dst)" "reason=CHANNEL_LOST" 10 && echo 1 || echo 0)
    src_ok=$(wait_for_line "$(peer_log fc_src)" "^SENT_ABORTED" 5 && echo 1 || echo 0)
    peer_cmd fc_dst "status"
    status_ok=$(wait_for_line "$(peer_log fc_dst)" "^STATUS tracker=READY" 3 && echo 1 || echo 0)
    if [ "$dst_ok" = "1" ] && [ "$src_ok" = "1" ] && [ "$status_ok" = "1" ]; then
        tlog_pass "fault_close_channel"
    else
        tlog_fail "fault_close_channel" "dst_ok=$dst_ok src_ok=$src_ok status_ok=$status_ok"
    fi
}

# fake_peer scenarios: channel_lost, data_join_bad_token
port=$((20000 + RANDOM % 20000))
start_tracker "$port" || { tlog_fail "fakepeer_tracker_start" "failed"; }
out="$("$FAKE_PEER_BIN" 127.0.0.1 "$port" data_join_bad_token 2>&1)"
if echo "$out" | grep -q "^PASS data_join_bad_token"; then tlog_pass "data_join_bad_token"; else tlog_fail "data_join_bad_token" "$out"; fi

tsummary
exit $?
