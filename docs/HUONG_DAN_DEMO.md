# Hướng dẫn sử dụng & demo — BTL IT4062 (chia sẻ file qua Tracker)

Tài liệu này hướng dẫn build, chạy, và trình bày demo cho chương trình.
Kiến trúc/giao thức chi tiết xem `SPEC v2` và `NOTES.md`; tiến độ/kết quả
test xem `docs/BAO_CAO.md`.

Ghi chú hiệu năng và cách đo lại số liệu localhost: xem `docs/PERFORMANCE.md`.
Hỏi–đáp nhanh "vì sao thiết kế như vậy" (để ôn trước khi bảo vệ): xem
`docs/DESIGN_QA.md`.

Đã build xong (`bin/tracker`, `bin/peer`) thì làm thẳng mục 0 bên dưới —
đây là kịch bản demo chính, bám theo đúng từng yêu cầu đề bài ở mục 1.1
của `docs/BAO_CAO.md`. Mục 1 trở đi là build/CLI/kịch bản mở rộng, dùng
để tra cứu khi cần.

## 0. Kịch bản demo bám sát yêu cầu đề bài (mục 1.1 BAO_CAO.md)

Bảng yêu cầu đề bài (mục 1.1) có 4 ý, cộng thêm phần "tình huống lỗi"
mục 4.1 cũng nằm trong phạm vi đã cam kết "đã cài đặt và kiểm thử
xong". Demo dưới đây đi lần lượt từng ý, mỗi ý có lệnh cụ thể + output
kỳ vọng.

Chuẩn bị: 3 terminal (Tracker, alice, bob), đều `cd` vào thư mục
project. Dùng luôn file thật có sẵn trong `~/Downloads`, ví dụ
`~/Downloads/b.pdf` (thay bằng đường dẫn file của m nếu khác — tên có
dấu/khoảng trắng vẫn chạy được, không cần ngoặc kép). Xem trước kích
thước thật để đối chiếu với output:
```sh
stat -c '%s' ~/Downloads/b.pdf
```

**Terminal 1 — Tracker:**
```sh
bin/tracker --port 9000
```

### 0.1. Yêu cầu 1 — "Server giữ thông tin file các client chia sẻ"

**Terminal 2 — alice:**
```sh
bin/peer --tracker 127.0.0.1:9000 --user alice --dl dl_alice
share /home/huy/Downloads/b.pdf
shares
```
Kỳ vọng: `SHARED b.pdf <size>` (`<size>` = số byte thật của file, xem
`stat` ở trên), rồi `shares` liệt kê lại đúng file đó
(`SHARE_ENTRY b.pdf <size> /home/huy/Downloads/b.pdf`, `SHARES_END 1`)
— chứng minh Tracker đã ghi nhận catalog.

Thử gỡ chia sẻ rồi chia sẻ lại, để chứng minh Tracker cập nhật catalog
theo thời gian thực:
```sh
unshare b.pdf
share /home/huy/Downloads/b.pdf
```
Kỳ vọng `UNSHARED b.pdf` rồi `SHARED b.pdf <size>` lại.

### 0.2. Yêu cầu 2 — "Tìm file, trả về danh sách nguồn"

**Terminal 3 — bob:**
```sh
bin/peer --tracker 127.0.0.1:9000 --user bob --dl dl_bob
list
search b.pdf
```
Kỳ vọng cả 2 lệnh đều ra:
```
FILE alice <size> b.pdf
LIST_END 1
```
(`list` liệt kê toàn bộ catalog; `search <từ khoá>` lọc theo tên,
không phân biệt hoa/thường — có thể demo thêm `search KHONGTONTAI` để
thấy `LIST_END 0`.)

### 0.3. Yêu cầu 3 — "Điều phối truyền file giữa hai client"

Vẫn ở terminal bob:
```sh
get alice b.pdf
```
Kỳ vọng: `GET_STARTED ...` → `PROGRESS ...` → `DOWNLOADED name=b.pdf
as=b.pdf bytes=<size> sha256=...`. Bên terminal alice tự in
`SEND_START ...` → `STATS role=source ...` → `SENT_OK ...`.

Đây chính là phần "điều phối": Tracker không hề giữ file, chỉ làm cầu
nối — chunk thật sự được relay qua Tracker giữa 2 tiến trình peer độc
lập (alice và bob không hề gọi trực tiếp lẫn nhau).

### 0.4. Yêu cầu 4 — "Truyền file lớn đúng và đủ"

Kiểm tra ngay sau bước 0.3:
```sh
sha256sum /home/huy/Downloads/b.pdf dl_bob/b.pdf
```
→ 2 hash trùng nhau: file lớn vẫn truyền đúng và đủ dù đi qua relay.

Để chứng minh phần "đúng và đủ" ngay cả khi mạng có lỗi (chunk mất/hỏng
giữa chừng), làm lại với fault-injection — xem mục 3.3 để biết các cờ
`--fault-drop`/`--fault-corrupt`, và mục 4 bước 4 bên dưới có kịch bản
đầy đủ. Tóm tắt nhanh: khởi động lại alice kèm
`--fault-drop=3,7 --fault-corrupt=15`, `share` lại, bob `get` lại — vẫn
`DOWNLOADED` đúng sha256 nhờ NACK/REQ_RANGE tự gửi lại đúng chunk lỗi.

### 0.5. Tình huống lỗi mục 4.1 (nằm trong phạm vi đã cam kết)

Vài tình huống dễ demo trực tiếp:

**a) Người tải bấm hủy (CANCEL):**
Giữa lúc bob đang tải (file càng lớn càng dễ bấm kịp), gõ:
```
cancel
```
Kỳ vọng: `CANCELLED name=b.pdf`, file `.part` dở dang bị xoá, danh
sách chia sẻ của alice (catalog) không đổi.

**b) Nguồn gỡ file giữa chừng (SOURCE_GONE):**
Bắt đầu `get` ở bob, rồi ngay lập tức qua terminal alice gõ:
```
unshare b.pdf
```
Bob kỳ vọng nhận `FAILED name=b.pdf reason=SOURCE_GONE`, và nếu gõ
`list` lại sẽ thấy file đã biến mất khỏi catalog.

**c) Nhiều người cùng tải một nguồn (giới hạn K=10 → BUSY):**
Mỗi nguồn giờ phục vụ tối đa 10 phiên cùng lúc (`SESSIONS_PER_SOURCE` trong
`common/protocol.h`), nên demo trực tiếp bằng tay cần tới 11 terminal tải
cùng lúc — không thực tế cho buổi demo. Tình huống này đã được test tự
động bao phủ đầy đủ ở `tests/e2e_catalog.sh` (kịch bản `busy_limit`: mở
10 phiên tải cùng lúc từ một nguồn, phiên thứ 11 nhận đúng
`BUSY owner=busy_src`) — chạy `make test` ở Bước 6 là đủ để chứng minh,
không cần làm tay phần này nữa.

## 0.6. Script tự động chạy kịch bản demo (tránh gõ tay)

**Demo trực tiếp cho thầy — nên dùng chế độ menu, tự chọn nhịp độ:**

```sh
tools/demo.sh menu                    # file demo tự sinh ~5 MiB (mặc định)
tools/demo.sh menu --size-mb 1536     # muốn demo file LỚN (~1.5 GiB) để thấy
                                       # rõ "truyền file lớn đúng và đủ" (yêu
                                       # cầu 4) — PROGRESS chạy đủ lâu để giải
                                       # thích, không chớp mắt đã xong
tools/demo.sh menu --file /home/huy/Downloads/phim.mp4   # hoặc dùng file thật
```

Script chỉ khởi động sẵn Tracker + alice + bob (kết nối xong, sẵn sàng),
rồi hiện 1 MENU ở pane "control" liệt kê từng bước (share, list, search,
get, so sánh sha256sum, cancel, SOURCE_GONE, fault-injection, tắt/bật
Tracker, `make test`, **N người tải đồng thời**...). Bạn tự bấm số +
Enter cho từng bước, xem kết quả ở pane alice/bob, giải thích xong rồi
mới bấm bước tiếp theo — không bị tự động chạy hết một mạch. Gõ `0` để
thoát menu (không tắt tmux).

**Mục 14 của menu — N người tải đồng thời (linh động, không fix cứng):**
chọn `14`, nhập N bất kỳ (Enter = 10). N ≤ K (`SESSIONS_PER_SOURCE`,
mặc định 10) thì tất cả `DOWNLOADED`; N > K thì phần dư nhận `BUSY` —
dùng để demo trực tiếp đúng giới hạn K mà không cần mở tay 10+ terminal.
Chạy qua `tools/demo_concurrent.sh PORT OWNER FILE N` (gọi độc lập được
luôn nếu muốn), đã test thật N=10 (10 DOWNLOADED) và N=12 (10 DOWNLOADED
+ 2 BUSY), xong trong dưới 1 giây trên localhost.

Lưu ý khi dùng `--size-mb` lớn: giới hạn giao thức (`MAX_FILE_SIZE`,
`common/protocol.h`) là 2 GiB nên script tự chặn ở 1900 MiB; file demo và
bản tải về nằm trong 1 thư mục `.demo-xxxxxx` ngay dưới thư mục repo
(ổ đĩa thật, không phải `/tmp` — `/tmp` thường là tmpfs/RAM, file vài GB
dễ làm đầy RAM), script tự kiểm tra đủ dung lượng trước khi sinh file.
Nhớ `rm -rf .demo-xxxxxx` sau khi demo xong (script có in sẵn lệnh ở
cuối). Đã test thật với file 1.2 GiB: share, get, PROGRESS chạy mượt
(~55 MB/s trên localhost), sha256 khớp tuyệt đối.

**Hoặc chạy tự động hết một mạch (không cần tương tác, hợp để quay video):**

```sh
tools/demo.sh            # kịch bản cơ bản: mục 0.1-0.4 ở trên, file sinh tự động 5 MiB
tools/demo.sh faults     # thêm kịch bản fault-injection (mục 0.4/0.5)
tools/demo.sh reconnect  # thêm kịch bản Tracker mất kết nối & tự nối lại
tools/demo.sh all        # chạy nối tiếp cả 3 kịch bản trên
tools/demo.sh --file /home/huy/Downloads/b.pdf   # dùng file thật thay vì file sinh tự động
```

Script dùng `tmux` để mở sẵn 4 pane (tracker, control, alice, bob), tự gõ
đúng các lệnh ở mục 0 bên trên vào từng pane kèm khoảng chờ giữa các
lệnh (`DEMO_STEP_PAUSE`, mặc định 1.5s) để người xem kịp đọc output, rồi
tự attach vào tmux để người trình bày xem/giải thích trực tiếp — không
cần tự gõ tay vào 3 terminal như mục 1-4 bên dưới. Cần `make` xong và có
`tmux` cài sẵn. Dừng bằng `tmux kill-session -t btl-demo`.

## 0.7. Giao diện web tiện test (thay cho gõ tay nhiều terminal)

```sh
python3 tools/testui/server.py
```
rồi mở `http://127.0.0.1:8765`. Giao diện cho phép bấm nút để khởi động
tracker/peer, mỗi tiến trình hiện thành 1 panel log riêng, có nút lệnh
nhanh (`shares`, `list`, `status`, `cancel`, `quit`, mẫu `get`/`share`)
và ô gõ lệnh tự do — tương đương gõ tay vào terminal nhưng không cần
mở/`cd` nhiều cửa sổ. Chỉ dùng thư viện chuẩn Python, không cần cài gì
thêm. Dùng cho thao tác thủ công khi tìm hiểu/test; kịch bản demo chính
thức vẫn nên trình bày theo các bước ở mục 0 bên trên để người xem theo
dõi được từng yêu cầu đề bài.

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

## 4. Kịch bản demo đầy đủ (3 terminal)

Chuẩn bị trước:
- 3 terminal, tất cả `cd` vào thư mục project đã build (`cd btl` hoặc
  thư mục repo tương ứng).
- 1 file để chia sẻ — dùng luôn file thật trong `~/Downloads`, ví dụ
  `/home/huy/Downloads/b.pdf` (tên có dấu/khoảng trắng vẫn chạy được,
  không cần ngoặc kép; có thể thay bằng file khác, miễn đủ lớn để thấy
  rõ `PROGRESS` chạy qua nhiều dòng). Xem trước kích thước thật:
  ```sh
  stat -c '%s' /home/huy/Downloads/b.pdf
  ```

Click đúng cửa sổ terminal trước khi gõ, và luôn đợi chương trình in
xong phản hồi của lệnh trước rồi mới gõ lệnh tiếp theo.

### Bước 1 — Khởi động Tracker

**Terminal 1:**
```sh
bin/tracker --port 9000
```
Kỳ vọng: `TRACKER_READY port=9000`. Để terminal này chạy xuyên suốt,
không gõ gì thêm vào đây.

### Bước 2 — alice chia sẻ file (demo cơ bản)

**Terminal 2:**
```sh
bin/peer --tracker 127.0.0.1:9000 --user alice --dl dl_alice
```
Đợi `READY user=alice`, rồi gõ:
```
share /home/huy/Downloads/b.pdf
```
Kỳ vọng: `SHARED b.pdf <size>` (`<size>` = số byte thật, xem `stat` ở
trên).

### Bước 3 — bob tải về, dùng 4 kênh song song (demo multi-stream)

**Terminal 3:**
```sh
bin/peer --tracker 127.0.0.1:9000 --user bob --dl dl_bob --streams 4
```
Đợi `READY user=bob`, rồi gõ lần lượt:
```
list
get alice b.pdf
status
```

Kỳ vọng thấy lần lượt (`<size>`/`<chunks>` theo đúng file thật):
```
FILE alice <size> b.pdf
LIST_END 1
GET_STARTED tid=1 name=b.pdf size=<size> chunks=<chunks> streams=4
PROGRESS name=b.pdf pct=.. chunks=../<chunks> rate_mbs=..
...
DOWNLOADED name=b.pdf as=b.pdf bytes=<size> sha256=<64 hex>
```

Bên terminal 2 (alice) sẽ thấy thêm:
```
SEND_START tid=1 name=b.pdf requester=bob streams=4
STATS role=source ...
SENT_OK tid=1 name=b.pdf
```

Kiểm tra file tải về đúng (chạy ở terminal bất kỳ đang rảnh, hoặc mở
thêm 1 terminal phụ):
```sh
sha256sum /home/huy/Downloads/b.pdf dl_bob/b.pdf
```
→ 2 hash phải trùng nhau. Đây là phần kết quả quan trọng nhất, nên
nói rõ với người xem demo.

### Bước 4 — demo tự phục hồi khi mất/hỏng gói tin (fault injection)

Ở terminal 2, gõ `quit` để thoát alice, rồi chạy lại kèm fault:
```sh
bin/peer --tracker 127.0.0.1:9000 --user alice --dl dl_alice --fault-drop=3,7 --fault-corrupt=15
```
Đợi `READY`, gõ lại:
```
share /home/huy/Downloads/b.pdf
```

Ở terminal 3 (bob), `quit` rồi chạy lại, tải lại file:
```sh
bin/peer --tracker 127.0.0.1:9000 --user bob --dl dl_bob
list
get alice b.pdf
```
Vẫn kỳ vọng `DOWNLOADED ... sha256=<64 hex>` giống hệt hash gốc, dù
chunk 3, 7 bị rớt và chunk 15 bị hỏng cố ý — vì bob tự động gửi
`NACK`/`REQ_RANGE` xin gửi lại, không cần can thiệp tay. Có thể chỉ ra
cho người xem thấy `nack=` / `req_range=` > 0 trong dòng `STATS` cuối
(khác với lần chạy ở Bước 3, lúc đó `nack=0 req_range=0`).

### Bước 5 — demo mất kết nối Tracker & tự nối lại

Trong lúc bob đang ở giữa một lượt `get` (file càng lớn càng dễ demo,
vì có thời gian thao tác trước khi tải xong):
1. Qua terminal 1 (Tracker), bấm `Ctrl-C` để tắt.
2. Quan sát terminal 2 và 3 tự in `TRACKER_LOST`.
3. Chạy lại Tracker ở terminal 1: `bin/tracker --port 9000`.
4. Quan sát terminal 2, 3 tự in `RECONNECTED` sau vài giây (có backoff,
   không cần khởi động lại peer hay gõ lại lệnh).

### Bước 6 — chạy test suite tự động trên màn hình

Mở thêm 1 terminal (hoặc dùng lại 1 cái đã `quit`):
```sh
make test
```
Cho người xem thấy 113 unit test + mọi kịch bản e2e (join, catalog,
transfer, flow control RWND, multi-channel, fault injection,
reconnect) đều pass — chứng minh có bộ kiểm thử tự động, không chỉ
test bằng tay.

## 5. Nếu thời gian demo ngắn, ưu tiên theo thứ tự

1. Bước 1-3 (demo cơ bản + đa kênh) — bắt buộc.
2. Bước 6 (`make test`) — nhanh, ấn tượng, chứng minh có test tự động.
3. Bước 4 (fault injection) — nếu còn thời gian.
4. Bước 5 (mất kết nối & tự nối lại) — nếu còn thời gian.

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
