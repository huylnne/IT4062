/* common/crc32.h — CRC-32 (IEEE 802.3 / zlib), SPEC 2.5. */
#ifndef BTL_CRC32_H
#define BTL_CRC32_H
#include <stddef.h>
#include <stdint.h>

/* Tính CRC32 một lần cho toàn bộ data[0..len). Payload rỗng cho kết quả 0. */
uint32_t crc32_compute(const uint8_t *data, size_t len);

/* API tính dần (incremental): crc phải được khởi tạo bằng crc32_init(),
 * đưa dữ liệu vào qua crc32_update() bao nhiêu lần tuỳ ý, rồi lấy kết quả
 * cuối bằng crc32_final(). Dùng khi dữ liệu không có sẵn 1 lần (vd đang
 * ghi từng chunk xuống đĩa thì tính CRC luôn thay vì đọc lại cả file). */
uint32_t crc32_init(void);
uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t crc32_final(uint32_t crc);

#endif
