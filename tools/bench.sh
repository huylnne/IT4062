#!/usr/bin/env bash
# tools/bench.sh — đo thông lượng thật trên localhost khi tải cùng 1 file
# với các giá trị --streams khác nhau (1, 2, 4, 8). Không cần sudo (khác
# tests/netem.sh); dùng để có số liệu kiểm chứng nhanh, không thay thế đo
# mạng thật (docs/BAO_CAO.md mục 7).
#
# Kịch bản "K người tải đồng thời từ 1 nguồn" (SESSIONS_PER_SOURCE) đã có
# sẵn và đã chạy ổn định nhiều lần trong tests/e2e_catalog.sh (kịch bản
# "busy_limit", chạy qua `make test`) — dùng lại test đó thay vì viết lại
# ở đây; số liệu thông lượng tổng hợp khi K=10 đã đo và ghi ở
# docs/BAO_CAO.md mục 4.2 (file 20 MB và 1 GB).
#
# Dùng:
#   tools/bench.sh [SIZE_MB]   # mặc định SIZE_MB=20

set -u
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"
# shellcheck source=tests/lib.sh
source tests/lib.sh

SIZE_MB="${1:-20}"
PORT=$(random_free_port)

[ -x bin/tracker ] && [ -x bin/peer ] || make >/dev/null

setup_tmp
FILE="$TEST_TMP/payload.bin"
head -c "$((SIZE_MB * 1024 * 1024))" /dev/urandom > "$FILE"
SIZE_BYTES=$(stat -c '%s' "$FILE")
FILE_BASENAME="$(basename "$FILE")"
echo "# File: $SIZE_BYTES byte (~${SIZE_MB} MiB), port=$PORT"

start_tracker "$PORT" || { echo "tracker không khởi động được" >&2; exit 1; }

mkdir -p "$TEST_TMP/dl_src"
start_peer src "$PORT" "$TEST_TMP/dl_src"
peer_cmd src "share $FILE"
wait_for_line "$(peer_log src)" "^SHARED" 5

median3() {
    python3 -c "import sys; v=sorted(float(x) for x in sys.argv[1:]); print(f'{v[1]:.3f}')" "$@"
}

printf '%-10s %-10s %-12s\n' "streams" "time(s)" "MB/s"
for s in 1 2 4 8; do
    times=()
    for i in 1 2 3; do
        name="r_${s}_${i}"
        mkdir -p "$TEST_TMP/dl_$name"
        start_peer "$name" "$PORT" "$TEST_TMP/dl_$name" --streams "$s"
        t0=$(date +%s.%N)
        peer_cmd "$name" "get src $FILE_BASENAME"
        if ! wait_for_line "$(peer_log "$name")" "^DOWNLOADED\|^FAILED" 60; then
            echo "$name: timeout" >&2; exit 1
        fi
        t1=$(date +%s.%N)
        if ! grep -q "^DOWNLOADED" "$(peer_log "$name")"; then
            echo "$name: FAILED -- $(tail -2 "$(peer_log "$name")")" >&2; exit 1
        fi
        times+=("$(python3 -c "print(f'{$t1 - $t0:.3f}')")")
    done
    med=$(median3 "${times[@]}")
    mbs=$(python3 -c "print(f'{$SIZE_BYTES/1048576/$med:.1f}')")
    printf '%-10s %-10s %-12s\n' "$s" "$med" "$mbs"
done
