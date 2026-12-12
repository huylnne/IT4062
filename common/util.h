/* common/util.h — các hàm phụ dùng chung lặt vặt: đồng hồ đơn điệu tính
 * bằng ms, thiết lập socket non-blocking, kiểu "hàng đợi byte" dùng làm
 * hàng đợi gửi, sinh token ngẫu nhiên, tính số chunk, gom khoảng chunk
 * thiếu (SPEC 7.7), và sinh tên file cuối cùng không ghi đè (SPEC 7.6).
 */
#ifndef BTL_UTIL_H
#define BTL_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Thời điểm hiện tại tính bằng mili-giây, tính từ 1 mốc bất kỳ
 * (CLOCK_MONOTONIC — không bị ảnh hưởng nếu đồng hồ hệ thống bị chỉnh). */
long now_ms(void);

/* Bật cờ O_NONBLOCK cho fd. Trả 0 nếu thành công, -1 nếu lỗi (errno được set). */
int set_nonblocking(int fd);

/* Điền buf[0..len) bằng byte ngẫu nhiên đủ an toàn mật mã, lấy từ
 * getrandom()/ /dev/urandom. Trả 0 nếu thành công, -1 nếu lỗi. */
int random_bytes(void *buf, size_t len);
/* Trả về 1 token 32-bit ngẫu nhiên, khác 0. */
uint32_t random_token(void);

/* Tính ceil(size / CHUNK_SIZE), size và CHUNK_SIZE định nghĩa ở
 * protocol.h. size==0 không phải kích thước file hợp lệ (caller nên từ
 * chối từ trước khi gọi hàm này), nhưng hàm vẫn trả 0 cho size==0 để an
 * toàn hơn nếu lỡ bị gọi. */
uint32_t chunk_count_for_size(uint64_t size);

/* ---- hàng đợi byte có thể tự lớn, dùng làm hàng đợi gửi của Tracker ---- */
typedef struct {
    uint8_t *data;
    size_t   len;    /* số byte đang chờ, chưa gửi */
    size_t   cap;    /* dung lượng đã cấp phát của data */
    size_t   off;     /* offset đọc (byte [0,off) đã gửi xong, chờ dọn) */
} byte_queue_t;

void bq_init(byte_queue_t *q);
void bq_free(byte_queue_t *q);
/* Thêm data vào hàng đợi, tự cấp phát thêm chỗ nếu cần. Trả 0 hoặc -1 (ENOMEM). */
int bq_append(byte_queue_t *q, const uint8_t *data, size_t len);
/* Số byte hiện đang chờ, chưa gửi. */
size_t bq_size(const byte_queue_t *q);
/* Đánh dấu n byte (từ đầu hàng đợi) đã gửi/tiêu thụ xong. */
void bq_consume(byte_queue_t *q, size_t n);
/* Con trỏ tới byte đầu tiên chưa gửi (NULL nếu hàng đợi rỗng). */
const uint8_t *bq_data(const byte_queue_t *q);

/* ---- gom khoảng chunk bị thiếu, SPEC 7.7 ---- */
typedef struct { uint32_t first, last; } chunk_range_t;
/* chunk_state: mảng đánh chỉ số theo chunk id; giá trị 0 = đã có/không
 * thiếu (đừng xin lại), khác 0 = dấu "thiếu" do caller tự định nghĩa (giá
 * trị khác 0 nào cũng được, hàm này coi mọi ô khác 0 tại các chỉ số
 * next_expected, next_expected + stride, ... < end là thiếu và cần xin lại).
 * Gom các chỉ số thiếu liên tiếp (bước nhảy = stride) trong khoảng
 * [next_expected, end) thành từng khoảng, ghi tối đa max_ranges khoảng vào
 * out[]. Trả về số khoảng đã tạo được. */
int gather_missing_ranges(const uint8_t *chunk_missing, uint32_t next_expected,
                           uint32_t end, uint32_t stride,
                           chunk_range_t *out, int max_ranges);

/* ---- sinh tên file cuối cùng không ghi đè, SPEC 7.6 ----
 * Cho 1 tên file gốc (vd "report.pdf"), ghi vào out (cap byte) ứng viên tên
 * thứ n để tránh trùng: n==0 -> chính "report.pdf", n==1 ->
 * "report (1).pdf", n==2 -> "report (2).pdf", v.v. Vị trí chèn nằm ngay
 * trước phần mở rộng (chữ sau dấu '.' cuối cùng, trừ khi dấu '.' đó là ký
 * tự đầu tên file, vd ".bashrc" coi như không có phần mở rộng).
 * Trả 0 nếu thành công, -1 nếu không đủ chỗ trong cap. */
int make_candidate_name(const char *base, size_t base_len, int n,
                         char *out, size_t cap);

#endif
