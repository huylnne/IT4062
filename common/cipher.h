/* common/cipher.h — mã hoá tuỳ chọn bằng khoá chia sẻ trước (pre-shared
 * key) cho payload CHUNK trên kênh DATA (phần mở rộng thêm ngoài SPEC gốc:
 * 1 peer không truyền --key thì hành xử giống hệt, từng byte một, như
 * trước đây, nên giao thức/test không bị ảnh hưởng trừ khi chủ động bật).
 *
 * Đây là 1 cipher kiểu dòng (stream cipher) đơn giản, tự cài đặt dựa trên
 * SHA-256 có sẵn của project (không dùng thư viện mã hoá ngoài), đủ để
 * khiến nội dung file không đọc được với kẻ nghe lén thụ động trên mạng
 * *và* với cả chính Tracker — Tracker chỉ relay byte thô giữa 2 peer và
 * không bao giờ được trao khoá. Đây KHÔNG phải cipher đã được kiểm định/
 * audit và không cung cấp xác thực (1 bit bị lật trong lúc truyền vẫn chỉ
 * bị bắt bởi CRC32 sẵn có, không phải 1 MAC mật mã) — nói rõ đây là giới
 * hạn đã biết, không phải thiếu sót.
 */
#ifndef BTL_CIPHER_H
#define BTL_CIPHER_H

#include <stdint.h>
#include <stddef.h>

#define DATA_KEY_MAX_LEN 64

/* XOR buf[0..len) tại chỗ với 1 dòng khoá (keystream) suy ra từ
 * SHA256(key || transfer_id || chunk_id || block_counter), mỗi khối 32
 * byte của SHA-256 phủ 32 byte của buf. Gọi hàm này 2 lần với cùng
 * key/tid/chunk_id trên cùng dữ liệu sẽ khôi phục lại đúng bản gốc (XOR tự
 * là phép nghịch đảo của chính nó), nên cùng 1 hàm dùng được cho cả mã hoá
 * lẫn giải mã. Gắn keystream theo (transfer_id, chunk_id) nghĩa là mỗi
 * chunk khác nhau của mỗi lượt truyền khác nhau đều có keystream độc lập,
 * dù bản thân khoá key dùng chung suốt cả lượt chạy; gửi lại đúng 1 chunk
 * (do retry) cố ý dùng lại đúng keystream cũ, điều này an toàn vì đó vẫn
 * là cùng 1 bản rõ, không phải bản khác. */
void cipher_xor(const uint8_t *key, size_t keylen, uint32_t transfer_id,
                 uint32_t chunk_id, uint8_t *buf, size_t len);

#endif
