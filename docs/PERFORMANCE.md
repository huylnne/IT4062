# Hiệu năng — ghi chú & cách đo lại

Tài liệu này tóm tắt những gì đã biết về hiệu năng của hệ thống, dẫn
chứng bằng số đo thật, để trả lời nhanh khi bị hỏi "hiệu năng thế nào"
hoặc "có đo chưa". Thiết kế và lý do đằng sau các con số nằm ở
`docs/BAO_CAO.md` mục 4.2 (đơn luồng, K nguồn), 6.1 (RWND) và 6.3 (nhiều
kênh) — tài liệu này chỉ gom lại phần "đo được gì, bằng cách nào".

## 1. Công cụ đo

```sh
tools/bench.sh [SIZE_MB]     # so sánh --streams 1/2/4/8 trên localhost, mặc định 20 MB
```

Không cần sudo. Dùng lại các hàm `start_peer`/`peer_cmd`/`wait_for_line`
của `tests/lib.sh` (cùng cơ chế mà `make test` dùng hàng trăm lần một
cách ổn định) thay vì tự viết lại — bản đầu tiên tự viết lại bằng tay đã
dính một bug chỉ của riêng script đo (không liên quan gì tới
tracker/peer thật): khởi động nhiều `bin/peer` liên tiếp trong cùng một
lần gọi script, theo một cách lồng tiến trình nền cụ thể, thỉnh thoảng
làm vài tiến trình bị treo ở bước kết nối ban đầu. Bài học: khi cần một
harness đo mới, nên dựng trên `tests/lib.sh` đã có sẵn và đã được kiểm
chứng, thay vì viết lại từ đầu.

Với kịch bản "K người tải đồng thời từ 1 nguồn" (giới hạn
`SESSIONS_PER_SOURCE`), dùng thẳng test đã có:

```sh
bash tests/e2e_catalog.sh   # có kịch bản "busy_limit": 10 tải cùng lúc từ 1 nguồn
```

## 2. Kết quả đo trên localhost (WSL2, máy phát triển)

### 2.1. So sánh `--streams` (1 người tải, 1 nguồn)

Chạy `tools/bench.sh 20` (file 20 MB, mỗi giá trị đo 3 lần lấy trung vị):

| streams | Thời gian (s) | MB/s |
|---|---|---|
| 1 | 0.553 | 36.2 |
| 2 | 0.559 | 35.8 |
| 4 | 0.558 | 35.8 |
| 8 | 0.557 | 35.9 |

**Kết luận: trên localhost, số kênh song song (và RWND co giãn, mục 6.1)
không tạo khác biệt đáng kể, thậm chí hơi chậm hơn một chút (overhead mở
thêm kết nối).** Điều này **không mâu thuẫn** với thiết kế ở mục 6.1 và
6.3 của `docs/BAO_CAO.md` — ngược lại, nó xác nhận đúng dự đoán ở đó:
lợi ích của cửa sổ lớn hơn/nhiều kênh chỉ xuất hiện khi RTT đáng kể (số
chunk cần để "lấp đầy đường truyền" > W). Trên `lo` (loopback), RTT ~ 0
nên W = 8 (128 KB) đã đủ để bão hoà băng thông sẵn có; việc đổi `--streams`
chỉ cộng thêm chi phí bắt tay TCP mà không có RTT để bù lại. Để thấy
được lợi ích thật của RWND/nhiều kênh cần đo qua mạng có độ trễ thật
(mục 7 của `docs/BAO_CAO.md`, vẫn cần `sudo` cho `tests/netem.sh`, chưa
chạy được trong môi trường này).

Thông lượng tuyệt đối trên localhost (~36 MB/s) thấp hơn băng thông
loopback lý thuyết của máy (có thể hàng GB/s) vì nút thắt không phải là
mạng mà là CPU: mỗi chunk 16 KB phải qua tính CRC32 (ở nguồn và ở người
nhận), `pwrite()` đồng bộ, và chuyển tiếp qua một tiến trình Tracker
đơn luồng ở giữa — khớp với phân tích ở mục 2.1 và 4.2 của báo cáo.

### 2.2. K người tải đồng thời từ 1 nguồn

Đã đo và ghi trong `docs/BAO_CAO.md` mục 4.2 (không lặp lại số ở đây để
tránh hai nguồn có thể lệch nhau theo thời gian — xem bảng ở đó):
tóm tắt, tăng từ 1 lên 10 người tải cùng lúc từ 1 nguồn làm thông lượng
**gộp** tăng khoảng 2 đến 2,1 lần (không phải 10 lần), và CPU của tiến
trình nguồn tiến dần tới bão hoà một nhân — vì nguồn (peer chia sẻ) chỉ
có một luồng, nên đọc đĩa + tính CRC32 (+ mã hoá nếu dùng `--key`) cho
*mọi* phiên đang gửi đều chạy tuần tự trên cùng một luồng đó. Đây là
giới hạn kiến trúc đã biết (mục 9.3), không phải lỗi.

## 3. Những điểm đã rà soát, không phải nút thắt

- **CRC32** (`common/crc32.c`): đã dùng bảng tra cứu 256 phần tử (1 byte
  mỗi vòng lặp), không phải tính từng bit — đủ nhanh, không cần đổi.
- **Catalog/session tra cứu tuyến tính** (`tracker/catalog.c`,
  `tracker/handlers.c`): duyệt O(n) trên tối đa 512 kết nối / 4096 file —
  đã có ghi chú trong code rằng ở quy mô bài tập việc này đủ nhanh, đổi
  sang hash table chỉ có lợi nếu quy mô lớn hơn nhiều (đã nêu ở mục 9.3
  của báo cáo như giới hạn đã biết, không phải thiếu sót chưa nhận ra).
- **`common/frame.c` `recvbuf_extract`**: trước đây có lỗi `memmove`
  chồng vùng nhớ (đã sửa, xem `NOTES.md`) — không phải vấn đề hiệu năng
  mà là lỗi đúng/sai dữ liệu; nhắc lại ở đây vì nó từng nằm trên đúng
  đường dẫn nóng (hot path) của mọi chunk.

## 4. Điểm có chi phí nhận biết được nhưng là lựa chọn có chủ đích

- **Mã hoá `--key`** (`common/cipher.c`): sinh keystream bằng
  `SHA256(key || nonce)` cho mỗi khối 32 byte, tức khoảng 512 lần gọi
  SHA-256 cho mỗi chunk 16 KB. Đây là tính năng tuỳ chọn (tắt theo mặc
  định, xem mục 3.6 báo cáo), đổi lấy việc không cần thư viện mã hoá
  ngoài; nếu bật, chi phí CPU thêm này là có chủ đích, không phải sơ
  suất.

## 5. Việc còn thiếu (không phải vì quên, mà vì môi trường hiện tại không chạy được)

Số liệu trên mạng có độ trễ/mất gói thật (`tests/netem.sh`, cần
`sudo tc qdisc`) chưa chạy được trong môi trường phát triển hiện tại —
xem mục 6, 7 của `docs/BAO_CAO.md` và `NOTES.md` phần "Known remaining
gaps". Nếu máy demo có `sudo` thật, chạy `sudo tests/netem.sh` để có số
đo thật thay cho ước tính lý thuyết ở bảng mục 6.1 của báo cáo.
