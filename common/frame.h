/* common/frame.h
 * Mã hoá/giải mã số nguyên big-endian, mã hoá/giải mã header frame, mã
 * hoá/giải mã kiểu chuỗi (str), và bộ đệm nhận + tách frame cho mỗi kết
 * nối, mô tả ở SPEC v2 mục 3.2.
 */
#ifndef BTL_FRAME_H
#define BTL_FRAME_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "protocol.h"

/* ---- hàm phụ số nguyên big-endian ---- */
void put_u16(uint8_t *p, uint16_t v);
void put_u32(uint8_t *p, uint32_t v);
void put_u64(uint8_t *p, uint64_t v);
uint16_t get_u16(const uint8_t *p);
uint32_t get_u32(const uint8_t *p);
uint64_t get_u64(const uint8_t *p);

/* ---- header của frame ---- */
typedef struct {
    uint16_t magic;
    uint8_t  version;
    uint8_t  type;
    uint8_t  flags;
    uint8_t  rwnd;
    uint32_t transfer_id;
    uint32_t chunk_id;
    uint32_t length;
    uint32_t crc32;
} frame_header_t;

/* Mã hoá hdr vào buf[0..HEADER_LEN). buf phải có đủ chỗ cho HEADER_LEN byte. */
void frame_header_encode(const frame_header_t *hdr, uint8_t *buf);
/* Giải mã buf[0..HEADER_LEN) vào hdr. Không bao giờ thất bại (chỉ tách
 * trường thuần tuý); việc kiểm tra ý nghĩa hợp lệ do frame_header_validate
 * đảm nhiệm. */
void frame_header_decode(const uint8_t *buf, frame_header_t *hdr);

/* Kiểm tra 1 header đã giải mã theo đúng SPEC 3.2 bước 2.
 * Trả 0 nếu hợp lệ. Nếu lỗi trả 1 trong ERR_BAD_FRAME, ERR_BAD_VERSION,
 * ERR_UNKNOWN_TYPE (xem protocol.h), theo đúng thứ tự ưu tiên: magic,
 * rồi version, rồi type, rồi các bit cờ dự trữ, rồi length.
 * is_data_conn chọn tập loại frame hẹp hơn được phép trên kết nối DATA
 * (CHUNK, ACK, NACK, REQ_RANGE, DONE, DATA_JOIN) — truyền 0 cho kết nối
 * control hoặc kết nối chưa xác định loại. */
int frame_header_validate(const frame_header_t *hdr, int is_data_conn);

/* ---- kiểu str: 1 byte độ dài + nội dung, không có NUL ---- */
/* Thêm 1 trường str vào buf tại *off, rồi tăng *off lên tương ứng. cap là
 * tổng kích thước buf. Trả 0 nếu thành công, -1 nếu len > 255 hoặc không
 * đủ chỗ trong cap. */
int put_str(uint8_t *buf, size_t cap, size_t *off, const char *s, size_t len);
/* Đọc 1 trường str từ buf tại *off (buf còn `avail` byte tính từ *off).
 * Thành công thì trả 0, cho *out trỏ vào bên trong buf (không copy), set
 * *out_len, và tăng *off. Trả -1 nếu dữ liệu bị cắt cụt (không đủ byte). */
int get_str(const uint8_t *buf, size_t avail, size_t *off,
            const uint8_t **out, size_t *out_len);

/* ---- bộ đệm nhận / tách frame (SPEC 3.2) ---- */
typedef struct {
    uint8_t  data[RECV_BUF];
    size_t   len;            /* số byte đã ghi vào (vị trí để ghi tiếp) */
    size_t   off;            /* số byte đã tiêu thụ từ đầu buffer */
    long     partial_since_ms; /* 0 = hiện không đang dở 1 frame, khác 0 = thời điểm bắt đầu dở */
} recv_buf_t;

void recvbuf_init(recv_buf_t *rb);

/* Thêm tối đa n byte (đã đọc được từ socket) vào buffer. Trả 0 nếu thành
 * công, -1 nếu sẽ tràn RECV_BUF (caller nên coi đây là BAD_FRAME, vì 1
 * frame đúng định dạng không bao giờ vượt quá RECV_BUF). */
int recvbuf_append(recv_buf_t *rb, const uint8_t *data, size_t n);

/* Thử tách ra 1 frame hoàn chỉnh từ đầu buffer.
 * Thành công: trả 1, điền *hdr, cho *payload trỏ vào bên trong rb->data
 * (còn hợp lệ cho tới lần buffer bị dồn lại tiếp theo — tức tới lần gọi
 * recvbuf_append hoặc recvbuf_read_fd kế tiếp; tự gọi lại recvbuf_extract
 * không làm mất hiệu lực con trỏ này, vì frame đã tiêu thụ chỉ được thu
 * hồi bằng cách tăng 1 offset nội bộ, không phải dịch chuyển bộ nhớ). Cập
 * nhật rb->partial_since_ms cho đúng.
 * Lỗi kiểm tra header/nội dung: trả -1 và set *err_code thành mã ERR_*
 * phù hợp (caller phải đóng kết nối).
 * Chưa đủ dữ liệu: trả 0 (và bắt đầu đếm giờ "đang dở" nếu đây là byte đầu
 * tiên của 1 frame mới). */
int recvbuf_extract(recv_buf_t *rb, frame_header_t *hdr,
                     const uint8_t **payload, int is_data_conn,
                     long now_ms, int *err_code);

/* Đọc 1 lần từ fd thẳng vào phần đuôi còn trống của buffer (không qua 1
 * buffer tạm trung gian rồi mới recvbuf_append — cách đó có thể tràn: 1
 * lần read() có thể trả về tối đa đúng kích thước yêu cầu, kể cả khi buffer
 * đã có sẵn 1 phần frame dở từ lần đọc trước). Trả về đúng giá trị read()
 * trả (>0 byte, 0 là EOF, -1 là lỗi kèm errno), và nếu thành công (>0) thì
 * cũng tự tăng rb->len. Trả -2 mà không gọi read() nếu buffer đã hết sạch
 * chỗ trống (không bao giờ xảy ra với 1 peer đúng chuẩn, vì RECV_BUF luôn
 * đủ chứa 1 frame kích thước tối đa). */
ssize_t recvbuf_read_fd(recv_buf_t *rb, int fd);

#endif /* BTL_FRAME_H */
