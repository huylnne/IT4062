/* common/crc32.c — CRC-32 dùng bảng tra cứu (IEEE 802.3), đa thức đảo bit
 * (reflected) 0xEDB88320. */
#include "crc32.h"

/* Bảng tra cứu dựng 1 lần khi cần: table[i] là phần dư CRC của giá trị byte
 * i, tính sẵn để crc32_update xử lý được 1 byte mỗi vòng lặp thay vì phải
 * xử lý từng bit một (nhanh hơn nhiều). table_ready chỉ để tránh dựng lại
 * bảng mỗi lần gọi — bảng này bất biến sau khi dựng xong nên không cần khoá
 * (nếu 2 luồng cùng dựng lần đầu thì cũng chỉ ghi ra cùng 1 giá trị, không
 * sao). */
static uint32_t table[256];
static int table_ready = 0;

/* Dựng `table` theo cách chuẩn "từng bit một" cho đa thức đảo bit
 * (reflected) IEEE 802.3 0xEDB88320. Mỗi phần tử được tính bằng cách đưa 8
 * bit 0 qua thanh ghi dịch CRC, bắt đầu từ trạng thái i. */
static void build_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    table_ready = 1;
}

/* Bắt đầu 1 lượt tính CRC tích luỹ. Seed 0xFFFFFFFF (thay vì 0) là 1 phần
 * của định nghĩa chuẩn CRC-32 kiểu IEEE/zlib: nhờ vậy các byte 0 ở đầu dữ
 * liệu vẫn ảnh hưởng tới kết quả cuối (nếu seed = 0 thì byte 0 ở đầu sẽ
 * không đổi được gì). */
uint32_t crc32_init(void) {
    if (!table_ready) build_table();
    return 0xFFFFFFFFu;
}

/* Đưa data[0..len) vào trạng thái CRC đang tính dở. Có thể gọi nhiều lần
 * giữa crc32_init() và crc32_final() để tính CRC cho dữ liệu đến theo từng
 * phần (vd nhiều lần đọc socket liên tiếp, không cần gom đủ hết mới tính). */
uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    if (!table_ready) build_table();
    for (size_t i = 0; i < len; i++) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

/* Kết thúc 1 lượt tính tích luỹ. Phép XOR cuối (đối xứng với seed lúc đầu)
 * cũng là 1 phần của định nghĩa chuẩn IEEE/zlib, giống hệt lý do seed khác 0
 * ở crc32_init. */
uint32_t crc32_final(uint32_t crc) {
    return crc ^ 0xFFFFFFFFu;
}

/* Hàm tiện dùng khi tính 1 lần: gộp init + update + final trong 1 lệnh gọi,
 * dành cho nơi đã có sẵn cả buffer trong bộ nhớ (không cần tính dần). */
uint32_t crc32_compute(const uint8_t *data, size_t len) {
    if (len == 0) return 0; /* payload rỗng => crc32 = 0, theo spec 3.3 */
    uint32_t c = crc32_init();
    c = crc32_update(c, data, len);
    return crc32_final(c);
}
