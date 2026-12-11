<div align="center" markdown="1">

**ĐẠI HỌC BÁCH KHOA HÀ NỘI**
Trường Công nghệ Thông tin và Truyền thông
Môn học: Lập trình mạng (IT4062) · Tháng 11 năm 2026

# BÁO CÁO BÀI TẬP LỚN
## CHIA SẺ FILE QUA SERVER ĐIỀU PHỐI

Mô hình Hybrid (Relay + P2P) · Ngôn ngữ C (POSIX sockets)

| Thành viên | MSSV | Phụ trách chính |
|---|---|---|
| Lê Ngọc Huy | 20225858 | Tracker |
| Nguyễn Minh Hiếu | 20225626 | Peer |

</div>

---

## Tiến độ hiện tại

- **Đã xong:** giao thức cơ sở (mục 3, 4) và bản cài đặt relay (Tracker + Peer) đã chạy đúng, đi kèm bộ test tự động — xem kết quả thật ở mục 5. Thiết kế mở rộng (mục 6), kế hoạch khảo sát mạng (mục 7) và khảo sát P2P/NAT (mục 8) cũng đã chốt trên giấy. **Mục 6.1 (RWND) đã cài đặt xong** (bản đơn giản hoá cho phù hợp kiến trúc một luồng sẵn có — xem ghi chú ở mục 6.1), giao thức lên version 2, mọi test cũ vẫn pass.
- **Đang làm (Bước 4 của mục 9.2, song song Bước 2):** script đo mạng bằng `tc netem` đã viết (`tests/netem.sh`) nhưng **chưa chạy** (cần quyền `sudo` trên máy thật) nên bảng số liệu ở mục 7.3 chưa có số đo; các phần còn lại của mục 6 (kênh điều khiển riêng, nhiều kênh dữ liệu, mốc cao/thấp cho hàng đợi, PING/PONG) chưa bắt đầu.
- **Tuần tới:** chạy đo bốn cấu hình mạng bằng netem (mục 7) để chốt số liệu, ôn lý thuyết UPnP và vượt NAT (mục 8), rồi chốt số kênh N và ngưỡng 1 MB; song song cài đặt tiếp mục 6.2/6.3 (kênh điều khiển riêng, nhiều kênh dữ liệu).

Môn học: Lập trình mạng (IT4062), Trường Công nghệ Thông tin và Truyền thông, Đại học Bách khoa Hà Nội. Ngôn ngữ: C (POSIX sockets). Mô hình: Hybrid (Relay + P2P).

### Tóm tắt

Báo cáo trình bày thiết kế hệ thống chia sẻ file qua Tracker theo mô hình Hybrid: relay là đường truyền chính, P2P là hướng mở rộng. Phần cơ sở (relay) không còn là ý tưởng trên giấy — đã được cài đặt bằng C và kiểm thử đầy đủ (mục 5). Phần còn cần khảo sát là hiệu năng qua mạng thật (mục 7) và khả năng vượt NAT cho P2P (mục 8), trước khi cài đặt các thiết kế mở rộng ở mục 6.

| Hạng mục | Loại | Trạng thái | Cần khảo sát | Mục |
|---|---|---|---|---|
| Giao thức frame, chunk, ACK/NACK/REQ_RANGE, SHA-256 | Cơ sở | Đã cài đặt, đã test | Không | 3 |
| Tình huống lỗi, phục vụ đồng thời, kiểm tra đầu vào | Cơ sở | Đã cài đặt, đã test | Không | 4 |
| RWND trong header (version 2) | Mở rộng | **Đã cài đặt** (bản đơn giản hoá, xem mục 6.1) | Có: tốc độ khi mạng có độ trễ | 6.1 |
| Kênh điều khiển riêng, nhiều kênh dữ liệu, ngưỡng tối thiểu | Mở rộng | Chưa cài đặt | Có: số kênh N, ngưỡng 1 MB | 6.2, 6.3 |
| Xử lý bộ đệm đầy | Mở rộng | Một phần đã có ở bản cơ sở (giới hạn 1 MB), phần còn lại (mốc cao/thấp) chưa cài | Không | 6.4 |
| Tracker mất kết nối | Mở rộng | Chưa cài đặt | Không | 6.5 |
| Mạng thông thường (LAN, Wi-Fi, 4G, VPN) | Khảo sát | Script đã viết, chưa chạy (cần sudo) | Có | 7 |
| P2P, UPnP, vượt NAT | Hướng phát triển | Chưa cài đặt, mới khảo sát lý thuyết | Có: tỉ lệ nối thẳng được | 8 |

## 1. Mục tiêu và yêu cầu

Hệ thống cho phép nhiều người gửi file cho nhau qua một server trung gian gọi là Tracker. Tracker không giữ file; nó chỉ biết ai đang online, ai đang chia sẻ file gì, và nối người cần file với người có file.

- Người chia sẻ: công bố file mình có, gỡ đi khi không muốn chia sẻ nữa.
- Người tải: xem danh sách file, tìm theo tên, tải về và theo dõi phần trăm hoàn thành.
- Hệ thống: phục vụ nhiều người cùng lúc; file lớn tải về phải đúng và đủ; một người mạng chậm hoặc rớt mạng không làm cả hệ thống đứng theo.

### 1.1. Đối chiếu yêu cầu đề bài

| Yêu cầu của đề | Cách nhóm đáp ứng |
|---|---|
| Server giữ thông tin file các client chia sẻ | Tracker giữ catalog (tên file, dung lượng, chủ file), cập nhật khi có người chia sẻ, gỡ file hoặc thoát. |
| Tìm file, trả về danh sách nguồn | Lệnh LIST (xem tất cả) và SEARCH (tìm theo từ khóa). |
| Điều phối truyền file giữa hai client | Lệnh GET: file đi qua Tracker (relay), cửa sổ cố định W = 8. Thiết kế bổ sung: RWND và nhiều kênh dữ liệu (mục 6). P2P là phần mở rộng (mục 8). |
| Truyền file lớn đúng và đủ | Cắt file thành chunk có đánh số; chunk lỗi hoặc thiếu thì chỉ gửi lại chunk đó; cuối cùng so SHA-256 của cả file. |

**Phạm vi.** Thiết kế cơ sở gồm relay, mọi lệnh ở mục 3.5 và mọi tình huống lỗi ở mục 4.1 — **đã cài đặt và kiểm thử xong**, kết quả ở mục 5. Mục 6 là thiết kế mở rộng; riêng mục 6.1 (RWND) đã cài đặt, các mục 6.2–6.5 còn lại chưa cài. Mục 7 là phần cần khảo sát, mục 8 là P2P và vượt NAT.

### 1.2. Thuật ngữ

| Thuật ngữ | Ý nghĩa |
|---|---|
| Peer | Chương trình chạy trên máy người dùng, vừa chia sẻ vừa tải được. Nguồn là peer đang gửi file; người tải là peer đang nhận. |
| Catalog | Danh sách file đang được chia sẻ, do Tracker giữ. |
| Frame | Gói tin theo khuôn nhóm tự đặt: header cố định 22 byte + payload (mục 3.1). |
| Chunk | Mẩu file dài 16 KB, đánh số 0, 1, 2, ... |
| Phiên | Một lần tải một file từ nguồn sang người tải, có mã riêng transfer_id. |
| ACK, NACK, REQ_RANGE | Người tải báo: đã nhận và ghi chunk xuống đĩa (ACK); chunk hỏng, gửi lại (NACK); thiếu từ chunk a đến chunk b, gửi lại (REQ_RANGE). |
| CRC32, SHA-256 | CRC32: mã kiểm tra 4 byte cho từng chunk. SHA-256: "dấu vân tay" 32 byte của cả file; khác một byte là khác hẳn. |
| Relay, P2P | Relay: dữ liệu đi qua Tracker. P2P: hai peer nối thẳng, không qua Tracker. |
| Cửa sổ trượt, RWND | Cửa sổ trượt: bên gửi được có tối đa W chunk chưa ACK, mỗi ACK cho gửi thêm. RWND: số chunk bên nhận còn nhận thêm được, ghi trong header của ACK (mục 6.1). |
| Kênh điều khiển, kênh dữ liệu | Kênh điều khiển: kết nối cố định của peer tới Tracker, chở lệnh. Kênh dữ liệu: các kết nối mở riêng cho mỗi phiên, chở chunk và ACK (mục 6.2). |
| poll(), non-blocking | poll(): hàm cho một luồng theo dõi nhiều socket cùng lúc. Non-blocking: đọc hoặc ghi chưa được thì trả về ngay, không đứng chờ. |
| pread(), pwrite() | Đọc/ghi tại một vị trí cho trước trong file, dùng để đọc lại hoặc ghi đúng chunk số i (vị trí = i × 16 KB). |
| NAT | Router đổi địa chỉ riêng của máy trong mạng thành địa chỉ công cộng, và chỉ cho gói từ ngoài vào khi khớp một ánh xạ đã tạo (mục 2.1). |

## 2. Mô hình Hybrid và kiến trúc

Hệ thống dùng relay làm đường truyền chính và coi P2P là đường tối ưu có thể bổ sung sau.

### 2.1. Relay và P2P

- **Relay (đường chính, đã cài đặt):** file đi từ Peer B qua Tracker tới Peer A; Tracker chỉ chuyển tiếp, không giữ lại gì.
- **P2P (mở rộng, chưa cài đặt):** hai peer nối thẳng với nhau, nếu mạng cho phép.

**Vì sao làm relay trước.** Relay chạy ở mọi mạng vì hai peer chỉ cần nối được tới Tracker. P2P hay bị chặn bởi NAT hoặc tường lửa. NAT (cụ thể là NAPT) đổi (IP riêng, cổng) của gói đi ra thành (IP công cộng, cổng ngoài) và ghi vào bảng ánh xạ; gói từ ngoài vào chỉ qua được khi khớp một ánh xạ do máy bên trong tạo ra bằng cách gửi ra trước. Vì vậy peer sau NAT không nhận được kết nối trực tiếp, nhưng Tracker có địa chỉ công cộng nên peer nào cũng nối ra được. Các cách mở đường cho P2P (UPnP, hole punching) trình bày ở mục 8.

**Vì sao Tracker không lưu file.** Đề yêu cầu server chỉ điều phối. Tracker nhờ đó nhẹ, không tốn ổ đĩa và không phải giữ file riêng tư của người dùng. Đo thực tế trên bản đã cài đặt: Tracker chuyển tiếp vài chục MB mà chỉ dùng tối đa khoảng 2,4 MB RAM (mục 5).

### 2.2. Kiến trúc tổng thể

Tracker nằm giữa, Peer B (nguồn) ở một phía và Peer A (người tải) ở phía kia.

![Hình 1. Kiến trúc hệ thống](img/hinh1_kien_truc.png)

*Hình 1. Kiến trúc hệ thống. Ở bản đã cài đặt, lệnh và dữ liệu (chunk, ACK) đi chung một kết nối TCP. Thiết kế mục 6.2 mở rộng thành: lệnh đi trên kênh điều khiển cố định; chunk và ACK đi trên N kênh dữ liệu mở riêng cho từng phiên — phần này chưa cài đặt.*

### 2.3. Các thành phần

- **Tracker** chạy một luồng với poll(), gồm bốn phần: peers (ai đang online), catalog (file, chủ file, dung lượng), transfer (các phiên đang chạy) và handlers (xử lý lệnh, chuyển tiếp dữ liệu).
- **Peer** nhận lệnh người dùng, quản lý file chia sẻ, gửi file khi làm nguồn, nhận file khi làm người tải và có chế độ cố ý gây lỗi để kiểm thử.
- **Phần dùng chung** gồm khuôn frame, CRC32, SHA-256 và kiểm tra tên file, username. Tracker, Peer và các chương trình kiểm thử cùng dùng nên hai bên luôn hiểu nhau. Nhóm tự viết CRC32 và SHA-256 nên chỉ cần `make` là build được, không cần cài OpenSSL.

## 3. Giao thức và truyền file (thiết kế cơ sở — đã cài đặt)

Mọi thông điệp là một frame nhị phân có header cố định 22 byte; file được cắt thành chunk 16 KB, mỗi chunk được kiểm tra và xác nhận riêng, cuối cùng so SHA-256 toàn file.

### 3.1. Khuôn gói tin (binary frame)

**Vấn đề.** TCP truyền dòng byte liên tục, không có ranh giới giữa các thông điệp; một lần đọc có thể chỉ được nửa thông điệp. Lệnh dạng chữ kết thúc bằng dấu xuống dòng dễ nhầm với dữ liệu file, vì file có thể chứa mọi byte.

**Cách làm.** Bên nhận đọc đủ 22 byte header, xem trường length, rồi đọc tiếp đúng chừng đó byte payload là được trọn một thông điệp.

![Hình 2. Cấu trúc frame](img/hinh2_header.png)

*Hình 2. Cấu trúc frame: header 22 byte và payload, ví dụ một frame CHUNK.*

| Trường | Độ dài | Ý nghĩa |
|---|---|---|
| magic | 2 byte | Luôn là 0xF5A1; số khác nghĩa là dữ liệu bị lệch hoặc là rác. |
| version | 1 byte | Phiên bản giao thức: đang dùng **2** (đã nâng từ 1 lên 2 khi cài RWND ở mục 6.1). |
| type | 1 byte | Loại thông điệp: JOIN, GET, CHUNK, ... (mục 3.5). |
| flags | 1 byte | Bit 0 = "frame cuối" khi câu trả lời chia thành nhiều frame (danh sách file dài). |
| reserved / rwnd | 1 byte | Từ version 2 (đã cài): số chunk bên nhận còn nhận thêm được (0 đến `RWND_MAX_INFLIGHT` = 32), ghi trong ACK, NACK, REQ_RANGE; frame khác để 0. |
| transfer_id | 4 byte | Mã phiên tải; bằng 0 với lệnh không thuộc phiên nào (JOIN, LIST, ...). |
| chunk_id | 4 byte | Số thứ tự chunk. Với REQ_RANGE: chunk đầu, chunk cuối nằm trong payload. |
| length | 4 byte | Độ dài payload, tối đa 64 KB. |
| crc32 | 4 byte | Mã kiểm tra của payload; bên nhận tính lại, khác nghĩa là hỏng. |

- **Thứ tự byte:** số nhiều byte luôn ghi byte lớn trước (network byte order) để mọi máy đọc ra cùng một giá trị. Chuỗi trong payload ghi dạng "1 byte độ dài + nội dung"; thiếu, thừa hay quá dài đều là lỗi.
- **Giới hạn 64 KB:** nếu không giới hạn, một peer lỗi khai length = 4 GB là Tracker xin 4 GB RAM rồi treo. Mỗi kết nối chỉ có một bộ đệm nhận vừa một frame lớn nhất. Gặp magic sai, version sai, length quá lớn hoặc frame gửi dở quá 5 giây, Tracker gửi ERR rồi mới đóng kết nối (đóng vội thì ERR có thể chưa kịp tới nơi).
- **Không dùng base64:** dữ liệu file nằm thẳng trong payload; base64 làm dữ liệu phình thêm khoảng 33%.
- **Relay chuyển nguyên frame**, giữ CRC32 do bên gửi tính. Nếu Tracker tính lại CRC trên chunk đã hỏng thì bên nhận thấy CRC khớp và lỗi bị che mất. Trường rwnd nằm ở header, ngoài phạm vi CRC32, và cũng được Tracker chuyển nguyên (không cần sửa code relay).

### 3.2. Cắt file thành chunk, xác nhận và gửi lại

**Vấn đề.** Đọc cả file vào RAM rồi mới gửi (hoặc nhận cả file rồi mới ghi) thì file vài GB là hết bộ nhớ; hỏng một chỗ nhỏ mà gửi lại cả file thì rất phí.

**Cách làm.** File được cắt thành chunk 16 KB, đánh số 0 đến N-1 (chunk cuối có thể nhỏ hơn). Bên gửi mỗi lần chỉ đọc một chunk từ đĩa rồi gửi, nên RAM dùng cho việc gửi không quá vài trăm KB. Chunk đi lần lượt từ 0 đến cuối nên bên gửi tính SHA-256 ngay trong lúc gửi. Bên nhận xử lý mỗi chunk theo ba bước:

1. **Kiểm tra:** đúng phiên, số chunk hợp lệ, đúng độ dài, CRC32 khớp. Sai thì gửi NACK.
2. **Ghi ngay xuống đĩa:** ghi vào file tạm `.part` đúng vị trí (số chunk × 16 KB) rồi gửi ACK. Chunk đã có (do gửi lại) thì không ghi, chỉ ACK lại.
3. **Kiểm tra cả file:** khi đủ chunk và nhận DONE, tính SHA-256 của `.part` và so với SHA-256 trong DONE. Khớp thì đổi tên `.part` thành tên thật và gửi OK; không khớp thì xóa `.part` và gửi ERR (HASH_MISMATCH).

Bên gửi gửi DONE ngay khi mọi chunk đã đi ít nhất một lần, không đợi đủ ACK, nên kể cả chunk cuối thất lạc thì bên nhận vẫn biết file đã hết và xin lại phần thiếu. Phiên mở đến khi nhận OK hoặc ERR; Tracker chuyển kết quả cho bên gửi rồi đóng phiên.

**Khi chunk mất hoặc hỏng.** Bên nhận giữ bảng trạng thái từng chunk (chưa có, đã có, đã xin lại) và phát hiện lỗi ở ba trường hợp:

- Chunk hỏng (CRC32 sai, sai độ dài) hoặc ghi đĩa lỗi: gửi NACK.
- Chunk bị sót: TCP giao đúng thứ tự, nên đang chờ chunk 3 mà nhận chunk 4 thì chunk 3 chắc chắn bị sót. Bên nhận gửi ngay REQ_RANGE cho khoảng bị nhảy qua.
- Nhận DONE mà còn thiếu: gửi REQ_RANGE cho các khoảng thiếu chưa từng xin.

![Hình 3. Phát hiện và gửi lại chunk lỗi](img/hinh3_gui_lai.png)

*Hình 3. Phát hiện và gửi lại chunk lỗi (ví dụ rút gọn: bỏ sót chunk 3, làm hỏng chunk 5).*

Bên gửi chỉ đọc lại từ đĩa và gửi đúng chunk được xin. Chờ quá 10 giây không có ACK thì tự gửi lại chunk đó. Mỗi chunk gửi lại tối đa 3 lần (tính chung NACK, REQ_RANGE và hết giờ); quá 3 lần thì hủy phiên và báo ERR TIMEOUT.

### 3.3. Cửa sổ gửi W = 8

Gửi từng chunk rồi chờ ACK thì chậm, gửi dồn hết thì dữ liệu ùn lại ở Tracker. Bên gửi được có tối đa 8 chunk chưa ACK, mỗi ACK cho gửi thêm một chunk; dữ liệu tồn ở Tracker nhờ vậy không quá khoảng 128 KB mỗi phiên. Bên gửi cũng tạm ngừng khi hàng đợi gửi của chính nó đạt 256 KB, để không chạm giới hạn 1 MB ở mục 4.2.

**Hạn chế.** Tốc độ bị chặn ở W × 16 KB / RTT nên chậm khi mạng có độ trễ. Đây là lý do thiết kế RWND ở mục 6.1 — **đã cài đặt**: cửa sổ W = 8 cố định ở trên nay chỉ còn là giá trị khởi tạo, cửa sổ thật sự co giãn theo rwnd do bên nhận báo (tối đa 32 chunk).

### 3.4. Luồng hoạt động

![Hình 4. Một lượt tải file qua relay](img/hinh4_phien_truyen.png)

*Hình 4. Một lượt tải: Tracker chỉ chuyển tiếp frame giữa hai peer; CHUNK và ACK lặp lại cho từng chunk, cuối cùng là DONE kèm SHA-256 và OK.*

1. Peer kết nối tới Tracker và gửi JOIN kèm username.
2. Peer B gửi SHARE (tên file, dung lượng); Tracker kiểm tra (mục 4.3) rồi thêm vào catalog.
3. Peer A gửi LIST (toàn bộ danh sách) hoặc SEARCH (từ khóa, khớp một phần tên, không phân biệt hoa thường). Danh sách dài thì chia nhiều frame.
4. Peer A gửi GET (chủ file, tên file). Tracker kiểm tra: A đã JOIN chưa, có phải file của chính A không, chủ file còn online không, file còn trong catalog không, nguồn còn chỗ không (tối đa 10 phiên). Không đạt thì trả ERR hoặc BUSY.
5. Hợp lệ thì Tracker tạo mã phiên, gửi SEND_REQ cho Peer B và GET_OK (kèm dung lượng, số chunk) cho Peer A. Peer B gửi từng chunk, Tracker chuyển tiếp, Peer A ghi xuống đĩa và gửi ACK.
6. Gửi hết một lượt, Peer B gửi DONE kèm SHA-256. Peer A xin lại phần thiếu nếu có, kiểm tra SHA-256, đổi tên file rồi gửi OK. Tracker chuyển OK cho Peer B và đóng phiên, không giữ bản sao nào.

LIST và SEARCH được Tracker tra thẳng trong catalog của mình, không hỏi từng client, nên trả về ngay. Catalog luôn đúng vì Tracker xóa file của peer ngay khi peer mất kết nối.

### 3.5. Các loại thông điệp

| Loại thông điệp | Mã | Ý nghĩa |
|---|---|---|
| JOIN, QUIT, SHARE, UNSHARE, LIST, SEARCH, GET | 0x01 đến 0x07 | Client gửi Tracker: vào, thoát, chia sẻ file, ngừng chia sẻ, xem danh sách, tìm file, xin tải. |
| PING, DATA_JOIN (đề xuất, chưa cài) | 0x08 đến 0x09 | PING kiểm tra còn sống (mục 6.5); DATA_JOIN mở một kênh dữ liệu cho phiên (mục 6.3). |
| OK, ERR, LIST_RESP | 0x10 đến 0x12 | Tracker trả lời: thành công; lỗi (kèm mã lỗi và mô tả); danh sách file (nhiều frame, frame cuối bật bit 0 của flags). Cuối phiên, người tải cũng dùng OK/ERR báo kết quả. |
| PONG (đề xuất, chưa cài) | 0x13 | Tracker trả lời PING. |
| SEND_REQ, GET_OK, BUSY | 0x20 đến 0x22 | Tracker mở phiên: SEND_REQ bảo nguồn bắt đầu gửi; GET_OK báo người tải dung lượng và số chunk; BUSY: nguồn đang bận. |
| CHUNK, ACK, NACK, REQ_RANGE, DONE | 0x30 đến 0x34 | CHUNK: dữ liệu một chunk; ACK: đã ghi xuống đĩa (kèm rwnd, đã cài — mục 6.1); NACK: xin gửi lại chunk hỏng (kèm rwnd); REQ_RANGE: xin gửi lại một khoảng (kèm rwnd); DONE: đã gửi hết, kèm SHA-256 cả file. |
| CANCEL, ABORT, SOURCE_GONE | 0x40 đến 0x42 | CANCEL: người tải xin hủy; ABORT: Tracker bảo nguồn dừng; SOURCE_GONE: nguồn không còn file hoặc mất kết nối. |

Mã lỗi trong ERR: BAD_FRAME, NOT_JOINED, ALREADY_JOINED, NAME_TAKEN, BAD_USERNAME, BAD_FILENAME, BAD_SIZE, ALREADY_SHARED, NOT_FOUND, OWNER_OFFLINE, SELF_GET, TIMEOUT, NO_PROGRESS, FILE_IO, HASH_MISMATCH, UNKNOWN_TYPE và FULL (catalog hoặc bảng phiên đầy). Payload của từng loại, mã lỗi và các hằng số (64 KB, W, các mốc thời gian) đã ghi trong `docs/protocol.md` và `common/protocol.h`; các mã "đề xuất" sẽ được bổ sung khi cài đặt mục 6.

### 3.6. Mã hoá tuỳ chọn cho nội dung file (`--key`) — **đã cài đặt**

Theo mặc định payload của CHUNK (nội dung file thật) đi qua Tracker ở dạng thường (plaintext) — Tracker chỉ chuyển tiếp byte thô nên không cần hiểu nội dung, nhưng ai chặn được gói tin trên đường truyền vẫn đọc được. Để chống nghe lén thụ động, peer có thể khởi động kèm `--key <chuỗi bí mật>`: cả hai bên (người chia sẻ và người tải) phải dùng **cùng một khoá** đặt trước ngoài băng (out-of-band, giống mật khẩu Wi-Fi), Tracker không cần và không biết khoá này.

- Cơ chế: `common/cipher.c` sinh keystream bằng SHA-256 (đã có sẵn, không dùng thư viện ngoài) theo công thức `SHA256(key || transfer_id || chunk_id || counter)`, rồi XOR với payload của CHUNK. Mỗi chunk của mỗi phiên tải có keystream riêng (nhờ `transfer_id`+`chunk_id` trong khoá đầu vào của hàm băm) nên không bị lặp lại giữa các chunk khác nhau.
- CRC32 của frame luôn tính trên bản rõ (trước khi mã hoá ở nguồn, sau khi giải mã ở người tải) nên cơ chế phát hiện hỏng/mất gói (NACK, REQ_RANGE, mục 3.2) hoạt động y hệt dù có bật mã hoá hay không.
- Nếu hai bên đặt `--key` khác nhau: mọi chunk đều sai CRC32 sau khi giải mã → NACK liên tục → hết `MAX_RETRIES` → phiên báo lỗi `TIMEOUT`, không treo, không crash (đã kiểm tra thủ công).
- Không truyền `--key` ở peer nào thì hành vi giữ nguyên như trước (plaintext) — mặc định không đổi, không ảnh hưởng tới các test đã có.
- **Giới hạn đã biết:** đây là mã hoá đối xứng khoá dùng chung đơn giản (tự viết trên nền SHA-256 có sẵn), đảm bảo **tính bí mật** (confidentiality) chống nghe lén thụ động kể cả từ chính Tracker, nhưng CRC32 không phải MAC nên **không chống được giả mạo chủ động** (một kẻ tấn công chủ động có thể sửa ciphertext và không bị CRC32 phát hiện nếu khéo tính lại); JOIN/SHARE/GET (kênh điều khiển) vẫn không mã hoá. Đây là lựa chọn có chủ đích để giữ đơn giản, không phải thiếu sót.

## 4. Xử lý lỗi, phục vụ đồng thời và kiểm tra đầu vào (đã cài đặt)

Tracker chạy một luồng với poll() nên một client chậm không chặn client khác, và mọi dữ liệu từ mạng đều bị kiểm tra trước khi dùng.

### 4.1. Các tình huống lỗi và đặc biệt

| Tình huống | Cách xử lý |
|---|---|
| Người tải bấm hủy | Peer gửi CANCEL; Tracker báo ABORT cho nguồn và đóng phiên; người tải xóa .part. Catalog không đổi. |
| Nguồn gỡ file (UNSHARE) hoặc rớt mạng giữa chừng | Tracker gửi SOURCE_GONE cho mọi người đang tải file đó (họ dừng, xóa .part, báo lỗi) và gỡ file khỏi catalog (rớt mạng thì gỡ mọi file của nguồn). |
| Nguồn xóa hoặc sửa file trên đĩa | Khi được yêu cầu gửi, nguồn kiểm tra lại dung lượng; không mở được, dung lượng khác hoặc đọc lỗi giữa chừng thì báo ERR, Tracker đổi thành SOURCE_GONE cho người tải. |
| Nhiều người cùng tải một nguồn | Mỗi nguồn phục vụ tối đa 10 phiên cùng lúc (K = 10, `SESSIONS_PER_SOURCE` trong `common/protocol.h`); hết chỗ thì Tracker trả BUSY để thử lại sau. Mỗi người tải một file một lúc. |
| Người tải rớt mạng đột ngột | Tracker báo ABORT cho nguồn, đóng phiên, xóa người đó khỏi danh sách online. |
| Người tải đọc quá chậm (bộ đệm đầy) | Thiết kế cơ sở: cửa sổ W đầy nên bên gửi tự chậm lại; hàng đợi gửi tới client vượt 1 MB thì Tracker coi client bị treo và đóng kết nối. Thiết kế bổ sung ở mục 6.4 (mốc cao/thấp) chưa cài. |
| Tracker mất kết nối | Thiết kế bổ sung ở mục 6.5 (PING/PONG, tự nối lại, đăng ký lại file) — chưa cài. |
| Phiên đứng im quá lâu | 30 giây không có frame nào của phiên được chuyển tiếp thì Tracker hủy phiên: ABORT cho nguồn, ERR NO_PROGRESS cho người tải. |
| Chunk hỏng hoặc thiếu | NACK hoặc REQ_RANGE; nguồn chỉ gửi lại đúng các chunk đó (mục 3.2). |
| Gói đến sau khi phiên đã đóng | Tracker và Peer lặng lẽ bỏ qua frame có mã phiên không còn tồn tại hoặc gửi sai vai (ví dụ nguồn còn gửi CHUNK khi ABORT chưa tới nơi). |
| GET và UNSHARE đến cùng lúc | Tracker xử lý theo thứ tự đến: UNSHARE trước thì GET báo không tìm thấy; GET trước thì phiên được mở rồi nhận SOURCE_GONE. |

### 4.2. Phục vụ nhiều client cùng lúc

**Vấn đề.** Nếu Tracker đứng chờ gửi cho một người mạng chậm thì mọi client khác phải chờ theo.

**Cách làm.** Tracker chạy một luồng, dùng poll() theo dõi mọi kết nối cùng lúc, mọi socket đặt non-blocking. Mỗi kết nối có bộ đệm nhận (gom byte đến khi đủ một frame) và hàng đợi gửi (dữ liệu chưa gửi được, tối đa 1 MB). Mỗi vòng lặp làm lần lượt:

1. poll() chờ tối đa 500 ms xem kết nối nào có dữ liệu đến hoặc gửi tiếp được.
2. Với mỗi kết nối có việc: đọc, tách frame đầy đủ, xử lý từng frame, gửi tiếp hàng đợi.
3. Kiểm tra thời gian: frame gửi dở quá 5 giây, phiên đứng im quá 30 giây.
4. Dọn các kết nối đã đánh dấu đóng: gỡ file khỏi catalog, báo các phiên liên quan, rồi mới giải phóng.
5. Nhận kết nối mới.

Kết nối cần đóng chỉ được đánh dấu rồi dọn một lượt ở bước 4, vì xóa ngay giữa vòng lặp thì danh sách đang duyệt trỏ vào thứ đã bị xóa. Mỗi vòng chỉ đọc tối đa 16 lần trên một kết nối để một peer gửi liên tục không chiếm hết thời gian của peer khác.

**Vì sao một luồng.** Không cần khóa (mutex), tránh deadlock và race condition khi cùng sửa catalog; đổi lại chỉ dùng một nhân CPU, đủ cho quy mô bài tập.

**Đánh đổi khi nhiều người cùng tải từ một nguồn (đo thực tế trên localhost, máy 16 core).** Peer (bên chia sẻ) cũng chỉ một luồng như Tracker, nên đọc đĩa + tính CRC32 (và mã hoá nếu dùng `--key`, mục 3.6) cho *tất cả* phiên đang gửi đều chạy tuần tự trên cùng một luồng đó:

| | 1 người tải | 10 người tải cùng lúc (K=10) |
|---|---|---|
| File 20 MB | 0,52 s, ~38 MB/s | 2,6 s, ~77 MB/s gộp (≈2×, không phải ≈10×) |
| File 1 GB | 30,6 s, ~35 MB/s | 142,8 s, ~75 MB/s gộp (≈2,1×) |
| CPU tiến trình nguồn | thấp | tăng dần và **bão hoà gần 100% một nhân** (đo được với file 1 GB) |
| Tính đúng dữ liệu | OK | OK ở cả hai cỡ file, toàn bộ bản tải về khớp SHA-256 với bản gốc |

Tỷ lệ chậm lại (~2×) giống hệt nhau dù file nhỏ (20 MB) hay lớn gấp 50 lần (1 GB), và CPU nguồn đo được tiến thẳng lên gần bão hoà một nhân khi thử với file 1 GB — hai điều này cùng xác nhận đây là giới hạn ổn định do kiến trúc, không phải nhiễu đo đạc. Tức là tăng `SESSIONS_PER_SOURCE` lên 10 (mục 4.1) đúng về giao thức — Tracker cho vào đủ 10 phiên, dữ liệu vẫn toàn vẹn — nhưng **không giúp tổng tốc độ nhanh gấp 10 lần**, vì nút thắt không nằm ở Tracker (Tracker vẫn chỉ relay byte thô, RAM vẫn thấp) mà ở chính một luồng CPU của peer nguồn, bị 10 phiên chia nhau. Đây là đánh đổi "phục vụ được nhiều người hơn" chứ không phải "nhanh hơn cho từng người", và là hệ quả tất yếu của thiết kế đơn luồng ở trên (đã tồn tại từ K=2, chỉ rõ hơn khi K lớn) — ghi nhận là giới hạn đã biết, không sửa trong thiết kế cơ sở vì cần đổi cách peer đọc đĩa/gửi (đa luồng hoặc async I/O), rủi ro cao hơn lợi ích ở quy mô bài tập này.

**Phía Peer.** Peer cũng dùng poll() để vừa nghe lệnh người dùng vừa gửi nhận chunk, và cứ 100 ms kiểm tra để gửi lại chunk quá hạn và in tiến trình. Tracker trả lời lệnh thường theo đúng thứ tự nhận nên Peer ghép câu trả lời với lệnh đầu tiên trong danh sách lệnh đã gửi; frame của phiên tải thì dựa vào transfer_id.

### 4.3. Kiểm tra dữ liệu đầu vào

Nguyên tắc: không tin dữ liệu nhận từ mạng, kiểm tra trước khi dùng.

- **Tên file:** dài 1 đến 255 byte, không chứa `/` hay `\`, không là "." hoặc ".." (chặn tên như `../../abc` ghi ra ngoài thư mục tải về). Tracker kiểm tra khi nhận SHARE; Peer kiểm tra lại trước khi tải và chỉ ghi vào thư mục tải về (mặc định `download/`, đổi bằng `--dl`).
- **Thông tin phiên tải:** Peer kiểm tra chủ file, tên file đúng với cái đã xin, chunk đúng 16 KB, số chunk khớp dung lượng. Sai thì hủy tải.
- **Username:** 3 đến 32 ký tự gồm chữ, số, gạch dưới; trùng người đang online thì báo NAME_TAKEN.
- **Dung lượng file:** lớn hơn 0 và không quá 2 GiB. Người tải tự đếm byte nhận được: vượt dung lượng đã khai thì hủy, cuối cùng thiếu hay thừa là file sai.
- **Payload:** phải đúng khuôn, đủ byte, không thừa; sai thì trả BAD_FRAME.
- **Trùng tên và ghi đè:** catalog nhận diện file bằng cặp (chủ file, tên file) nên hai người chia sẻ file cùng tên không đụng nhau. File tải vào `.part` rồi mới đổi tên; nếu tên đã có thì thêm số, ví dụ `report (1).pdf`.

## 5. Kiểm thử và kết quả (bản cơ sở đã chạy thật)

Kiểm thử dùng hai chương trình giả và hai kỹ thuật gây lỗi, để mỗi người kiểm tra phần của mình mà không chờ người kia và để chứng minh các cơ chế gửi lại thật sự chạy.

### 5.1. Phương pháp

- `fake_peer`: peer giả chạy theo kịch bản, kể cả gửi frame sai khuôn hoặc gửi dở, dùng để kiểm thử Tracker.
- `fake_tracker`: Tracker giả, dùng để kiểm thử Peer.
- So khớp file: script chạy Tracker và Peer thật rồi so SHA-256 của file gốc với file tải về.
- Gây lỗi trong chương trình (fault injection): khi làm nguồn, `--fault-drop=3,7` bỏ không gửi chunk 3 và 7, `--fault-corrupt=5` làm hỏng chunk 5 (lỗi chỉ xảy ra ở lần gửi đầu); khi làm người tải, `--fault-delay=MS` làm chậm mỗi ACK MS mili giây. Nguồn in số chunk đã gửi lại, người tải in số NACK và REQ_RANGE để đối chiếu.
- Mạng xấu: `tc netem` (mục 7.2) — script đã viết (`tests/netem.sh`) nhưng cần `sudo` nên **chưa chạy được trên máy hiện tại**; sẽ chạy ở Bước 2 của mục 9.2. Toàn bộ bộ test còn lại đã chạy lại với AddressSanitizer, UBSan để dò lỗi bộ nhớ.

### 5.2. Kết quả đã chạy được

Lệnh `make test` chạy toàn bộ trong khoảng 10 giây; thêm `SLOW=1` để chạy cả những trường hợp phải chờ hết giờ thật (10 s, 30 s).

| Bộ test | Nội dung | Kết quả |
|---|---|---|
| `unit_test` | Đóng gói, đọc header và payload; CRC32, SHA-256 (so với giá trị chuẩn); kiểm tra tên | 50/50 |
| `e2e_join.sh` | Username sai, trùng; lệnh trước khi JOIN; magic sai; length quá lớn; frame gửi dở 5 giây; 3 client cùng lúc | 15/15 |
| `e2e_catalog.sh` | Chia sẻ, gỡ, danh sách, tìm kiếm; kiểm tra đầu vào; 2000 file (nhiều frame); file biến mất khi peer thoát; SOURCE_GONE; CANCEL→ABORT; BUSY | 11/11 |
| `e2e_transfer.sh` | File 1 B, 16 KB, 16 KB + 1 B, 20 MB; không ghi đè; 2 người tải cùng lúc; tiêm lỗi; hủy tải; gỡ file giữa chừng; nguồn và người tải bị tắt đột ngột; bộ nhớ Tracker | 33/33 |
| `e2e_transfer.sh` (`SLOW=1`) | Thêm: ACK trễ quá 10 giây nên nguồn tự gửi lại; nguồn im lặng 30 giây nên Tracker hủy phiên | 37/37 |
| `netem.sh` | Tải file, tiêm lỗi, hủy tải, gỡ file khi mạng trễ và mất gói | Chưa chạy — cần sudo trên máy thật, xếp vào mục 7 |
| `make asan` + `make test` | AddressSanitizer, UBSan: truy cập bộ nhớ sai, dùng sau khi giải phóng, rò rỉ, tràn số | Không phát hiện lỗi nào |

Một số kết quả cụ thể (đo trên localhost, WSL2 — khác với mạng thật sẽ đo ở mục 7):

- **Tốc độ:** file 20 MB (1221 chunk) tải xong trong khoảng 0,2 giây (~98 MB/s); SHA-256 khớp với lệnh `sha256sum`.
- **Bộ nhớ Tracker:** sau khi chuyển tiếp khoảng 70 MB qua nhiều phiên (có lúc 2 phiên 20 MB chạy song song), Tracker chỉ dùng tối đa khoảng 2,4 MB RAM. Khớp với thiết kế: Tracker chỉ chuyển tiếp, không giữ file, và cửa sổ W giới hạn lượng dữ liệu tồn lại.
- **Tiêm lỗi** trên file 2 MB (123 chunk): bỏ chunk 3, 7, 122 (chunk cuối) và làm hỏng chunk 5. Người tải gửi đúng 1 NACK (chunk 5 sai CRC32) và 3 REQ_RANGE: 3–3 và 7–7 được phát hiện ngay khi số chunk nhảy cóc; 122–122 được phát hiện khi nhận DONE. Nguồn chỉ gửi lại đúng 4 chunk, và file tải về khớp SHA-256.
- **ACK đến trễ:** khi người tải làm chậm ACK quá 10 giây với file 9 chunk (nhiều hơn cửa sổ W = 8), nguồn tự gửi lại các chunk quá hạn, người tải bỏ qua các chunk trùng, và file vẫn đúng.

Kết quả này xác nhận giao thức ở mục 3 và 4 chạy đúng trên localhost; phần còn thiếu là số liệu hiệu năng trên **mạng thật có độ trễ và mất gói**, sẽ đo ở mục 7.

## 6. Thiết kế mở rộng (6.1 đã cài đặt, 6.2–6.5 còn ở mức thiết kế)

Năm cải tiến dưới đây khắc phục hạn chế của bản W = 8: tốc độ thấp khi mạng có độ trễ, lệnh kẹt sau hàng đợi chunk, bộ đệm đầy làm đóng cả client, và Tracker mất kết nối. Điểm nào cần số đo (tốc độ, số kênh, ngưỡng) được đưa vào khảo sát ở mục 7. **Mục 6.1 (RWND) đã code và test; mục 6.2 đến 6.5 chưa có dòng code nào.**

### 6.1. Cho RWND vào header — **đã cài đặt**

**Trạng thái.** Phần này đã code trong `common/protocol.h`, `common/frame.{h,c}`, `common/conn.{h,c}`, `peer/upload.c`, `peer/download.c` (phiên bản giao thức lên 2); 50 + 15 + 11 + 33 + 37 test cũ vẫn pass sau khi đổi, cộng một test đơn vị đã cập nhật cho đúng version mới (mục unit_test). Thử thủ công một lượt tải 20 MB (1280 chunk) trên localhost vẫn ra đúng SHA-256, 0 NACK/REQ_RANGE.

**Đơn giản hoá so với thiết kế ban đầu.** Thiết kế gốc dưới đây giả định một luồng nhận riêng và một luồng ghi đĩa riêng để rwnd phản ánh đúng tốc độ ghi đĩa so với tốc độ mạng. Nhưng Peer (như Tracker) đang theo đúng triết lý "một luồng, poll() non-blocking" đã chọn ở mục 4.4, nên nhóm **không** thêm pthread chỉ cho riêng tính năng này. Thay vào đó:

- Mỗi phiên tải giữ một bộ đếm `pending` = số chunk đang ở trạng thái "đã xin gửi lại" (do CRC32/độ dài sai, ghi đĩa lỗi, hoặc bị phát hiện bỏ sót) nhưng nguồn chưa gửi lại xong.
- `rwnd` gửi kèm mọi ACK/NACK/REQ_RANGE = `RWND_MAX_INFLIGHT` (32) trừ `pending`, tối thiểu 0. Vì `pwrite()` ở Peer chạy đồng bộ ngay trong vòng xử lý frame (không có hàng đợi ghi riêng), một chunk hợp lệ được ghi và ACK gần như ngay lập tức nên không chiếm slot lâu; `rwnd` chỉ co lại thật sự khi backlog NACK/REQ_RANGE tăng lên (nhiều chunk hỏng/bị bỏ sót cùng lúc), đúng tinh thần "co lại khi bên nhận đang quá tải xử lý lỗi", dù nguyên nhân cụ thể (tốc độ ghi đĩa chậm hơn mạng) không xảy ra trong kiến trúc đồng bộ hiện tại.
- Bên gửi (`upload.c`) giữ `u->rwnd`, khởi tạo bằng `WINDOW_W` (8) lúc chưa có phản hồi nào, rồi cập nhật bằng giá trị rwnd mới nhất từ mọi ACK/NACK/REQ_RANGE nhận được (chặn trên ở `RWND_MAX_INFLIGHT`). Điều kiện gửi chunk mới trong `pump()` đổi từ `inflight < WINDOW_W` thành `inflight < u->rwnd`.
- Tracker không cần sửa: relay đã chuyển tiếp nguyên header (mục 3.1), byte rwnd tự động đi theo.

Hệ quả: cửa sổ gửi không còn cố định ở 8 mà tự giãn tới 32 chunk (512 KB) ngay khi bên nhận không có gì phải xin gửi lại — đúng mục tiêu "tăng tốc độ khi mạng có độ trễ" của mục này, dù cơ chế co giãn đơn giản hơn bản thiết kế gốc (không có áp lực thật từ tốc độ ghi đĩa, vì Peer ghi đồng bộ và đủ nhanh trong mọi kịch bản kiểm thử hiện tại).

**Vấn đề.** Với cửa sổ cố định, tốc độ tối đa là v_max = W × 16 KB / RTT, trong đó RTT là thời gian chunk đi từ nguồn qua Tracker tới người tải rồi ACK quay về (gấp đôi mạng nối thẳng).

v_max = W × 16 KB / RTT

Khi mạng có độ trễ, W = 8 (128 KB) thành nút cổ chai. Bảng dưới tính từ công thức (cận trên, bỏ qua TCP và mất gói); các mạng là giả định minh họa, không phải số đo.

| Mạng giả định | RTT (ms) | Băng thông (Mbit/s) | Chunk cần để lấp đầy đường | Tối đa với W = 8 (Mbit/s) | Tối đa với 32 chunk (Mbit/s) |
|---|---|---|---|---|---|
| LAN có dây | 2 | 100 | 2 | 100 | 100 |
| Wi-Fi | 20 | 50 | 8 | 50 | 50 |
| 4G / hotspot | 80 | 20 | 13 | 13 | 20 |
| Xa / VPN | 200 | 20 | 31 | 5 | 20 |

**Cách làm theo thiết kế gốc (tham khảo — phần "hai luồng" dưới đây KHÔNG được cài nguyên bản, xem lý do đơn giản hoá ở trên).** Dùng lại byte reserved của header để chứa RWND (số chunk bên nhận còn nhận thêm được), nên header vẫn 22 byte; tăng version lên 2 (mục 3.1) — **phần nâng version này đã cài đúng như mô tả**.

- Bên nhận có hồ 32 slot chunk (512 KB) mỗi phiên. Luồng nhận đọc chunk từ socket vào một slot rồi đưa vào hàng đợi ghi; một luồng ghi riêng chạy pwrite(), giải phóng slot rồi gửi ACK kèm rwnd mới. Phải tách hai luồng như vậy: nếu một luồng vừa nhận vừa chạy pwrite() xong rồi mới ACK thì lúc ACK slot luôn đã trống và rwnd không bao giờ giảm. Khi đĩa chậm hơn mạng, slot tích lại trong hàng đợi ghi nên rwnd giảm. Slot bị chiếm từ lúc nhận chunk đến khi pwrite() xong; rwnd = số slot trống, chia đều khi có nhiều kênh. *(Bản đã cài không dùng luồng ghi riêng; rwnd tính theo backlog NACK/REQ_RANGE thay vì độ sâu hàng đợi ghi — xem phần "Đơn giản hoá" ở trên.)*
- Bên gửi giữ số chunk chưa ACK không vượt min(rwnd mới nhất, 32 / N), N là số kênh dữ liệu (N = 1 ở bản đã cài vì mục 6.2/6.3 — nhiều kênh — chưa cài). Lúc đầu dùng 8 như thiết kế cơ sở, mỗi ACK cập nhật lại — **đã cài đúng như mô tả**.
- rwnd = 0: bên gửi ngừng gửi chunk mới — **đã cài**: điều kiện `inflight < rwnd` trong `pump()` tự nhiên dừng khi rwnd = 0. Khi có slot trống, bên nhận gửi một ACK cập nhật (lặp lại chunk_id của ACK gần nhất, kèm rwnd mới). TCP đã bảo đảm giao đủ nên ACK này không thể mất, không cần gói thăm dò.
- Trần 32 chunk giữ dữ liệu tồn ở Tracker tối đa 512 KB mỗi phiên, dưới hàng đợi gửi 1 MB. Với một kênh, tốc độ tối đa tăng gấp 4 so với W = 8 khi người tải đủ nhanh.

### 6.2. Lập riêng kênh điều khiển

Ở thiết kế cơ sở (đã cài đặt), mọi thứ đi chung một kết nối nên CANCEL, ABORT, LIST có thể kẹt sau hàng đợi chunk. Thiết kế mới (chưa cài): mỗi peer giữ một kết nối điều khiển cố định và mở các kết nối dữ liệu theo từng phiên, giống FTP tách cổng lệnh và cổng dữ liệu.

| Kênh | Tồn tại | Chở gì |
|---|---|---|
| Điều khiển (1 mỗi peer) | Suốt thời gian online | JOIN, QUIT, SHARE, UNSHARE, LIST, SEARCH, GET, OK, ERR, LIST_RESP, SEND_REQ, GET_OK, BUSY, CANCEL, ABORT, SOURCE_GONE, PING, PONG |
| Dữ liệu (N mỗi phiên) | Từ GET_OK / SEND_REQ đến hết phiên | CHUNK, ACK, NACK, REQ_RANGE, DONE |

**Lợi ích.** Lệnh không kẹt sau chunk; khi hàng đợi dữ liệu đầy chỉ đóng kênh dữ liệu, kết nối điều khiển và catalog giữ nguyên (ở thiết kế cơ sở, mục 4.1 đóng cả client và gỡ file khỏi catalog).

### 6.3. Gửi nhiều kênh đồng thời và ngưỡng tối thiểu

**Cách chạy.**

1. Sau GET_OK / SEND_REQ, mỗi bên mở N kết nối tới Tracker và gửi frame DATA_JOIN (transfer_id, số thứ tự kênh c). Tracker ghép kênh c của nguồn với kênh c của người tải.
2. Chunk k đi kênh k mod N. Trong một kênh TCP vẫn giữ thứ tự nên quy tắc "nhảy cóc là mất" (mục 3.2) chỉ áp dụng trong từng kênh: đang chờ chunk c + N mà nhận c + 2N thì REQ_RANGE c + N. Giữa các kênh, chunk đến lệch thứ tự là bình thường.
3. DONE gửi trên mọi kênh, cùng SHA-256. Bên nhận xin lại phần thiếu (REQ_RANGE) sau khi nhận đủ DONE của cả N kênh; bảng trạng thái chunk chung giúp pwrite() đúng chỗ.
4. Nguồn đọc đĩa tuần tự và đưa chunk vào hàng của kênh tương ứng nên vẫn tính SHA-256 khi gửi; hàng kênh nào đầy thì tạm ngừng đọc. Mỗi kênh có rwnd riêng; 32 chunk chia cho N kênh, N = 4 cho 8 chunk mỗi kênh, đúng bằng W ở thiết kế cơ sở.
5. Một kênh dữ liệu bị đứt thì hủy cả phiên (ABORT cho nguồn, ERR cho người tải) và đóng các kênh còn lại, vì chia lại chunk sang kênh khác làm bảng trạng thái phức tạp hơn nhiều so với lợi ích. Người tải phải tải lại (giữ `.part` để tải tiếp ở mục 8.1).

**Ngưỡng tối thiểu số kênh.**

| Dung lượng file | Số kênh dữ liệu |
|---|---|
| Dưới 1 MB (64 chunk) | 1 |
| Từ 1 MB trở lên | N = 4 (đổi bằng tùy chọn `--streams`) |

Mỗi kênh thêm tốn một lần bắt tay TCP và một chỗ trong 128 kết nối của Tracker, trong khi file nhỏ xong trước khi kênh thêm kịp có lợi. Ngưỡng 1 MB và N = 4 là đề xuất, sẽ chỉnh theo số đo ở mục 7. Mỗi phiên N = 4 chiếm 8 kết nối dữ liệu (chưa kể mỗi peer online giữ thêm 1 kết nối điều khiển), nên 128 kết nối chỉ chạy được tối đa khoảng 16 phiên như vậy; khi hết chỗ thì GET trả BUSY như hiện nay, hoặc nâng giới hạn 128, hoặc giảm N.

**Vì sao nhiều kênh có lợi.** Thông lượng một kết nối TCP tỉ lệ nghịch với căn bậc hai của tỉ lệ mất gói (Mathis và cộng sự, 1997), và khi một kênh mất gói thì chỉ các chunk sau nó trên kênh đó phải chờ (head-of-line blocking), các kênh khác vẫn chạy.

### 6.4. Giả sử bộ đệm đầy

Nguyên tắc: đầy thì dừng bên phát, không bỏ dữ liệu và không kéo cả client xuống. Có bốn bộ đệm, mỗi bộ có mốc đầy và cách xử lý riêng.

| Bộ đệm | Dung lượng | Khi đầy | Kết quả |
|---|---|---|---|
| Slot nhận của người tải | 32 chunk (512 KB) mỗi phiên | rwnd = 0 | Nguồn ngừng gửi. Chunk gửi vượt rwnd bị bỏ và NACK, tính vào giới hạn 3 lần gửi lại |
| Hàng đợi gửi của Tracker tới mỗi kết nối | 1 MB | Quá mốc cao 768 KB: Tracker tạm không đọc kênh dữ liệu của bên gửi (bỏ POLLIN), TCP đẩy ngược về nguồn. Xuống mốc thấp 256 KB thì đọc lại | Không mất dữ liệu, không đóng kết nối |
| Hàng đợi của Tracker, vẫn đầy quá 30 giây | 1 MB | Peer đầu kia đứng im hoặc bị treo | Hủy phiên: ABORT cho nguồn, ERR NO_PROGRESS cho người tải; chỉ đóng kênh dữ liệu |
| Hàng đợi gửi của nguồn | 256 KB | Nguồn tạm ngừng đọc đĩa (**đã có ở bản cơ sở, mục 3.3**) | RAM không phình |

Khi nguồn bị chặn, đồng hồ 10 giây của các chunk đang chờ ACK tạm dừng để không gửi lại oan. Bộ đệm nhận của Tracker không bao giờ "đầy" vì mỗi kết nối chỉ giữ một frame lớn nhất (mục 3.1). Mốc cao 768 KB là lớp bảo vệ thứ hai, phòng khi peer lỗi bỏ qua rwnd; bình thường trần 32 chunk đã giữ dữ liệu tồn ở Tracker dưới 512 KB. **Hàng đầu và hàng ba của bảng trên đã có sẵn trong bản cơ sở đã cài đặt (giới hạn 1 MB và hủy phiên 30 giây, mục 4.1); phần mốc cao/mốc thấp 768/256 KB là phần thêm, chưa cài.**

### 6.5. Tracker mất kết nối

Mọi phiên tải đều đi qua Tracker nên cần xét cả chiều ngược lại với peer rớt.

**Phát hiện.** Kênh điều khiển thêm PING (0x08) và PONG (0x13). Peer gửi PING mỗi 10 giây nếu không có frame nào đi qua. Peer coi là mất Tracker khi một trong các điều kiện sau xảy ra: sau 30 giây không nhận được gì từ Tracker; read() trả 0 hoặc ECONNRESET; write() trả EPIPE (gửi bằng MSG_NOSIGNAL để không bị SIGPIPE giết). Cần PING vì khi mạng đứt êm TCP có thể không báo gì trong nhiều giờ; dùng PING ở tầng ứng dụng thay vì chỉ TCP keepalive vì keepalive mặc định rất dài (thường 2 giờ) và nhóm chủ động đặt được mốc 10 và 30 giây. Ngược lại, Tracker đóng kênh điều khiển của peer nào 30 giây không gửi gì (kể cả PING), nhờ vậy sớm nhận ra kết nối cũ đã chết khi peer nối lại.

| Khi Tracker mất | Xử lý |
|---|---|
| Peer đang tải | Dừng phiên, xóa `.part` như khi CANCEL, báo "mất kết nối Tracker" (giữ `.part` khi làm xong resume, mục 8.1). |
| Peer đang làm nguồn | Dừng gửi, đóng kênh dữ liệu; danh sách file chia sẻ trong `shares.c` vẫn giữ. |
| Peer đang rảnh | Lệnh cục bộ vẫn chạy; LIST, SEARCH, GET báo "chưa nối Tracker". |

**Nối lại.** Thử sau 1, 2, 4, 8 giây, tối đa 30 giây mỗi lần. Nối được thì gửi JOIN cùng username rồi SHARE lại toàn bộ file đang chia sẻ; nếu Tracker trả NAME_TAKEN (chưa nhận ra kết nối cũ đã chết) thì đợi vài giây thử lại. Tracker khởi động lại với catalog trống, không cần ghi catalog ra đĩa vì các peer đăng ký lại. Phiên đang chạy không nối lại được (transfer_id mất theo), phải tải lại.

## 7. Khảo sát mạng thông thường (đang làm)

Chưa có số liệu mạng thật, nên mục này nêu bốn cấu hình mạng điển hình cần khảo sát và cách đo; kết quả dùng để chọn W, số kênh N và ngưỡng 1 MB.

### 7.1. Bốn cấu hình đề xuất

RTT là cả vòng nguồn, Tracker, người tải, rồi ACK quay về (mục 6.1). Đây là cấu hình đề xuất, chưa phải số đã đo; khi đo sẽ dùng `ping` và `iperf3` ghi số thật.

| Cấu hình | RTT | Băng thông | Mất gói | Cách tạo |
|---|---|---|---|---|
| LAN có dây | 2 ms | 100 Mbit/s | 0 | Hai máy thật, hoặc netem |
| Wi-Fi | 20 ms | 50 Mbit/s | 0 đến 1% | Hai máy cùng Wi-Fi, hoặc netem |
| 4G / hotspot điện thoại | 80 ms | 20 Mbit/s | khoảng 1% | Phát hotspot, hoặc netem |
| Xa / VPN | 200 ms | 20 Mbit/s | 1 đến 2% | netem |

### 7.2. Giả lập mạng xấu bằng tc netem

Chạy trên localhost thì mạng quá tốt, không chứng minh được hệ thống chịu lỗi (đây là lý do kết quả mục 5 chỉ chạy trên localhost). Với netem (thêm độ trễ, mất gói, giới hạn tốc độ), TCP tự gửi lại gói mất nên chương trình chỉ thấy mạng chậm đi chứ không thấy chunk nào mất; việc kiểm tra NACK và REQ_RANGE do fault injection đảm nhiệm (mục 5.1). Script `tests/netem.sh` đã viết sẵn, đặt trễ 50 ms ± 10 ms, mất 5% gói, giới hạn 20 Mbit/s rồi chạy các kịch bản tải file, tiêm lỗi, hủy tải và gỡ file giữa chừng — **chỉ còn thiếu bước chạy thật với quyền sudo**.

**Lưu ý khi đặt netem trên lo.** Mỗi chunk đi qua `lo` hai lần (nguồn tới Tracker, Tracker tới người tải), ACK cũng vậy, nên một vòng chunk rồi ACK qua lo 4 lần:

- Độ trễ cộng cho mỗi lần qua: 50 ms cho vòng chunk rồi ACK khoảng 200 ms. Muốn đạt RTT mục tiêu thì đặt delay bằng RTT / 4.
- Giới hạn tốc độ dùng chung cho hai lần qua: 20 Mbit/s chỉ cho khoảng 10 Mbit/s đo được. Muốn đạt tốc độ mục tiêu thì đặt rate gấp đôi.
- Tỉ lệ mất gói áp dụng cho từng lần qua. Cách đo sạch hơn là dùng ba network namespace nối bằng veth, mỗi đường một netem.

### 7.3. Kế hoạch đo

Mỗi cấu hình tải file 20 MB theo ba kiểu (W = 8 một kênh và RWND một kênh — cả hai đã cài đặt, chỉ còn thiếu số đo mạng thật; RWND bốn kênh — cần cài mục 6.3 trước), ghi thời gian, MB/s, số NACK, REQ_RANGE và SHA-256 có khớp không. Cách đo ít tốn công nhất: chạy thử dưới netem với W = 8 rồi W = 32, mỗi cấu hình 3 lần lấy số giữa, rồi đối chiếu với bảng ở mục 6.1.

| Cấu hình | Kiểu | Thời gian (s) | MB/s | NACK | REQ_RANGE | SHA-256 khớp |
|---|---|---|---|---|---|---|
| LAN có dây | W = 8, một kênh | | | | | |
| LAN có dây | RWND, một kênh | | | | | |
| LAN có dây | RWND, bốn kênh | | | | | |
| Wi-Fi | W = 8, một kênh | | | | | |
| Wi-Fi | RWND, một kênh | | | | | |
| Wi-Fi | RWND, bốn kênh | | | | | |
| 4G / hotspot | W = 8, một kênh | | | | | |
| 4G / hotspot | RWND, một kênh | | | | | |
| 4G / hotspot | RWND, bốn kênh | | | | | |
| Xa / VPN | W = 8, một kênh | | | | | |
| Xa / VPN | RWND, một kênh | | | | | |
| Xa / VPN | RWND, bốn kênh | | | | | |

Bảng trên là mẫu, điền khi có số đo thật — dự kiến xong trong Bước 2 của mục 9.2 (tuần tới).

## 8. P2P và các kỹ thuật vượt NAT (chưa cài đặt, mới khảo sát lý thuyết)

P2P là hướng mở rộng; hướng làm là thử nối thẳng hai peer bằng UPnP rồi hole punching, và quay về relay nếu không nối được.

### 8.1. Hướng mở rộng

- **P2P:** Tracker gửi cho Peer A địa chỉ (IP, cổng) của Peer B để hai bên nối thẳng; dùng lại frame, chunk, ACK như relay nên tái sử dụng được phần lớn code. Vì phần lớn peer nằm sau NAT, thử theo thứ tự UPnP, rồi hole punching, mỗi bước tối đa 3 giây; không nối được thì quay về relay. Trình tự này giống ICE (RFC 8445): P2P là đường tối ưu, relay là đường đảm bảo.
- **Tải tiếp phần dở dang (resume):** khi mất kết nối, giữ `.part` và bảng chunk đã có (người tải vốn đã giữ bảng này trong lúc tải, chỉ cần lưu ra đĩa), lần sau chỉ xin phần còn thiếu.
- **Khác:** hàng chờ khi nguồn bận, tải nhiều file cùng lúc, giao diện đồ họa.

### 8.2. So sánh các kỹ thuật vượt NAT

| Kỹ thuật | Cách hoạt động | Giới hạn |
|---|---|---|
| UPnP IGD | Peer tìm router bằng SSDP (multicast UDP 239.255.255.250, cổng 1900), rồi gọi SOAP qua HTTP: AddPortMapping nhờ router mở cổng ngoài, ánh xạ tới (IP trong, cổng) trong một thời hạn; GetExternalIPAddress để biết IP công cộng. | Router phải hỗ trợ và bật; hay bị tắt ở mạng trường, công ty. Vô dụng khi IP WAN của router vẫn là địa chỉ riêng (CGNAT, NAT hai tầng). Máy nào trong LAN cũng mở được cổng nên có rủi ro bảo mật. |
| NAT-PMP / PCP (RFC 6886, 6887) | Cùng mục đích với UPnP, giao thức gọn hơn. | Router phải hỗ trợ. |
| STUN (RFC 8489) | Hỏi một server công cộng "thấy tôi ở địa chỉ nào" để biết (IP, cổng) ngoài. | Chỉ cho biết địa chỉ, không mở đường. |
| Hole punching | Tracker cho hai peer biết (IP, cổng) ngoài của nhau; cả hai cùng gửi (với TCP: cùng connect(), simultaneous open) để mỗi NAT tạo ánh xạ chiều ngược lại. Cần SO_REUSEADDR và SO_REUSEPORT để dùng chung cổng nội bộ cho kết nối tới Tracker và tới peer. | Hỏng với NAT symmetric (mỗi đích một cổng ngoài khác nhau); TCP khó hơn UDP. |
| Relay (TURN, hay Tracker của nhóm) | Đi vòng qua máy chủ công cộng; tốn băng thông Tracker nhưng chạy ở mọi nơi. | Không phụ thuộc loại NAT. |

Tóm lại: UPnP, NAT-PMP mở cổng nhờ router; STUN chỉ cho biết địa chỉ; hole punching cần cả hai bên phối hợp và không chạy với NAT symmetric; relay luôn chạy nên là đường dự phòng của hệ thống.

## 9. Phân công, tiến độ, hạn chế và kết luận

Bản cơ sở đã cài đặt và kiểm thử xong; khảo sát và phần mở rộng làm tiếp theo kế hoạch dưới đây.

### 9.1. Phân công

| Thành viên | Phụ trách |
|---|---|
| Lê Ngọc Huy (20225858) | Tracker: vòng lặp poll() non-blocking, ghép frame, hàng đợi gửi, catalog, chuyển tiếp dữ liệu, giới hạn phiên (BUSY), xử lý CANCEL, SOURCE_GONE và mất kết nối, kiểm tra đầu vào; viết fake_peer. |
| Nguyễn Minh Hiếu (20225626) | Peer: dòng lệnh, chia sẻ và tải file, gửi nhận chunk theo cửa sổ W, ghi đĩa từng chunk, CRC32, SHA-256, ACK, NACK, REQ_RANGE, hủy tải, hiển thị tiến trình; viết fake_tracker và các tùy chọn tiêm lỗi. |
| Cả hai | Thiết kế giao thức (protocol.md, protocol.h, Makefile); cùng kiểm thử toàn hệ thống và mạng xấu. Báo cáo: Huy viết mục 4.2, Hiếu viết mục 3.2, hai người cùng viết các mục còn lại. |

Tracker và Peer chỉ nói chuyện qua giao thức đã thống nhất nên hai phần gần như độc lập.

### 9.2. Kế hoạch thực hiện

| Bước | Nội dung | Trạng thái |
|---|---|---|
| 1. Chốt thiết kế | Thống nhất giao thức cơ sở (mục 3, 4) và các thiết kế mở rộng (mục 6) | **Xong** |
| 2. Khảo sát | Đo bốn cấu hình mạng (mục 7); ôn lý thuyết UPnP và vượt NAT (mục 8) | **Đang làm** — script netem đã viết, chưa chạy (cần sudo); lý thuyết NAT đã tổng hợp ở mục 8 |
| 3. Cài đặt bản cơ sở | Tracker và Peer relay theo mục 3 và 4, kèm kiểm thử (mục 5) | **Xong** — xem kết quả thật ở mục 5 |
| 4. Cài đặt mở rộng | RWND, xử lý bộ đệm đầy, kênh điều khiển với PING/PONG, nhiều kênh dữ liệu (mục 6) | **Đang làm** — RWND (mục 6.1) đã cài xong, bản đơn giản hoá, mọi test cũ vẫn pass; còn lại (6.2–6.5) chưa bắt đầu, chờ số liệu ở Bước 2 để chốt N và ngưỡng |
| 5. Hoàn thiện | README, báo cáo, demo; P2P nếu còn thời gian | **Đang làm** — README và báo cáo (bản này) đang hoàn thiện; demo và P2P chưa làm |

Vì bản cơ sở đã chạy đúng trên localhost trước khi có số đo mạng thật, thứ tự thực hiện trên thực tế là Bước 1 → 3 → (2 và 4 song song) → 5, thay vì 1 → 2 → 3 → 4 → 5 như dự kiến ban đầu: nhóm ưu tiên có một bản chạy được và test được sớm, rồi vừa cài phần mở rộng không phụ thuộc số đo (RWND, mục 6.1) vừa chờ đo mạng thật để chốt tham số cho các phần mở rộng còn lại (số kênh N, ngưỡng 1 MB).

### 9.3. Hạn chế của thiết kế cơ sở (đã cài đặt)

- Cửa sổ gửi nay co giãn theo rwnd tới tối đa 32 chunk thay vì cố định 8 (mục 6.1, đã cài), nhưng vẫn chỉ một kênh dữ liệu nên chưa tận dụng được nhiều đường TCP song song (mục 6.3, chưa cài); cũng chưa có số đo trên mạng thật có độ trễ (mục 7).
- Mỗi người chỉ tải một file một lúc; muốn tải file khác phải đợi xong hoặc hủy.
- Nếu nguồn xóa file trên đĩa mà không UNSHARE, file vẫn nằm trong catalog; người tải chỉ biết khi bấm tải (nhận SOURCE_GONE).
- Phiên đứng im 30 giây chỉ bị hủy, Tracker không đóng kết nối của bên bị treo (mục 4.1); thiết kế ở mục 6.4 chỉ đóng kênh dữ liệu của phiên.
- Tracker tìm trong catalog và bảng phiên bằng cách duyệt lần lượt, đủ nhanh với quy mô bài tập (tối đa 128 kết nối, 4096 file); catalog lớn hơn nhiều thì nên đổi sang bảng băm (hash table).

### 9.4. Kết luận

Thiết kế cơ sở không chỉ đáp ứng các yêu cầu của đề trên giấy mà **đã được cài đặt bằng C và kiểm thử đầy đủ** (mục 5): Tracker giữ catalog, hỗ trợ tìm kiếm, điều phối truyền file giữa hai client, và file lớn được truyền đúng và đủ nhờ chunk có đánh số, CRC32, gửi lại có chọn lọc và SHA-256 toàn file — toàn bộ các kịch bản ở mục 5.2 đều pass, kể cả khi cố ý tiêm lỗi hoặc giả lập tắt máy đột ngột. Trong các cải tiến ở mục 6, **RWND (mục 6.1) đã cài đặt xong** và không làm hỏng test nào cũ, cửa sổ gửi nay co giãn tới 32 chunk thay vì cố định 8. Việc còn thiếu là số liệu trên mạng thật (mục 7) để chốt số kênh N và ngưỡng 1 MB, cùng các cải tiến còn lại: xử lý bộ đệm đầy đầy đủ hơn, kênh điều khiển cùng PING/PONG, nhiều kênh dữ liệu (mục 6.2–6.5); P2P và vượt NAT là hướng phát triển sau cùng nếu còn thời gian.

## Phụ lục: Build và chạy

```sh
make                          # bin/tracker, bin/peer, bin/fake_peer, bin/fake_tracker, bin/unit_test
make test                     # toàn bộ test (~10 giây)
SLOW=1 tests/e2e_transfer.sh  # thêm các case chờ hết giờ 10 s và 30 s
sudo tests/netem.sh           # chạy trong điều kiện mạng xấu (tc netem) — chưa chạy được trên máy hiện tại

bin/tracker 9000
bin/peer 127.0.0.1 9000 bob
bin/peer 127.0.0.1 9000 alice --dl ./download
```

Lệnh trong Peer: `share <đường dẫn>`, `unshare <tên>`, `list`, `search <từ khóa>`, `get <chủ file> <tên>`, `cancel`, `status`, `wait`, `help`, `quit`.

## Tài liệu tham khảo

1. A. Keränen, C. Holmberg và J. Rosenberg, "Interactive Connectivity Establishment (ICE)", RFC 8445, IETF, 2018.
2. S. Cheshire và M. Krochmal, "NAT Port Mapping Protocol (NAT-PMP)", RFC 6886, IETF, 2013.
3. D. Wing (chủ biên), S. Cheshire, M. Boucadair, R. Penno và P. Selkirk, "Port Control Protocol (PCP)", RFC 6887, IETF, 2013.
4. M. Petit-Huguenin và cộng sự, "Session Traversal Utilities for NAT (STUN)", RFC 8489, IETF, 2020.
5. M. Mathis, J. Semke, J. Mahdavi và T. Ott, "The Macroscopic Behavior of the TCP Congestion Avoidance Algorithm", ACM SIGCOMM Computer Communication Review, 27(3), 1997.
6. UPnP Forum, "Internet Gateway Device (IGD) Standardized Device Control Protocol", phiên bản 2.
