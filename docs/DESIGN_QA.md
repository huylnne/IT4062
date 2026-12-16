# Hỏi–đáp nhanh: vì sao thiết kế như vậy

Tài liệu này gom các câu hỏi dễ bị hỏi khi bảo vệ/demo, mỗi câu trả lời
ngắn gọn kèm chỗ tra cứu chi tiết hơn trong `docs/BAO_CAO.md`. Mục tiêu:
đọc lướt 1 lần trước khi demo, không phải học thuộc.

## Kiến trúc tổng thể

**Vì sao chọn relay qua Tracker thay vì P2P trực tiếp ngay từ đầu?**
Relay chạy được ở mọi mạng vì cả hai peer chỉ cần nối được tới Tracker
(địa chỉ công khai, cố định); P2P trực tiếp bị NAT/tường lửa chặn phần
lớn trường hợp. Nhóm coi P2P là tối ưu thêm, relay là đường đảm bảo luôn
chạy được — giống triết lý ICE (RFC 8445): thử đường tối ưu trước, rơi
về đường đảm bảo nếu không được. (BAO_CAO.md mục 2.1, 8.1)

**Vì sao Tracker không giữ file, chỉ điều phối?**
Đề bài yêu cầu vậy; thêm nữa Tracker nhẹ hơn nhiều (đo thực tế: relay
hàng chục MB chỉ dùng ~2,4 MB RAM, mục 5.2), không tốn ổ đĩa, không giữ
bản sao dữ liệu riêng tư của người dùng.

**Vì sao một luồng (single-threaded) cho cả Tracker lẫn Peer, không
multi-thread?**
Không cần mutex/khoá khi sửa catalog hay bảng phiên dùng chung, tránh
hẳn deadlock và race condition — đánh đổi là chỉ dùng một nhân CPU. Ở
quy mô bài tập (tối đa 512 kết nối, 4096 file) điều này đủ nhanh; đã đo
và ghi nhận rõ cái giá phải trả ở câu tiếp theo. (mục 4.2)

**Cái giá của một luồng là gì, có số liệu không?**
Có: khi 10 người tải cùng lúc từ 1 nguồn, thông lượng gộp chỉ tăng
~2–2,1 lần (không phải ~10 lần), vì nguồn (peer chia sẻ) đọc đĩa + tính
CRC32 cho *mọi* phiên tuần tự trên cùng 1 luồng; CPU tiến trình nguồn đo
được tiến dần tới bão hoà 1 nhân. Tracker vẫn ổn (chỉ relay byte thô,
RAM thấp) — nút thắt nằm ở peer nguồn, không phải Tracker. Xem
`docs/PERFORMANCE.md` mục 2.2 và BAO_CAO.md mục 4.2 để có cả số liệu 20 MB
và 1 GB.

**Vì sao không multi-thread để sửa luôn giới hạn đó?**
Đã cân nhắc, không làm trong thiết kế cơ sở vì: (1) phải đổi cách đọc
đĩa/gửi (đa luồng hoặc async I/O), rủi ro bug cao hơn lợi ích ở quy mô
bài tập; (2) đây là tối ưu "phục vụ nhiều người nhanh hơn", không phải
yêu cầu bắt buộc của đề; (3) ghi nhận rõ ràng là giới hạn đã biết thay vì
giấu đi, minh bạch hơn là vá ẩu. (mục 9.3)

## Giao thức & khung dữ liệu (frame)

**Vì sao tự định nghĩa frame nhị phân, không dùng dòng lệnh text (như
HTTP)?**
TCP là dòng byte liên tục không có ranh giới message; nếu dùng lệnh
dạng chữ kết thúc bằng `\n` thì dữ liệu file (có thể chứa byte bất kỳ,
kể cả `\n`) dễ bị nhầm với ranh giới lệnh. Header cố định 22 byte +
trường `length` cho biết chính xác cần đọc thêm bao nhiêu byte để có
trọn 1 message. (mục 3.1)

**Vì sao header có trường `length` giới hạn 64 KB, không cho tuỳ ý?**
Chặn một peer lỗi/ác ý khai `length` cỡ GB khiến Tracker phải cấp phát
RAM khổng lồ rồi treo. Mỗi kết nối chỉ cần giữ 1 bộ đệm nhận vừa đúng 1
frame lớn nhất.

**Vì sao chunk 16 KB, không phải 1 KB hay 1 MB?**
Đủ nhỏ để: lỗi một chunk chỉ phải gửi lại một phần nhỏ (không phải gửi
lại cả file); bộ nhớ dùng để đọc/ghi không bao giờ vượt quá vài trăm KB
dù file nhiều GB (đọc/ghi từng chunk, không load cả file vào RAM). Đủ
lớn để không sinh quá nhiều overhead header (22 byte/chunk) so với dữ
liệu thật. 16 KB là điểm cân bằng thực dụng, không phải số có công thức
tối ưu tuyệt đối — có thể đổi được nếu đo cho thấy cần.

**Vì sao vừa có CRC32 vừa có SHA-256, không dùng 1 loại?**
Hai mục đích khác nhau: CRC32 kiểm tra nhanh *từng chunk* để biết gửi
lại đúng chunk nào (chi phí thấp, chạy mỗi chunk); SHA-256 là "dấu vân
tay" của *cả file* sau khi ghép xong, đảm bảo file cuối cùng đúng tuyệt
đối — không dùng SHA-256 cho từng chunk vì tốn CPU hơn nhiều so với
CRC32 mà mục tiêu "phát hiện lỗi nhanh, gửi lại đúng chỗ" không cần độ
an toàn mật mã học.

**Vì sao tự viết CRC32/SHA-256 thay vì dùng OpenSSL / thư viện ngoài?**
Để `make` chạy được ngay trên máy chấm bài mà không cần cài thêm thư
viện — giảm rủi ro "chạy trên máy em nhưng không chạy trên máy thầy".
Cả hai thuật toán đều chuẩn, có thể đối chiếu kết quả với `sha256sum`/
`crc32` hệ thống để kiểm tra đúng cài đặt.

**Vì sao cửa sổ gửi W = 8 (rồi co giãn RWND tới 32), không gửi hết một
lượt hoặc đợi từng ACK một?**
Gửi-rồi-đợi-ACK từng chunk một thì chậm (mất 1 RTT cho mỗi 16 KB); gửi
hết một lượt thì dữ liệu ùn lại ở Tracker (vi phạm nguyên tắc Tracker
không giữ nhiều). Cửa sổ trượt là trung dung chuẩn cho bài toán này
(giống TCP). W=8 giữ dữ liệu tồn ở Tracker ≤ 128 KB/phiên; RWND (mục
6.1) nới trần lên 32 (512 KB) khi bên nhận không có gì phải xin gửi lại,
để tăng tốc khi mạng có độ trễ (xem câu RWND bên dưới).

**RWND là gì, vì sao cần, và bản cài đặt có giống thiết kế gốc không?**
Vấn đề: với cửa sổ cố định, tốc độ tối đa = W × 16 KB / RTT — mạng có
độ trễ (RTT lớn) sẽ bị chặn tốc độ dù băng thông thật còn dư. RWND cho
bên nhận tự báo "tôi còn nhận thêm được bao nhiêu" trong chính header
ACK/NACK/REQ_RANGE, bên gửi co giãn cửa sổ theo đó (trần 32 chunk = 512
KB). **Lưu ý khi bị hỏi sâu:** bản đã cài đơn giản hoá so với thiết kế
gốc (gốc giả định có luồng ghi đĩa riêng để rwnd phản ánh tốc độ ghi
đĩa thật; bản cài dùng kiến trúc 1 luồng đã chọn, nên rwnd tính theo
số chunk đang chờ gửi lại — co lại khi nhiều NACK/REQ_RANGE tồn đọng,
không phải khi đĩa chậm). Đây là lựa chọn có chủ đích để không phá vỡ
triết lý "1 luồng, poll() non-blocking" chỉ vì 1 tính năng, không phải
làm thiếu rồi giấu. (mục 6.1 báo cáo giải thích đầy đủ)

**Vì sao giới hạn 10 phiên tải đồng thời cho mỗi nguồn (K=10), không phải
không giới hạn hay giới hạn khác?**
Không giới hạn thì một nguồn có thể bị quá tải (CPU đơn luồng, xem câu
"cái giá của 1 luồng"). K=10 là số đủ lớn để demo "nhiều người cùng tải"
có ý nghĩa mà vẫn kiểm thử được bằng tay/tự động trong thời gian hợp lý;
là tham số có thể chỉnh (`SESSIONS_PER_SOURCE` trong `common/protocol.h`),
không phải con số cứng về lý thuyết.

## Xử lý lỗi & kiểm thử

**Chunk mất gói thì phát hiện bằng cách nào, không cần hẹn giờ liên tục?**
TCP đảm bảo thứ tự byte trong 1 kết nối, nên nếu bên nhận đang chờ chunk
3 mà nhận được chunk 4, chunk 3 chắc chắn đã mất (không phải tới trễ) —
gửi REQ_RANGE ngay, không cần đợi timeout. Timeout 10 giây chỉ là lưới
an toàn cho trường hợp *chunk cuối cùng* mất (không có chunk sau để biết
bị nhảy cóc). (mục 3.2)

**Vì sao giới hạn gửi lại tối đa 3 lần/chunk rồi hủy phiên, không thử
mãi?**
Một phiên không bao giờ tự kết thúc (mạng hỏng thật sự, hoặc 2 bên gửi
`--key` khác nhau khiến CRC luôn sai) sẽ chiếm tài nguyên vô thời hạn
nếu không có giới hạn. 3 lần là đủ để chịu được nhiễu mạng thoáng qua mà
vẫn phát hiện được lỗi thật trong thời gian hữu hạn.

**Vì sao dùng `fake_peer`/`fake_tracker` thay vì chỉ test bằng 2 peer
thật?**
Để mô phỏng được các hành vi mà 1 cài đặt đúng sẽ không bao giờ tự làm
(gửi frame sai khuôn dạng, bỏ dở giữa chừng, header sai version...) —
cần "bên kia" cố tình sai để kiểm tra Tracker/Peer có từ chối đúng cách
hay không. Test với 2 peer thật chỉ kiểm tra được đường đi đúng (happy
path), không kiểm tra được khả năng chịu lỗi đầu vào.

**113 unit test + các e2e test chứng minh được điều gì, và KHÔNG chứng
minh được điều gì?**
Chứng minh: giao thức, encode/decode frame, CRC32/SHA-256, toàn bộ các
tình huống lỗi đã liệt kê (mục 4.1), đa luồng tải (1/2/4/8 streams),
reconnect, fault-injection... đều chạy đúng **trên localhost**. **Không**
chứng minh: hiệu năng trên mạng có độ trễ/mất gói thật (cần
`tests/netem.sh` chạy với sudo, chưa chạy được trong môi trường phát
triển — nói thẳng điều này nếu bị hỏi, đừng nhận là đã đo mạng thật).

## Bảo mật (`--key`)

**`--key` chống được gì, không chống được gì?**
Chống nghe lén thụ động (passive eavesdropping) kể cả từ chính Tracker
(payload CHUNK được XOR với keystream từ SHA-256(key‖nonce) trước khi
rời nguồn). **Không** chống giả mạo chủ động: CRC32 không phải MAC, nên
một kẻ tấn công chủ động có thể sửa ciphertext mà không chắc bị phát
hiện. Kênh điều khiển (JOIN/SHARE/GET...) không mã hoá. Đây là lựa chọn
có chủ đích giữ đơn giản (SHA-256 có sẵn, không thêm thư viện), không
phải không biết tới giới hạn này. (mục 3.6)

## Những điều chưa làm — nói thẳng khi bị hỏi

- Số liệu mạng có độ trễ/mất gói thật (`tests/netem.sh`) chưa chạy được,
  thiếu quyền `sudo` không tương tác trong môi trường phát triển.
- PING/PONG, tự nối lại khi mất Tracker (mục 6.5) và nhiều kênh dữ liệu
  qua DATA_JOIN (mục 6.2/6.3) đã cài đặt; P2P/UPnP/hole punching (mục 8)
  mới dừng ở khảo sát lý thuyết, chưa có dòng code nào. Lưu ý:
  `docs/BAO_CAO.md` hiện có phần mô tả các mục này là "chưa cài đặt" —
  bản báo cáo đó đã cũ hơn code hiện tại, nên ưu tiên tin vào code/test
  thật (`tests/e2e_channels.sh`, `tests/e2e_reconnect.sh`) nếu hai nơi
  không khớp nhau.
- Mỗi người chỉ tải 1 file một lúc; muốn tải file khác phải đợi xong
  hoặc hủy — hạn chế đã biết, không phải bug.
