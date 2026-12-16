#!/usr/bin/env bash
# tools/demo_concurrent.sh PORT OWNER FILE_BASENAME [N]
#
# Cho N người tải (mặc định 10) cùng tải 1 file từ OWNER, trên tracker
# đang chạy sẵn ở 127.0.0.1:PORT (KHÔNG tự khởi động tracker/owner — phải
# có sẵn, owner phải đã `share` đúng FILE_BASENAME trước khi gọi script
# này). Minh hoạ giới hạn SESSIONS_PER_SOURCE (common/protocol.h): N <= K
# thì tất cả DOWNLOADED, N > K thì phần dư nhận BUSY — cả hai đều là kết
# quả ĐÚNG, không phải lỗi.
#
# Mỗi peer chỉ cần gửi đúng 1 lệnh "get" rồi đợi, nên không cần cơ chế
# stdin tương tác (mkfifo/exec {fd}): toàn bộ input ghi sẵn vào 1 pipe
# tĩnh (`printf ... | bin/peer ...`).
#
# Username peer luôn >= 3 ký tự ("dl01", "dl02", ... không phải "c1",
# "c2"): USER_MIN_LEN trong common/validate.c là 3 — 1 lần viết thử với
# tên 2 ký tự ("c1".."c9") đã khiến JOIN bị tracker từ chối (BAD_USERNAME)
# và peer chỉ in chung chung "could not connect/join tracker", trông y
# hệt lỗi kết nối/concurrency trong khi thật ra chỉ là tên quá ngắn.

set -u
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

PORT="${1:?cần PORT}"
OWNER="${2:?cần OWNER (ai đang share file)}"
FILE_BASENAME="${3:?cần tên file (đã share)}"
N="${4:-10}"

WORKDIR="$(mktemp -d "$REPO_ROOT/.demo-conc-XXXXXX")"
PIDS=()
cleanup() { kill "${PIDS[@]}" 2>/dev/null || true; }
trap cleanup EXIT

name_of() { printf 'dl%02d' "$1"; }

echo "==> Khởi động $N peer, mỗi peer tự gửi 'get $OWNER $FILE_BASENAME' ..."
for i in $(seq 1 "$N"); do
    name="$(name_of "$i")"
    mkdir -p "$WORKDIR/dl_$name"
    ( printf 'get %s %s\n' "$OWNER" "$FILE_BASENAME"; sleep 120 ) \
        | bin/peer --tracker "127.0.0.1:$PORT" --user "$name" --dl "$WORKDIR/dl_$name" \
          > "$WORKDIR/$name.log" 2>&1 &
    PIDS+=("$!")
done

t0=$(date +%s.%N)
ok=0; busy=0; other=0
for i in $(seq 1 "$N"); do
    name="$(name_of "$i")"
    waited=0
    while [ "$waited" -lt 300 ]; do  # tối đa 60s mỗi peer (300 * 0.2s)
        grep -qE "^DOWNLOADED|^BUSY|^FAILED" "$WORKDIR/$name.log" 2>/dev/null && break
        sleep 0.2
        waited=$((waited + 1))
    done
    if grep -q "^DOWNLOADED" "$WORKDIR/$name.log" 2>/dev/null; then ok=$((ok + 1))
    elif grep -q "^BUSY" "$WORKDIR/$name.log" 2>/dev/null; then busy=$((busy + 1))
    else other=$((other + 1)); fi
done
t1=$(date +%s.%N)
total=$(python3 -c "print(f'{$t1 - $t0:.2f}')" 2>/dev/null || echo "?")

echo
echo "================ Kết quả: $N người tải đồng thời từ $OWNER ================"
for i in $(seq 1 "$N"); do
    name="$(name_of "$i")"
    printf '  %-6s %s\n' "$name" "$(tail -1 "$WORKDIR/$name.log" 2>/dev/null)"
done
echo "-----------------------------------------------------------------------"
echo "  DOWNLOADED=$ok  BUSY=$busy  khác/timeout=$other   (tổng thời gian ${total}s)"
echo "  (SESSIONS_PER_SOURCE trong common/protocol.h quyết định K; N > K thì"
echo "   phần dư nhận BUSY là ĐÚNG hành vi, không phải lỗi)"

cleanup
rm -rf "$WORKDIR"
