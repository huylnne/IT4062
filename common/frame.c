/* common/frame.c
 * Cài đặt bộ mã hoá/giải mã số nguyên big-endian, mã hoá/giải mã/kiểm tra
 * header frame, mã hoá/giải mã trường str, và bộ tách frame từ buffer nhận
 * (SPEC 3.2).
 */
#include "frame.h"
#include <string.h>
#include <unistd.h>

/* Ghi v thành 2 byte theo thứ tự mạng (big-endian) vào p[0..1]. */
void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}
/* Ghi v thành 4 byte theo thứ tự mạng (big-endian) vào p[0..3]. */
void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}
/* Ghi v thành 8 byte theo thứ tự mạng (big-endian) vào p[0..7]. */
void put_u64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)(v >> 48);
    p[2] = (uint8_t)(v >> 40);
    p[3] = (uint8_t)(v >> 32);
    p[4] = (uint8_t)(v >> 24);
    p[5] = (uint8_t)(v >> 16);
    p[6] = (uint8_t)(v >> 8);
    p[7] = (uint8_t)(v);
}
/* Đọc 2 byte big-endian tại p[0..1] thành uint16_t. */
uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
/* Đọc 4 byte big-endian tại p[0..3] thành uint32_t. */
uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
/* Đọc 8 byte big-endian tại p[0..7] thành uint64_t. */
uint64_t get_u64(const uint8_t *p) {
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

/* Đóng gói các trường của hdr thành đúng bố cục trên dây truyền, đủ
 * HEADER_LEN (22) byte: magic(2) version(1) type(1) flags(1) rwnd(1)
 * transfer_id(4) chunk_id(4) length(4) crc32(4), mọi trường nhiều byte đều
 * big-endian (SPEC 3.1). */
void frame_header_encode(const frame_header_t *hdr, uint8_t *buf) {
    put_u16(buf + 0, hdr->magic);
    buf[2] = hdr->version;
    buf[3] = hdr->type;
    buf[4] = hdr->flags;
    buf[5] = hdr->rwnd;
    put_u32(buf + 6, hdr->transfer_id);
    put_u32(buf + 10, hdr->chunk_id);
    put_u32(buf + 14, hdr->length);
    put_u32(buf + 18, hdr->crc32);
}

/* Ngược lại với frame_header_encode: tách bố cục HEADER_LEN byte cố định
 * thành hdr. Chỉ thuần tách trường, không kiểm tra phạm vi/ý nghĩa hợp lệ
 * gì ở đây — việc đó do frame_header_validate đảm nhiệm. */
void frame_header_decode(const uint8_t *buf, frame_header_t *hdr) {
    hdr->magic = get_u16(buf + 0);
    hdr->version = buf[2];
    hdr->type = buf[3];
    hdr->flags = buf[4];
    hdr->rwnd = buf[5];
    hdr->transfer_id = get_u32(buf + 6);
    hdr->chunk_id = get_u32(buf + 10);
    hdr->length = get_u32(buf + 14);
    hdr->crc32 = get_u32(buf + 18);
}

/* Đúng nếu t là 1 trong các mã loại message định nghĩa ở protocol.h (SPEC
 * mục 5), bất kể loại kết nối nào được phép dùng nó. Đây là bước phân loại
 * đầu tiên, trước khi áp danh sách hẹp hơn dành riêng cho kết nối data ở
 * dưới. */
static int type_is_known(uint8_t t) {
    switch (t) {
    case MSG_JOIN: case MSG_QUIT: case MSG_SHARE: case MSG_UNSHARE:
    case MSG_LIST: case MSG_SEARCH: case MSG_GET: case MSG_PING:
    case MSG_DATA_JOIN:
    case MSG_OK: case MSG_ERR: case MSG_LIST_RESP: case MSG_PONG:
    case MSG_SEND_REQ: case MSG_GET_OK: case MSG_BUSY:
    case MSG_CANCEL: case MSG_ABORT: case MSG_SOURCE_GONE:
    case MSG_CHUNK: case MSG_ACK: case MSG_NACK: case MSG_REQ_RANGE:
    case MSG_DONE:
        return 1;
    default:
        return 0;
    }
}

/* Đúng nếu t là 1 trong các loại message mà kết nối DATA (socket riêng dùng
 * để truyền chunk, khác với kết nối control nói chuyện với Tracker/peer)
 * được phép mang. Các loại chỉ dành cho control (JOIN, LIST, GET...) không
 * bao giờ được xuất hiện ở đây. */
static int type_allowed_on_data_conn(uint8_t t) {
    switch (t) {
    case MSG_CHUNK: case MSG_ACK: case MSG_NACK: case MSG_REQ_RANGE:
    case MSG_DONE: case MSG_DATA_JOIN:
        return 1;
    default:
        return 0;
    }
}

/* rwnd chỉ có ý nghĩa với ACK, NACK, REQ_RANGE; mọi loại khác phải bằng 0. */
static int rwnd_allowed(uint8_t t) {
    return t == MSG_ACK || t == MSG_NACK || t == MSG_REQ_RANGE;
}

/* Xem frame.h để biết đầy đủ hợp đồng hàm. Các bước kiểm tra chạy theo thứ
 * tự ưu tiên cố định (magic, version, type, bit cờ dự trữ, length, rwnd,
 * giới hạn kết nối data) để vd 1 frame sai magic luôn được báo là
 * ERR_BAD_FRAME, thay vì 1 lỗi khác ít cơ bản hơn xảy ra sau đó. */
int frame_header_validate(const frame_header_t *hdr, int is_data_conn) {
    if (hdr->magic != MAGIC) return ERR_BAD_FRAME;
    if (hdr->version != PROTO_VERSION) return ERR_BAD_VERSION;
    if (!type_is_known(hdr->type)) return ERR_UNKNOWN_TYPE;
    if (hdr->flags & FLAG_RESERVED_MASK) return ERR_BAD_FRAME;
    if (hdr->length > MAX_PAYLOAD) return ERR_BAD_FRAME;
    if (!rwnd_allowed(hdr->type) && hdr->rwnd != 0) return ERR_BAD_FRAME;
    if (is_data_conn && !type_allowed_on_data_conn(hdr->type)) return ERR_BAD_FRAME;
    return 0;
}

/* Mã hoá 1 chuỗi kiểu Pascal (1 byte độ dài đứng trước, không có ký tự NUL
 * kết thúc — đúng kiểu "str" trong SPEC) vào buf tại *off. Tiền tố 1 byte
 * giới hạn chuỗi tối đa 255 byte, khớp với giới hạn NAME_MAX_LEN/
 * USER_MAX_LEN ở nơi khác. */
int put_str(uint8_t *buf, size_t cap, size_t *off, const char *s, size_t len) {
    if (len > 255) return -1;
    if (*off + 1 + len > cap) return -1;
    buf[*off] = (uint8_t)len;
    if (len > 0) memcpy(buf + *off + 1, s, len);
    *off += 1 + len;
    return 0;
}

/* Giải mã 1 trường "str" do put_str ghi ra. Không copy dữ liệu: *out trỏ
 * thẳng vào bên trong buf thay vì cấp phát/copy riêng, nên caller không
 * được dùng *out quá thời gian sống của buf (xem ghi chú về vòng đời con
 * trỏ payload của recv_buf_t bên dưới, cho trường hợp cụ thể của bộ tách
 * frame). */
int get_str(const uint8_t *buf, size_t avail, size_t *off,
            const uint8_t **out, size_t *out_len) {
    if (*off + 1 > avail) return -1;
    size_t n = buf[*off];
    if (*off + 1 + n > avail) return -1;
    *out = buf + *off + 1;
    *out_len = n;
    *off += 1 + n;
    return 0;
}

/* Đưa 1 recv_buf_t vừa cấp phát hoặc tái sử dụng về trạng thái rỗng. */
void recvbuf_init(recv_buf_t *rb) {
    rb->len = 0;
    rb->off = 0;
    rb->partial_since_ms = 0;
}

/* Thu hồi chỗ trống bằng cách dịch vùng chưa tiêu thụ [off,len) về 0. Chỉ
 * được gọi khi caller không còn cần bất kỳ con trỏ payload nào đã trả về
 * trước đó (tức là KHÔNG được gọi từ bên trong chính recvbuf_extract: làm
 * vậy sẽ làm mất hiệu lực đúng cái payload nó sắp trả về, vì vùng chưa tiêu
 * thụ thường còn kéo dài quá cả phần payload của frame vừa tách — đây từng
 * là 1 lỗi thật, xem lại lịch sử git). */
static void recvbuf_compact(recv_buf_t *rb) {
    if (rb->off == 0) return;
    size_t used = rb->len - rb->off;
    if (used > 0) memmove(rb->data, rb->data + rb->off, used);
    rb->len = used;
    rb->off = 0;
}

int recvbuf_append(recv_buf_t *rb, const uint8_t *data, size_t n) {
    /* Thử dồn bớt (gạt các byte đã tiêu thụ ra ngoài) để lấy chỗ trước khi
     * chịu thua: gọi ở đây an toàn, khác với bên trong recvbuf_extract, vì
     * tại đây caller chưa được trao con trỏ payload nào cả. */
    if (RECV_BUF - rb->len < n) recvbuf_compact(rb);
    if (RECV_BUF - rb->len < n) return -1;
    memcpy(rb->data + rb->len, data, n);
    rb->len += n;
    return 0;
}

/* Xem frame.h để biết đầy đủ hợp đồng hàm: đọc thẳng vào phần đuôi trống
 * của buffer để khỏi phải copy thêm qua 1 buffer tạm — cách đó có thể tràn
 * nếu buffer đang còn giữ 1 phần frame dở từ trước. */
ssize_t recvbuf_read_fd(recv_buf_t *rb, int fd) {
    if (RECV_BUF - rb->len < 1) recvbuf_compact(rb);
    size_t cap = RECV_BUF - rb->len;
    if (cap == 0) return -2;
    ssize_t n = read(fd, rb->data + rb->len, cap);
    if (n > 0) rb->len += (size_t)n;
    return n;
}

/* Thử tách ra đúng 1 frame hoàn chỉnh từ đầu phần dữ liệu chưa tiêu thụ.
 * Đây là hàm trung tâm của bộ tách frame — gọi liên tục mỗi khi có thêm dữ
 * liệu tới, cho tới khi trả về 0 (chưa đủ, đợi thêm) thì dừng lại trong
 * vòng lặp hiện tại. Xem đầy đủ hợp đồng hàm (ý nghĩa giá trị trả về,
 * vòng đời con trỏ *payload...) ở comment trong frame.h. */
int recvbuf_extract(recv_buf_t *rb, frame_header_t *hdr,
                     const uint8_t **payload, int is_data_conn,
                     long now_ms, int *err_code) {
    size_t avail = rb->len - rb->off;
    if (avail == 0) {
        rb->partial_since_ms = 0;
        return 0;
    }
    /* Bắt đầu (hoặc giữ nguyên) đồng hồ đếm "đang dở 1 frame" ngay khi có
     * bất kỳ byte nào của 1 frame mới tới; "now_ms ? now_ms : 1" chỉ để
     * tránh trùng với giá trị canh gác 0 (nghĩa là "không đang đếm giờ")
     * trong trường hợp hiếm gặp now_ms đúng bằng 0. */
    if (rb->partial_since_ms == 0) rb->partial_since_ms = now_ms ? now_ms : 1;

    /* Một peer gửi vài byte header rồi im bặt không được phép giữ
     * buffer/kết nối mãi mãi (SPEC 3.2 bước 3). */
    if (rb->partial_since_ms &&
        (now_ms - rb->partial_since_ms) > PARTIAL_FRAME_TIMEOUT) {
        *err_code = ERR_BAD_FRAME;
        return -1;
    }

    if (avail < HEADER_LEN) return 0; /* bản thân header cũng chưa tới đủ */

    frame_header_t h;
    frame_header_decode(rb->data + rb->off, &h);
    int v = frame_header_validate(&h, is_data_conn);
    if (v != 0) {
        *err_code = v;
        return -1;
    }
    size_t total = HEADER_LEN + h.length;
    if (avail < total) return 0; /* header ok nhưng payload vẫn chưa tới đủ */

    *hdr = h;
    *payload = rb->data + rb->off + HEADER_LEN;

    /* Tiêu thụ chỉ bằng cách tăng offset đọc — không memmove ở đây, để con
     * trỏ payload vừa trao cho caller vẫn còn hợp lệ (xem comment của
     * recvbuf_compact). Buffer chỉ được thu hồi khi thật sự cần thêm chỗ để
     * ghi tiếp (lazy). */
    rb->off += total;
    size_t remain = rb->len - rb->off;
    rb->partial_since_ms = (remain > 0) ? now_ms : 0;
    return 1;
}
