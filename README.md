# BTL IT4062 — chia sẻ file qua Tracker (SPEC v2)

Tracker điều phối (relay thuần, không P2P) + Peer đa luồng ghi đĩa (1 luồng
ghi/phiên tải). C11, POSIX sockets, `poll()`. Giao thức đầy đủ nằm trong
`SPEC v2` (tài liệu đặc tả của dự án); `NOTES.md` ghi mọi chỗ cài đặt phải
tự quyết định hoặc còn thiếu.

## Build

```sh
make clean && make
```

Build ra `bin/tracker`, `bin/peer`, `tests/unit_test`, `tests/fake_peer`,
`tests/fake_tracker`. (`bin/` thay vì đặt thẳng `./tracker`, `./peer` ở gốc
repo vì đã có thư mục nguồn `tracker/`, `peer/` cùng tên — xem NOTES.md.)

Cờ biên dịch: `-std=c11 -Wall -Wextra -Werror -O2 -g -D_GNU_SOURCE
-D_FILE_OFFSET_BITS=64`, liên kết `-pthread`. Không cảnh báo nào được phép.

## Chạy Tracker

```sh
bin/tracker --port 9000
```

In `TRACKER_READY port=9000` khi đã sẵn sàng. Dừng bằng Ctrl-C (SIGINT)
hoặc SIGTERM.

## Chạy Peer

```sh
bin/peer --tracker 127.0.0.1:9000 --user alice --dl ./download
```

Tham số: `--tracker HOST:PORT` (bắt buộc), `--user NAME` (bắt buộc, 3-32
ký tự `[A-Za-z0-9_]`), `--dl DIR` (mặc định `download/`), `--streams N`
(N thuộc {0,1,2,4,8}, 0 là mặc định), `--exit-when-idle` (thoát khi hết
lệnh và hết phiên thay vì chạy mãi).

Peer đọc lệnh từ stdin, mỗi dòng một lệnh:

| Lệnh | Ý nghĩa |
|---|---|
| `share <đường dẫn>` | công bố file (tên = phần sau dấu `/` cuối) |
| `unshare <tên>` | ngừng chia sẻ |
| `shares` | liệt kê file đang chia sẻ cục bộ |
| `list` | liệt kê toàn bộ catalog của Tracker |
| `search <từ khoá>` | tìm theo một phần tên, không phân biệt hoa thường |
| `get <chủ file> <tên>` | tải về, tên có thể chứa khoảng trắng |
| `cancel` | huỷ lượt tải đang chạy |
| `status` | trạng thái kết nối Tracker, phiên tải, số phiên gửi |
| `quit` | thoát |

Tuỳ chọn gây lỗi (chỉ để kiểm thử, xem SPEC 8.3): `--fault-drop=3,7`,
`--fault-corrupt=5` (phía nguồn), `--fault-delay=MS`,
`--fault-disk-delay=MS` (phía người tải), `--fault-close-channel=C`
(phía nguồn). Biến môi trường `PEER_FIXED_WINDOW=W` buộc nguồn dùng cửa
sổ cố định W, bỏ qua rwnd (dùng để so sánh trong `tests/netem.sh`).

## Ví dụ một phiên chia sẻ và tải

Terminal 1:

```sh
bin/tracker --port 9000
```

Terminal 2 (alice chia sẻ một file):

```sh
$ bin/peer --tracker 127.0.0.1:9000 --user alice --dl dl_alice
READY user=alice
share /path/to/report.pdf
SHARED report.pdf 2048576
```

Terminal 3 (bob tải về):

```sh
$ bin/peer --tracker 127.0.0.1:9000 --user bob --dl dl_bob
READY user=bob
list
FILE alice 2048576 report.pdf
LIST_END 1
get alice report.pdf
GET_STARTED tid=1 name=report.pdf size=2048576 chunks=126 streams=1
PROGRESS name=report.pdf pct=42 chunks=53/126 rate_mbs=8.1
DOWNLOADED name=report.pdf as=report.pdf bytes=2048576 sha256=<64 hex chars>
```

File tải về nằm ở `dl_bob/report.pdf`; terminal 2 in thêm
`SEND_START tid=1 name=report.pdf requester=bob streams=1`, rồi
`STATS role=source ...` và `SENT_OK tid=1 name=report.pdf` khi xong.

## Test

```sh
make test              # unit test + mọi tests/e2e_*.sh (nhanh, < 60s)
SLOW=1 make test        # thêm các bước chờ hết giờ thật (PARTIAL_FRAME_TIMEOUT,
                         # PEER_SILENCE_TIMEOUT, SESSION_IDLE_TIMEOUT, ...)
make asan && make test-asan   # build lại với ASan/UBSan rồi chạy lại mọi test
```

`tests/netem.sh` (mạng xấu qua `tc netem` trên `lo`, so sánh cửa sổ cố
định W=8 với RWND 1 và 4 kênh) cần quyền root và không nằm trong
`make test`:

```sh
sudo tests/netem.sh
```

**Tình trạng netem.sh:** đã viết theo đúng mô tả SPEC 10.3 nhưng **chưa
chạy được trong môi trường cài đặt** vì không có quyền root không tương
tác (`sudo -n` báo "interactive authentication is required"). Xem
NOTES.md mục "netem.sh profile values" và "Not run".

## Cấu trúc

| Thư mục | Nội dung |
|---|---|
| `common/` | `protocol.h` (mọi hằng số/mã loại/mã lỗi), `frame` (mã hoá/giải mã header, bộ đệm nhận tách frame), `crc32`, `sha256`, `validate`, `util` (hàng đợi byte, gom REQ_RANGE, đặt tên không ghi đè) |
| `tracker/` | `main.c` (vòng `poll()` một luồng), `conn` (bảng kết nối), `catalog`, `session` (bảng phiên, DATA_JOIN, đóng/huỷ phiên), `handlers` (JOIN/SHARE/.../GET, relay dữ liệu, backpressure) |
| `peer/` | `main.c` (vòng `poll()` chính), `cli` (lệnh người dùng), `link` (kênh điều khiển, hàng đợi lệnh chờ, PING, nối lại), `shares`, `upload` (nguồn), `download` (người tải), `writer` (luồng ghi đĩa duy nhất, pthread), `fault` |
| `tests/` | `unit_test.c`, `fake_peer.c`, `fake_tracker.c`, `lib.sh`, `e2e_*.sh`, `netem.sh` |

## Tiến độ theo mốc (xem NOTES.md để biết chi tiết từng chỗ còn thiếu)

- [x] M0 — nền: `common/`, `tests/unit_test` (113/113)
- [x] M1 — Tracker + JOIN/QUIT/PING, `e2e_join.sh` (16/16, +1 khi `SLOW=1`)
- [x] M2 — catalog, Peer CLI cơ bản, `e2e_catalog.sh` (13/13)
- [x] M3 — tải một kênh, slot, luồng ghi, SHA-256, CANCEL/ABORT/SOURCE_GONE
- [x] M4 — RWND thật, backpressure hai mốc, `e2e_flow.sh` (1/1)
- [x] M5 — nhiều kênh {1,2,4,8}, token, `e2e_channels.sh` (7/7), `e2e_faults.sh` (2/2, 4/4 khi `SLOW=1`)
- [x] M6 — PING, nối lại có backoff, `e2e_reconnect.sh` (5/5, 6/6 khi `SLOW=1`)
- [~] M7 — `make asan && make test-asan` sạch; `tests/netem.sh` viết xong nhưng
      chưa chạy được (thiếu quyền root); một số kịch bản `fake_peer`/
      `fake_tracker` trong SPEC 10.2 chưa cài (xem NOTES.md)
