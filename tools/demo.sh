#!/usr/bin/env bash
# tools/demo.sh — tự động chạy kịch bản demo trong docs/HUONG_DAN_DEMO.md
# mục 0, dùng tmux để gõ sẵn lệnh vào 3 pane (Tracker, alice, bob) thay vì
# gõ tay. Script chỉ gõ lệnh và chờ; người trình bày vẫn ngồi xem/giải
# thích từng bước như demo thật.
#
# Dùng:
#   tools/demo.sh menu             # (khuyên dùng khi demo cho thầy) chỉ
#                                   # khởi động tracker/alice/bob, rồi hiện
#                                   # MENU chọn từng bước bằng tay — tự
#                                   # quyết định tốc độ, không tự chạy hết
#   tools/demo.sh                  # kịch bản mặc định (basic), TỰ CHẠY hết
#                                   # một mạch mục 0.1-0.4 của HUONG_DAN_DEMO.md
#   tools/demo.sh faults           # thêm kịch bản fault-injection (mục 0.4/4)
#   tools/demo.sh reconnect        # thêm kịch bản Tracker mất kết nối (mục 4 bước 5)
#   tools/demo.sh all              # chạy nối tiếp cả 3 kịch bản trên
#   tools/demo.sh --file PATH      # dùng file thật của bạn thay vì file sinh tự động
#   tools/demo.sh --size-mb N      # cỡ file sinh tự động (mặc định 5 MiB);
#                                   # ví dụ demo file lớn: --size-mb 1536 (~1.5 GiB,
#                                   # MAX_FILE_SIZE của giao thức là 2 GiB, mục 4.3)
#   tools/demo.sh --attach         # (mặc định) attach vào tmux để xem trực tiếp
#   tools/demo.sh --no-attach      # chỉ chạy nền, tự xem bằng `tmux attach -t btl-demo`
#
# File demo (tự sinh hoặc --file) và bản tải về cùng nằm trong 1 thư mục
# tạm dưới chính thư mục repo (ổ đĩa thật), KHÔNG dùng /tmp mặc định của
# Linux vì /tmp thường là tmpfs (RAM) — file demo vài GB + bản tải về sẽ
# chiếm gấp đôi dung lượng đó trong RAM, dễ làm máy ì hoặc hết bộ nhớ.
#
# Yêu cầu: đã `make` xong (bin/tracker, bin/peer tồn tại), có tmux.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

SESSION="btl-demo"
PORT="${DEMO_PORT:-9500}"
WORKDIR="$(mktemp -d "${DEMO_WORKDIR:-$REPO_ROOT}/.demo-XXXXXX")"
DEMO_FILE=""
SIZE_MB=5
ATTACH=1
SCENARIO="basic"
STEP_PAUSE="${DEMO_STEP_PAUSE:-1.5}"   # giây chờ giữa các lệnh để người xem kịp đọc
MAX_SIZE_MB=1900                        # MAX_FILE_SIZE giao thức = 2 GiB (common/protocol.h), chừa khoảng cách

usage() { sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }

while [ $# -gt 0 ]; do
    case "$1" in
        basic|faults|reconnect|all|menu) SCENARIO="$1" ;;
        --file) DEMO_FILE="$2"; shift ;;
        --size-mb) SIZE_MB="$2"; shift ;;
        --attach) ATTACH=1 ;;
        --no-attach) ATTACH=0 ;;
        -h|--help) usage ;;
        *) echo "Không hiểu tham số: $1" >&2; usage ;;
    esac
    shift
done

command -v tmux >/dev/null 2>&1 || { echo "Cần cài tmux." >&2; exit 1; }

if [ ! -x bin/tracker ] || [ ! -x bin/peer ]; then
    echo "==> bin/tracker hoặc bin/peer chưa có, chạy make trước..."
    make >/dev/null
fi

if [ -z "$DEMO_FILE" ]; then
    if [ "$SIZE_MB" -gt "$MAX_SIZE_MB" ]; then
        echo "==> --size-mb $SIZE_MB vượt giới hạn giao thức (MAX_FILE_SIZE=2 GiB, common/protocol.h), hạ xuống ${MAX_SIZE_MB}" >&2
        SIZE_MB="$MAX_SIZE_MB"
    fi
    DEMO_FILE="$WORKDIR/demo_file.bin"
    avail_kb=$(df -Pk "$WORKDIR" | awk 'NR==2{print $4}')
    need_kb=$(( SIZE_MB * 1024 * 2 ))  # x2: file gốc + bản tải về cùng thư mục
    if [ "$avail_kb" -lt "$need_kb" ]; then
        echo "Không đủ dung lượng đĩa ở $WORKDIR để sinh file ${SIZE_MB}MiB (cần gấp đôi cho bản tải về)." >&2
        exit 1
    fi
    echo "==> Đang sinh file demo ngẫu nhiên ${SIZE_MB} MiB (có thể mất vài giây với file lớn)..."
    head -c "$((SIZE_MB * 1024 * 1024))" /dev/urandom > "$DEMO_FILE"
    echo "==> Đã sinh file demo ngẫu nhiên: $DEMO_FILE ($(stat -c '%s' "$DEMO_FILE") byte)"
else
    DEMO_FILE="$(readlink -f "$DEMO_FILE")"
    [ -f "$DEMO_FILE" ] || { echo "Không thấy file: $DEMO_FILE" >&2; exit 1; }
    echo "==> Dùng file demo thật: $DEMO_FILE ($(stat -c '%s' "$DEMO_FILE") byte)"
fi
DEMO_FILE_BASENAME="$(basename "$DEMO_FILE")"

# Vài file nhỏ phụ (không phải file demo chính) để minh hoạ share NHIỀU
# file cùng lúc, cho catalog (shares/list) có nhiều dòng thay vì chỉ 1.
EXTRA_FILE_1="$WORKDIR/notes.txt"
EXTRA_FILE_2="$WORKDIR/report.pdf"
EXTRA_FILE_3="$WORKDIR/photo.jpg"
echo "Demo notes — danh sach file nho de minh hoa catalog." > "$EXTRA_FILE_1"
head -c 200000 /dev/urandom > "$EXTRA_FILE_2"
head -c 500000 /dev/urandom > "$EXTRA_FILE_3"
EXTRA_FILE_1_BASENAME="$(basename "$EXTRA_FILE_1")"
EXTRA_FILE_2_BASENAME="$(basename "$EXTRA_FILE_2")"
EXTRA_FILE_3_BASENAME="$(basename "$EXTRA_FILE_3")"

DL_ALICE="$WORKDIR/dl_alice"
DL_BOB="$WORKDIR/dl_bob"
mkdir -p "$DL_ALICE" "$DL_BOB"

tmux kill-session -t "$SESSION" 2>/dev/null || true
pkill -f "bin/tracker --port $PORT" 2>/dev/null || true

echo "==> Thư mục làm việc demo: $WORKDIR"
echo "==> Tạo tmux session '$SESSION' (4 pane: tracker / control (lệnh shell) / alice / bob)"

tmux new-session -d -s "$SESSION" -n demo -x 220 -y 50
tmux set-option -t "$SESSION" mouse on
tmux split-window -h -t "$SESSION:demo"
tmux split-window -v -t "$SESSION:demo.1"
tmux split-window -v -t "$SESSION:demo.0"
tmux select-layout -t "$SESSION:demo" tiled

PANE_TRACKER="$SESSION:demo.0"
PANE_CONTROL="$SESSION:demo.1"
PANE_ALICE="$SESSION:demo.2"
PANE_BOB="$SESSION:demo.3"

tmux select-pane -t "$PANE_TRACKER" -T tracker
tmux select-pane -t "$PANE_CONTROL" -T control
tmux select-pane -t "$PANE_ALICE" -T alice
tmux select-pane -t "$PANE_BOB" -T bob
tmux send-keys -t "$PANE_CONTROL" "cd '$REPO_ROOT'" Enter

# type_cmd PANE "command text" — gõ 1 dòng lệnh vào pane rồi Enter, có
# chờ STEP_PAUSE để output kịp in ra trước khi gõ lệnh tiếp theo.
type_cmd() {
    local pane="$1" cmd="$2"
    tmux send-keys -t "$pane" "$cmd" Enter
    sleep "$STEP_PAUSE"
}

say() { echo; echo "## $*"; echo; }

# wait_download PANE [TIMEOUT_SECS] — chờ tới khi pane đó in ra DOWNLOADED
# hoặc FAILED (dò bằng tmux capture-pane, không cần file log riêng); cần
# cho file demo lớn vì thời gian tải không còn là vài giây cố định.
wait_download() {
    local pane="$1" timeout="${2:-180}"
    local waited=0
    while [ "$waited" -lt "$((timeout * 5))" ]; do
        if tmux capture-pane -t "$pane" -p | grep -qE "^DOWNLOADED|^FAILED"; then
            return 0
        fi
        sleep 0.2
        waited=$((waited + 1))
    done
    echo "!! Chờ DOWNLOADED/FAILED ở pane $pane quá ${timeout}s, có thể file quá lớn hoặc có lỗi — kiểm tra lại." >&2
    return 1
}

say "Bước 1 — khởi động Tracker (pane trái trên)"
type_cmd "$PANE_TRACKER" "cd '$REPO_ROOT' && bin/tracker --port $PORT"
sleep 1

say "Bước 2 — alice và bob cùng khởi động peer"
type_cmd "$PANE_ALICE" "cd '$REPO_ROOT' && bin/peer --tracker 127.0.0.1:$PORT --user alice --dl '$DL_ALICE'"
type_cmd "$PANE_BOB"   "cd '$REPO_ROOT' && bin/peer --tracker 127.0.0.1:$PORT --user bob --dl '$DL_BOB'"
sleep 1

run_basic() {
    say "0.1 — Tracker giữ thông tin file (share / shares / unshare / share lại)"
    type_cmd "$PANE_ALICE" "share $DEMO_FILE"
    type_cmd "$PANE_ALICE" "shares"
    type_cmd "$PANE_ALICE" "unshare $DEMO_FILE_BASENAME"
    type_cmd "$PANE_ALICE" "share $DEMO_FILE"

    say "0.2 — Tìm file, trả về danh sách nguồn (list / search)"
    type_cmd "$PANE_BOB" "list"
    type_cmd "$PANE_BOB" "search $DEMO_FILE_BASENAME"
    type_cmd "$PANE_BOB" "search KHONGTONTAI"

    say "0.3 + 0.4 — Điều phối truyền file + truyền đúng và đủ (get, rồi so SHA-256)"
    type_cmd "$PANE_BOB" "get alice $DEMO_FILE_BASENAME"
    wait_download "$PANE_BOB"
    tmux send-keys -t "$PANE_CONTROL" "sha256sum '$DEMO_FILE' '$DL_BOB/$DEMO_FILE_BASENAME'" Enter
    sleep 1
}

run_faults() {
    say "Fault-injection — dừng alice, chạy lại kèm --fault-drop/--fault-corrupt"
    type_cmd "$PANE_ALICE" "quit"
    sleep 1
    type_cmd "$PANE_ALICE" "cd '$REPO_ROOT' && bin/peer --tracker 127.0.0.1:$PORT --user alice --dl '$DL_ALICE' --fault-drop=3,7 --fault-corrupt=15"
    type_cmd "$PANE_ALICE" "share $DEMO_FILE"

    type_cmd "$PANE_BOB" "quit"
    sleep 1
    type_cmd "$PANE_BOB" "cd '$REPO_ROOT' && bin/peer --tracker 127.0.0.1:$PORT --user bob --dl '$DL_BOB'"
    type_cmd "$PANE_BOB" "list"
    type_cmd "$PANE_BOB" "get alice $DEMO_FILE_BASENAME"
    wait_download "$PANE_BOB"
    tmux send-keys -t "$PANE_CONTROL" "sha256sum '$DEMO_FILE' '$DL_BOB/$DEMO_FILE_BASENAME'" Enter
    sleep 1
}

run_reconnect() {
    say "Reconnect — tải lại rồi tắt/bật Tracker giữa chừng"
    type_cmd "$PANE_BOB" "get alice $DEMO_FILE_BASENAME"
    sleep 0.5
    tmux send-keys -t "$PANE_TRACKER" C-c
    sleep 1
    tmux send-keys -t "$PANE_TRACKER" "bin/tracker --port $PORT" Enter
    sleep 6
}

run_menu() {
    local menu_script="$WORKDIR/menu.sh"
    cat > "$menu_script" <<MENUEOF
#!/usr/bin/env bash
# Menu điều khiển demo — sinh tự động bởi tools/demo.sh, chạy trong pane
# "control". Chọn số rồi Enter; mỗi lựa chọn gửi đúng lệnh vào pane
# alice/bob tương ứng, bạn tự quyết định lúc nào bấm bước tiếp theo.
PORT=$PORT
DEMO_FILE=$(printf '%q' "$DEMO_FILE")
DEMO_FILE_BASENAME=$(printf '%q' "$DEMO_FILE_BASENAME")
EXTRA_FILE_1=$(printf '%q' "$EXTRA_FILE_1")
EXTRA_FILE_2=$(printf '%q' "$EXTRA_FILE_2")
EXTRA_FILE_3=$(printf '%q' "$EXTRA_FILE_3")
DL_ALICE=$(printf '%q' "$DL_ALICE")
DL_BOB=$(printf '%q' "$DL_BOB")
REPO_ROOT=$(printf '%q' "$REPO_ROOT")
PANE_TRACKER=$(printf '%q' "$PANE_TRACKER")
PANE_ALICE=$(printf '%q' "$PANE_ALICE")
PANE_BOB=$(printf '%q' "$PANE_BOB")

to_alice() { tmux send-keys -t "\$PANE_ALICE" "\$1" Enter; }
to_bob()   { tmux send-keys -t "\$PANE_BOB" "\$1" Enter; }
pause() { echo; read -rp ">>> Đã gửi lệnh, xem pane alice/bob rồi Enter để quay lại menu... "; }

while true; do
clear
cat <<'MENU'
======================= MENU DEMO =======================
 1) alice: share file                 (yêu cầu 1 — Tracker giữ catalog)
 2) alice: shares (xem lại catalog)
 3) alice: unshare rồi share lại      (catalog cập nhật real-time)
 4) bob:   list                       (yêu cầu 2 — xem toàn bộ)
 5) bob:   search đúng tên
 6) bob:   search tên không tồn tại   (LIST_END 0)
 7) bob:   get alice <file>           (yêu cầu 3 — relay qua Tracker)
 8) so sánh sha256sum 2 file          (yêu cầu 4 — đúng và đủ)
 9) bob:   cancel (giữa lúc đang tải) — tình huống hủy tải
10) alice: unshare NGAY lúc bob đang tải — tình huống SOURCE_GONE
11) restart alice kèm --fault-drop/--fault-corrupt rồi share lại
12) tắt Tracker (Ctrl-C) rồi bật lại  — demo tự nối lại
13) chạy make test (unit + e2e, trong pane này)
14) N người tải đồng thời từ alice (tự nhập N, minh hoạ SESSIONS_PER_SOURCE)
15) alice: share NHIỀU file cùng lúc rồi xem catalog (nhiều dòng SHARE_ENTRY)
 0) thoát menu (không tắt tmux)
===========================================================
MENU
    read -rp "Chọn số: " choice
    case "\$choice" in
        1) to_alice "share \$DEMO_FILE"; pause ;;
        2) to_alice "shares"; pause ;;
        3) to_alice "unshare \$DEMO_FILE_BASENAME"; to_alice "share \$DEMO_FILE"; pause ;;
        4) to_bob "list"; pause ;;
        5) to_bob "search \$DEMO_FILE_BASENAME"; pause ;;
        6) to_bob "search KHONGTONTAI"; pause ;;
        7)
            to_alice "share \$DEMO_FILE"; sleep 0.3
            to_bob "get alice \$DEMO_FILE_BASENAME"
            echo "Đang tải... (file lớn có thể mất một lúc, PROGRESS đang chạy ở pane bob)"
            for _ in \$(seq 1 1800); do
                tmux capture-pane -t "\$PANE_BOB" -p | grep -qE "^DOWNLOADED|^FAILED" && break
                sleep 0.2
            done
            pause ;;
        8) sha256sum "\$DEMO_FILE" "\$DL_BOB/\$DEMO_FILE_BASENAME" 2>/dev/null || echo "(chưa có file tải về — chạy bước 7 trước)"; pause ;;
        9)
            to_alice "share \$DEMO_FILE"; sleep 0.3
            to_bob "get alice \$DEMO_FILE_BASENAME"
            sleep 1
            if tmux capture-pane -t "\$PANE_BOB" -p | grep -qE "^DOWNLOADED|^FAILED"; then
                echo "(Tải xong quá nhanh để minh hoạ cancel — chạy demo.sh với --size-mb lớn hơn)"
            else
                to_bob "cancel"
            fi
            pause ;;
        10)
            to_alice "share \$DEMO_FILE"; sleep 0.3
            to_bob "get alice \$DEMO_FILE_BASENAME"
            sleep 1
            if tmux capture-pane -t "\$PANE_BOB" -p | grep -qE "^DOWNLOADED|^FAILED"; then
                echo "(Tải xong quá nhanh để minh hoạ SOURCE_GONE — chạy demo.sh với --size-mb lớn hơn)"
            else
                to_alice "unshare \$DEMO_FILE_BASENAME"
                sleep 1
                to_alice "share \$DEMO_FILE"
                echo "(alice đã share lại file để các bước khác dùng tiếp được)"
            fi
            pause ;;
        11)
            to_alice "quit"; sleep 1
            to_alice "cd \$REPO_ROOT && bin/peer --tracker 127.0.0.1:\$PORT --user alice --dl \$DL_ALICE --fault-drop=3,7 --fault-corrupt=15"
            sleep 1
            to_alice "share \$DEMO_FILE"
            pause ;;
        12)
            tmux send-keys -t "\$PANE_TRACKER" C-c
            sleep 1
            tmux send-keys -t "\$PANE_TRACKER" "bin/tracker --port \$PORT" Enter
            pause ;;
        13) ( cd "\$REPO_ROOT" && make test ) 2>&1 | tail -30; pause ;;
        14)
            to_alice "share \$DEMO_FILE"; sleep 0.3
            read -rp "Nhập N (Enter = 10, có thể thử N=11 hoặc 12 để thấy BUSY): " nn
            nn="\${nn:-10}"
            echo ">>> Lưu ý: alice đang phải vừa giữ phiên demo chính, vừa phục vụ \$nn người tải này."
            "\$REPO_ROOT/tools/demo_concurrent.sh" "\$PORT" alice "\$DEMO_FILE_BASENAME" "\$nn"
            pause ;;
        15)
            to_alice "share \$DEMO_FILE"; sleep 0.3
            to_alice "share \$EXTRA_FILE_1"; sleep 0.3
            to_alice "share \$EXTRA_FILE_2"; sleep 0.3
            to_alice "share \$EXTRA_FILE_3"; sleep 0.3
            to_alice "shares"
            pause ;;
        0) break ;;
        *) echo "Không hiểu lựa chọn"; sleep 1 ;;
    esac
done
MENUEOF
    chmod +x "$menu_script"
    tmux send-keys -t "$PANE_CONTROL" "bash '$menu_script'" Enter
}

case "$SCENARIO" in
    basic) run_basic ;;
    faults) run_basic; run_faults ;;
    reconnect) run_basic; run_reconnect ;;
    all) run_basic; run_faults; run_reconnect ;;
    menu) run_menu ;;
esac

say "Xong kịch bản '$SCENARIO'. Workdir: $WORKDIR (file/.part/dl_* nằm ở đây)"
echo "Dọn dẹp sau khi demo xong (đặc biệt với file lớn, tránh chiếm ổ đĩa):"
echo "  rm -rf '$WORKDIR'"
echo "Gõ 'quit' ở từng pane peer, Ctrl-C ở pane tracker để dừng, hoặc:"
echo "  tmux kill-session -t $SESSION"

if [ "$SCENARIO" = "menu" ]; then
    tmux select-pane -t "$PANE_CONTROL"
fi

if [ "$ATTACH" -eq 1 ]; then
    tmux attach -t "$SESSION"
else
    echo "Chạy nền. Xem bằng: tmux attach -t $SESSION"
fi
