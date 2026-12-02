#!/usr/bin/env bash
# tests/e2e_join.sh — SPEC 10.3 e2e_join.sh gate (M1).
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

setup_tmp
PORT=$((20000 + RANDOM % 20000))
start_tracker "$PORT" || { echo "FAIL tracker_start could_not_start"; echo "SUMMARY 0/1"; exit 1; }

SCENARIOS="join_ok join_bad_name join_dup join_twice cmd_before_join bad_magic bad_version unknown_type huge_length bad_crc slow_bytes quit list_empty"
if [ "${SLOW:-0}" = "1" ]; then
    SCENARIOS="$SCENARIOS partial_frame"
fi

for sc in $SCENARIOS; do
    out="$("$FAKE_PEER_BIN" 127.0.0.1 "$PORT" "$sc" 2>&1)"
    if echo "$out" | grep -q "^PASS $sc"; then
        tlog_pass "$sc"
    else
        tlog_fail "$sc" "$out"
    fi
done

# three parallel joins with distinct names, using the real peer binary
pardir="$TEST_TMP/par"
mkdir -p "$pardir"
par_ok=1
par_pids=()
for n in 1 2 3; do
    "$PEER_BIN" --tracker "127.0.0.1:$PORT" --user "paruser$n" --dl "$pardir/dl$n" --exit-when-idle <<< $'quit\n' \
        > "$pardir/out$n.log" 2>&1 &
    par_pids+=($!)
done
wait "${par_pids[@]}"
for n in 1 2 3; do
    grep -q "^READY user=paruser$n$" "$pardir/out$n.log" || par_ok=0
done
if [ "$par_ok" = "1" ]; then tlog_pass "parallel_joins"; else tlog_fail "parallel_joins" "not all three READY"; fi

# Tracker still alive after huge_length, and memory did not balloon
rss_before=$(awk '/VmRSS/{print $2}' /proc/"$TRACKER_PID"/status 2>/dev/null || echo 0)
"$FAKE_PEER_BIN" 127.0.0.1 "$PORT" huge_length >/dev/null 2>&1
sleep 0.2
if kill -0 "$TRACKER_PID" 2>/dev/null; then tlog_pass "tracker_alive_after_huge_length"; else tlog_fail "tracker_alive_after_huge_length" "tracker died"; fi
rss_after=$(awk '/VmRSS/{print $2}' /proc/"$TRACKER_PID"/status 2>/dev/null || echo 0)
delta=$(( rss_after - rss_before ))
if [ "$delta" -le 2048 ]; then tlog_pass "tracker_rss_stable"; else tlog_fail "tracker_rss_stable" "delta=${delta}KB"; fi

tsummary
exit $?
