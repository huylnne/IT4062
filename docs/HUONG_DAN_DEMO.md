# Hướng dẫn sử dụng & demo — BTL IT4062 (chia sẻ file qua Tracker)

Tài liệu này hướng dẫn build, chạy, và trình bày demo cho chương trình.
Kiến trúc/giao thức chi tiết xem `SPEC v2` và `NOTES.md`; tiến độ/kết quả
test xem `docs/BAO_CAO.md`.

## 1. Build

```sh
cd btl
make clean && make
```

Build thành công sẽ ra:
- `bin/tracker`, `bin/peer` — chương trình chính
- `tests/unit_test`, `tests/fake_peer`, `tests/fake_tracker` — phục vụ test

Không có warning nào được phép (`-Wall -Wextra -Werror`); nếu build lỗi,
gửi lại log để kiểm tra trước khi demo.

Build kiểm tra lỗi bộ nhớ (không bắt buộc, chạy thêm nếu muốn chắc chắn
hơn):

```sh
make asan && make test-asan
```

## 2. Chạy nhanh (sanity check trước khi demo)

```sh
make test              # ~1 phút, mọi unit test + e2e test nhanh
SLOW=1 make test        # thêm các test chờ timeout thật, vài phút
```

Nếu cả hai đều xanh hết thì chắc chắn chương trình chạy ổn, có thể demo
trực tiếp.

## 3. Cách chạy thủ công

### 3.1. Chạy Tracker

```sh
bin/tracker --port 9000
```

In ra `TRACKER_READY port=9000` khi sẵn sàng. Dừng bằng Ctrl-C.

### 3.2. Chạy Peer

```sh
bin/peer --tracker 127.0.0.1:9000 --user alice --dl dl_alice
```

Tham số dòng lệnh:

| Tham số | Ý nghĩa |
|---|---|
| `--tracker HOST:PORT` | địa chỉ Tracker (bắt buộc) |
| `--user NAME` | tên định danh, 3-32 ký tự chữ/số/`_` (bắt buộc) |
| `--dl DIR` | thư mục tải file về (mặc định `download/`) |
| `--streams N` | số kênh song song khi tải, N ∈ {0,1,2,4,8}, 0 = tự động theo kích thước file |
| `--exit-when-idle` | tự thoát khi hết lệnh (stdin EOF) và hết phiên tải/gửi, dùng cho script test |

Peer in `READY user=<tên>` rồi đọc lệnh từ stdin, mỗi dòng một lệnh:

| Lệnh | Ý nghĩa | Ví dụ output |
|---|---|---|
| `share <đường dẫn>` | công bố 1 file lên Tracker (tên hiển thị = phần sau `/` cuối cùng) | `SHARED report.pdf 2048576` |
| `unshare <tên>` | ngừng chia sẻ | `UNSHARED report.pdf` |
| `shares` | liệt kê file đang chia sẻ của chính mình | |
| `list` | liệt kê toàn bộ catalog trên Tracker | `FILE alice 2048576 report.pdf` ... `LIST_END <n>` |
| `search <từ khoá>` | tìm theo một phần tên, không phân biệt hoa/thường | |
| `get <chủ file> <tên file>` | tải file về (tên có thể chứa khoảng trắng) | `GET_STARTED tid=... chunks=...`, `PROGRESS pct=...`, `DOWNLOADED ... sha256=...` |
| `cancel` | huỷ lượt tải đang chạy | `CANCELLED` |
| `status` | xem trạng thái: kết nối Tracker, phiên tải đang chạy, số phiên đang gửi | |
| `quit` | thoát chương trình | |

### 3.3. Tuỳ chọn mô phỏng lỗi mạng (chỉ dùng để test/demo khả năng chịu lỗi)

Đặt khi khởi động peer **đóng vai trò nguồn** (người chia sẻ file):

| Tuỳ chọn | Ý nghĩa |
|---|---|
| `--fault-drop=3,7` | chủ động không gửi chunk số 3 và 7 (buộc bên nhận phải REQ_RANGE) |
| `--fault-corrupt=5` | cố ý làm hỏng CRC chunk số 5 |
| `--fault-close-channel=C` | đóng đột ngột kênh dữ liệu số C giữa chừng |

Đặt khi khởi động peer **đóng vai trò tải về**:

| Tuỳ chọn | Ý nghĩa |
|---|---|
| `--fault-delay=MS` | trễ MS mili-giây trước khi xử lý mỗi chunk nhận được |
| `--fault-disk-delay=MS` | trễ MS mili-giây trước khi ghi đĩa (mô phỏng đĩa chậm, test RWND) |

Biến môi trường `PEER_FIXED_WINDOW=W` (đặt trước khi chạy `bin/peer`) ép
phía nguồn dùng cửa sổ cố định W thay vì dùng RWND thật — dùng để so
sánh hiệu năng RWND vs cửa sổ cố định.

## 4. Kịch bản demo đề xuất (3 terminal)

Chuẩn bị sẵn 1 file để chia sẻ, ví dụ file ~20-50MB:

```sh
head -c 30000000 /dev/urandom > /tmp/demo_file.bin
```

**Terminal 1 — Tracker:**

```sh
cd btl
bin/tracker --port 9000
```

**Terminal 2 — alice (nguồn):**

```sh
cd btl
bin/peer --tracker 127.0.0.1:9000 --user alice --dl dl_alice
share /tmp/demo_file.bin
```

Kỳ vọng thấy: `SHARED demo_file.bin 30000000`

**Terminal 3 — bob (tải về):**

```sh
cd btl
bin/peer --tracker 127.0.0.1:9000 --user bob --dl dl_bob
list
get alice demo_file.bin
status
```

Kỳ vọng thấy lần lượt:
```
FILE alice 30000000 demo_file.bin
LIST_END 1
GET_STARTED tid=1 name=demo_file.bin size=30000000 chunks=1831 streams=...
PROGRESS name=demo_file.bin pct=.. chunks=../1831 rate_mbs=..
...
DOWNLOADED name=demo_file.bin as=demo_file.bin bytes=30000000 sha256=<64 hex>
```

Kiểm tra file tải về đúng:

```sh
sha256sum /tmp/demo_file.bin dl_bob/demo_file.bin
```
→ 2 hash phải trùng nhau.

Bên terminal 2 (alice) sẽ thấy thêm:
```
SEND_START tid=1 name=demo_file.bin requester=bob streams=...
STATS role=source ...
SENT_OK tid=1 name=demo_file.bin
```

## 5. Các điểm nên trình diễn thêm để làm nổi bật kỹ thuật

1. **Đa kênh song song (multi-stream):**
   Khởi động bob với `--streams 4` rồi `get alice demo_file.bin` — quan
   sát `streams=4` trong `GET_STARTED`, tốc độ (`rate_mbs`) cao hơn so
   với 1 kênh.

2. **RWND (flow control):** khởi động alice với `PEER_FIXED_WINDOW=8`
   để so sánh với lần chạy RWND mặc định (không đặt biến môi trường) —
   chạy cùng 1 file, so `rate_mbs` ở `STATS` cuối.

3. **Tự phục hồi khi mất/hỏng chunk:** khởi động alice kèm
   `--fault-drop=3,7 --fault-corrupt=15`, tải lại file — vẫn
   `DOWNLOADED` đúng sha256, vì bob tự gửi `NACK`/`REQ_RANGE` để yêu cầu
   gửi lại các chunk lỗi.

4. **Mất kết nối & tự nối lại Tracker:** giữa lúc bob đang tải, tắt
   Tracker (Ctrl-C ở terminal 1) rồi bật lại — bob tự `PING`/reconnect
   có backoff mà không cần khởi động lại.

5. **Chạy toàn bộ test suite trực tiếp trên màn hình:**
   ```sh
   make test
   ```
   cho thấy 113 unit test + mọi kịch bản e2e (join, catalog, transfer,
   flow control RWND, multi-channel, fault injection, reconnect) đều
   pass.

## 6. Giới hạn cần nói rõ khi demo/báo cáo

- `tests/netem.sh` (mô phỏng mạng lossy/latency cao bằng `tc netem`) đã
  viết đúng theo đặc tả nhưng **chưa chạy được** trong môi trường phát
  triển vì thiếu quyền `sudo` không tương tác. Nếu máy demo có sudo
  thật:
  ```sh
  sudo tests/netem.sh
  ```
- Một số kịch bản `fake_peer`/`fake_tracker` ở mức giao thức thô (SPEC
  10.2) chưa có script test riêng; hành vi tương ứng được bao phủ gián
  tiếp qua test e2e với peer thật (xem `NOTES.md`).
