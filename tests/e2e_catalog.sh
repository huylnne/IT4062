#!/usr/bin/env bash
# tests/e2e_catalog.sh — SPEC 10.3 e2e_catalog.sh gate (M2/M3).
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

setup_tmp
PORT=$((20000 + RANDOM % 20000))
start_tracker "$PORT" || { echo "FAIL tracker_start could_not_start"; echo "SUMMARY 0/1"; exit 1; }

# fake_peer protocol-adjacent catalog scenarios
for sc in share_errors share_list2000 search_case get_errors; do
    out="$("$FAKE_PEER_BIN" 127.0.0.1 "$PORT" "$sc" 2>&1)"
    if echo "$out" | grep -q "^PASS $sc"; then tlog_pass "$sc"; else tlog_fail "$sc" "$out"; fi
done

dir="$TEST_TMP"
mkdir -p "$dir/share_alice" "$dir/share_bob" "$dir/dl"
head -c 5000 /dev/urandom > "$dir/share_alice/shared.bin"
head -c 7000 /dev/urandom > "$dir/share_bob/shared.bin"

start_peer alice "$PORT" "$dir/dl_alice"
start_peer bob "$PORT" "$dir/dl_bob"

peer_cmd alice "share $dir/share_alice/shared.bin"
wait_for_line "$(peer_log alice)" "^SHARED shared.bin 5000\$" 5 && tlog_pass "alice_shares" || tlog_fail "alice_shares" "no SHARED line"

peer_cmd bob "list"
if wait_for_line "$(peer_log bob)" "^LIST_END 1\$" 5 && grep -q "^FILE alice 5000 shared.bin\$" "$(peer_log bob)"; then
    tlog_pass "bob_sees_alice_file"
else
    tlog_fail "bob_sees_alice_file" "$(tail -5 "$(peer_log bob)")"
fi

peer_cmd bob "search SHARED"
if wait_for_line "$(peer_log bob)" "^LIST_END 1\$" 5; then tlog_pass "search_uppercase_matches"; else tlog_fail "search_uppercase_matches" "no match"; fi

# unshare makes it disappear
peer_cmd alice "unshare shared.bin"
wait_for_line "$(peer_log alice)" "^UNSHARED shared.bin\$" 5
peer_cmd bob "list"
sleep 0.3
if tail -3 "$(peer_log bob)" | grep -q "^LIST_END 0\$"; then tlog_pass "unshare_removes_from_list"; else tlog_fail "unshare_removes_from_list" "$(tail -3 "$(peer_log bob)")"; fi

# two owners, same filename, both listed
peer_cmd alice "share $dir/share_alice/shared.bin"
wait_for_line "$(peer_log alice)" "^SHARED shared.bin 5000\$" 5
peer_cmd bob "share $dir/share_bob/shared.bin"
wait_for_line "$(peer_log bob)" "^SHARED shared.bin 7000\$" 5
peer_cmd alice "list"
sleep 0.3
if tail -5 "$(peer_log alice)" | grep -q "^LIST_END 2\$"; then tlog_pass "two_owners_same_filename"; else tlog_fail "two_owners_same_filename" "$(tail -5 "$(peer_log alice)")"; fi

# duplicate share -> ERR ALREADY_SHARED; bad filename -> ERR BAD_FILENAME
peer_cmd alice "share $dir/share_alice/shared.bin"
sleep 0.3
if tail -1 "$(peer_log alice)" | grep -q "already shared locally"; then
    tlog_pass "dup_share_local_reject"
else
    tlog_fail "dup_share_local_reject" "$(tail -1 "$(peer_log alice)")"
fi

# busy_limit: SESSIONS_PER_SOURCE (common/protocol.h) concurrent GETs from
# one source all start; the next one past the limit gets BUSY.
mkdir -p "$dir/share_src"
head -c 2000000 /dev/urandom > "$dir/share_src/busy.bin"
start_peer busy_src "$PORT" "$dir/dl_busy_src"
peer_cmd busy_src "share $dir/share_src/busy.bin"
wait_for_line "$(peer_log busy_src)" "^SHARED busy.bin 2000000\$" 5

for i in $(seq 1 10); do
    mkdir -p "$dir/dl_busy_$i"
    start_peer "busy_$i" "$PORT" "$dir/dl_busy_$i" --fault-disk-delay=50
    peer_cmd "busy_$i" "get busy_src busy.bin"
done
for i in $(seq 1 10); do
    wait_for_line "$(peer_log "busy_$i")" "^GET_STARTED" 5
done

mkdir -p "$dir/dl_busy_z"
start_peer busy_z "$PORT" "$dir/dl_busy_z"
peer_cmd busy_z "get busy_src busy.bin"
if wait_for_line "$(peer_log busy_z)" "^BUSY owner=busy_src\$" 5; then tlog_pass "busy_limit"; else tlog_fail "busy_limit" "$(tail -3 "$(peer_log busy_z)")"; fi

# kill -9 alice: her file should disappear from bob's view within ~2s,
# and a GET for it should then fail
kill -9 "$PEER_alice_PID" 2>/dev/null
sleep 1.5
peer_cmd bob "list"
sleep 0.3
if ! grep -q "FILE alice " <(tail -5 "$(peer_log bob)"); then tlog_pass "dead_peer_removed_from_catalog"; else tlog_fail "dead_peer_removed_from_catalog" "still listed"; fi

peer_cmd bob "get alice shared.bin"
sleep 0.5
if tail -1 "$(peer_log bob)" | grep -qE "ERR (NOT_FOUND|OWNER_OFFLINE)"; then
    tlog_pass "get_dead_owner_fails"
else
    tlog_fail "get_dead_owner_fails" "$(tail -1 "$(peer_log bob)")"
fi

tsummary
exit $?
