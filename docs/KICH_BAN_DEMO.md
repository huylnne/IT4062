# Kịch bản demo (nói chuyện bình thường, không phải tài liệu kỹ thuật)

File này để cầm theo lúc demo cho thầy — đọc là làm theo được, không cần
nhớ lệnh. Bản kỹ thuật đầy đủ hơn xem ở `docs/HUONG_DAN_DEMO.md`.

Toàn bộ demo chạy bằng **1 công cụ duy nhất: Test UI** (web,
`python3 tools/testui/server.py`) — mọi tracker/peer đều bật, gõ lệnh,
theo dõi log qua giao diện này, không dùng tmux hay gõ tay vào terminal
nữa (trừ lúc build và lúc đối chiếu `sha256sum`).

---

## 0. Chuẩn bị trước khi thầy vào phòng

```bash
cd /home/huy/network-programming/btl
make
```
Đảm bảo build sạch, `bin/tracker` và `bin/peer` đã có.

```bash
python3 tools/testui/server.py
```
mở trình duyệt `http://127.0.0.1:8765` — để tab này mở sẵn suốt buổi demo.

Sẵn 1 file lớn để demo tải/hủy cho ấn tượng (khỏi cần sinh file demo
riêng): `dl_hieu1/bigfile_1.8GB.bin` đã có sẵn trong repo.

---

## 1. Mở bài — giới thiệu kiến trúc (chưa cần gõ gì)

Nói trước vài câu: hệ thống gồm 2 vai trò —
- **Tracker**: giữ danh sách "ai đang share file gì", không lưu file
  thật, chỉ làm trung gian giới thiệu.
- **Peer**: vừa có thể chia sẻ file của mình, vừa tải file của người
  khác, dữ liệu đi thẳng peer-to-peer (qua Tracker relay), không qua
  máy chủ trung tâm.

Rồi mới bắt đầu bật tracker lên.

---

## 2. Catalog — ai đang share gì (yêu cầu 1, 2)

**Test UI:** Start tracker (port 9000) → Start peer user `alice` →
Start peer user `bob`.

**Lời thoại gợi ý:** "Giờ em bật Tracker, rồi 2 máy peer — alice đóng
vai người chia sẻ file, bob đóng vai người đi tải."

Ở panel `alice`, gõ:
```
share /mnt/c/Users/LEGION/Downloads/20225858_LeNgocHuy.pdf
```
(đổi path thành file thật bạn muốn demo — xem `docs/HUONG_DAN_DEMO.md`
nếu quên cách trỏ sang file bên Windows từ WSL)

→ thấy `SHARED ...` — tức là Tracker đã ghi nhận.

Gõ tiếp `shares` ở panel alice → in lại toàn bộ danh sách alice đang
chia sẻ (lúc này có 1 file).

Sang panel `bob`, gõ `list` → thấy đúng file alice vừa share, kèm tên
chủ sở hữu và kích thước. Đây chính là lúc nói: "Tracker đóng vai trò
y hệt 1 cuốn danh bạ — chỉ biết ai có gì, không hề giữ bản sao file."

Thử thêm `search <tên file>` (tìm đúng) và `search khongtontai` (tìm
sai tên) để thấy phản hồi rõ ràng cả 2 trường hợp.

---

## 3. Tải file thật — chứng minh dữ liệu đi đúng và đủ (yêu cầu 3, 4)

Ở panel `bob`, gõ:
```
get alice 20225858_LeNgocHuy.pdf
```
(thay đúng tên file đã share ở bước 2)

→ Log hiện `PROGRESS` chạy liên tục (phần trăm, số chunk, tốc độ), cuối
cùng in `DOWNLOADED`.

**Lời thoại:** "File không đi qua Tracker, Tracker chỉ đứng ra giới
thiệu 2 bên biết địa chỉ nhau, sau đó bob tải thẳng từ alice."

Chứng minh file tải về đúng y hệt file gốc — mở 1 terminal thường
(ngoài Test UI), gõ:
```bash
sha256sum /mnt/c/Users/LEGION/Downloads/20225858_LeNgocHuy.pdf
sha256sum /home/huy/network-programming/btl/dl_bob/20225858_LeNgocHuy.pdf
```
2 dòng hash phải giống hệt nhau — đây là bằng chứng rõ ràng nhất cho
"truyền đúng và đủ".

---

## 4. Hủy giữa chừng / nguồn biến mất giữa chừng

Cần 1 file đủ lớn để có vài giây "đang tải dở" (file PDF vài MB có khi
tải nhanh quá, nên demo đoạn này tốt nhất với file lớn hơn) — dùng ngay
file có sẵn `dl_hieu1/bigfile_1.8GB.bin`:

Panel `alice`, gõ:
```
share /home/huy/network-programming/btl/dl_hieu1/bigfile_1.8GB.bin
```

- **Hủy tải:** panel `bob` gõ `get alice bigfile_1.8GB.bin`, ngay khi
  thấy `PROGRESS` xuất hiện, gõ luôn `cancel` ở panel bob → tải dừng
  giữa chừng, không bị treo máy.
- **Nguồn rút file giữa chừng:** panel `bob` gõ lại
  `get alice bigfile_1.8GB.bin`, ngay khi đang tải dở, bên panel `alice`
  gõ `unshare bigfile_1.8GB.bin` → bob nhận `FAILED reason=SOURCE_GONE`
  — tức là hệ thống phát hiện và báo lỗi rõ ràng, không bị đứng im chờ
  mãi.

**Lời thoại:** "Đây là 2 tình huống lỗi thực tế hay gặp — người dùng
bỏ dở, hoặc người chia sẻ rút file giữa chừng — hệ thống xử lý sạch,
không crash, không treo."

---

## 5. Giả lập lỗi đường truyền (chứng minh cơ chế chống lỗi)

Dùng Test UI: tạo 1 peer mới, ô **Extra flags** gõ:
```
--fault-drop=3,7 --fault-corrupt=15
```
(nghĩa là giả vờ làm rớt gói tin chunk số 3 và 7, làm hỏng dữ liệu
chunk số 15 — mô phỏng lỗi mạng thật)

Share lại file bằng peer này, rồi bên kia `get` như bình thường →
vẫn ra `DOWNLOADED` dù có lỗi bị tiêm vào — vì hệ thống tự phát hiện
qua CRC32/SHA-256 và tự gửi lại đúng phần bị thiếu/hỏng.

**Lời thoại:** "Dù mạng có rớt gói hay lỗi, do có CRC kiểm tra từng
đoạn nhỏ và cơ chế gửi lại, file cuối cùng vẫn nguyên vẹn."

---

## 6. Tracker rớt mạng rồi phục hồi

Kill tracker (nút ✕ kill trên Test UI), rồi bật lại đúng port cũ (nút
⟲ restart trên Test UI tiện nhất, tự giữ nguyên panel).

Các peer đang chạy sẽ tự in `TRACKER_LOST` rồi `RECONNECTED` — không
cần khởi động lại peer.

**Lời thoại:** "Tracker có thể chết và sống lại mà không ai phải tắt
bật lại máy mình — peer tự dò và nối lại."

---

## 7. Nhiều người tải cùng lúc — giới hạn phục vụ

Vẫn trên Test UI, bấm **Start peer** liên tiếp để tạo thêm các panel
tải (user đặt `p1`, `p2`, ... `p12` — dl dir để trống cho tự sinh), mỗi
panel gõ:
```
get alice bigfile_1.8GB.bin
```
gần như cùng lúc (bấm Enter nhanh lần lượt qua từng panel).

- Thử trước với 10 panel (`p1`..`p10`) → tất cả ra `DOWNLOADED`.
- Bật thêm 2 panel nữa (`p11`, `p12`), gõ `get` cùng lúc với 10 panel
  kia → 10 người tải được, 2 người dư ra nhận `BUSY`.

**Lời thoại:** "Hệ thống giới hạn số người tải cùng lúc từ 1 nguồn để
tránh 1 máy bị quá tải — con số này cấu hình được, ở đây đặt là 10."

(Nếu ngại thao tác tay nhiều panel lúc demo trực tiếp, có thể chuẩn bị
trước, mở sẵn 12 panel này trước khi thầy vào phòng, lúc demo chỉ cần
gõ `get` lần lượt.)

---

## 8. Chốt lại bằng bộ test tự động

Phần này chạy ở 1 terminal thường (ngoài Test UI), vì là bộ test tự
động chứ không phải thao tác demo tương tác:
```bash
make test
```
→ Toàn bộ test unit + end-to-end chạy qua, kết luận hệ thống không chỉ
chạy demo được mà còn có bộ kiểm thử đầy đủ đứng sau.

---

## Nếu thầy hỏi "tại sao lại thiết kế thế này"

Mở sẵn `docs/DESIGN_QA.md` — đã liệt kê câu trả lời cho các câu hỏi
hay gặp (tại sao không P2P thuần, tại sao Tracker không giữ file, tại
sao chunk 16KB, tại sao có cả CRC32 lẫn SHA-256, giới hạn 10 người tải
cùng lúc đánh đổi gì, v.v).

Số liệu hiệu năng thực đo xem ở `docs/PERFORMANCE.md`.
