/* tracker/conn.c — quản lý bảng kết nối (SPEC 7.1). */
#include "conn.h"
#include "crc32.h"
#include <string.h>
#include <sys/socket.h>

/* Xoá trắng bảng, ghi nhận giới hạn số kết nối thực tế (từ --max-conn), và
 * đánh dấu mọi slot's fd/session_idx là chưa dùng (-1). */
void conn_table_init(conn_table_t *ct, int max_conn) {
    memset(ct, 0, sizeof *ct);
    ct->max_conn = max_conn;
    ct->listen_fd = -1;
    for (int i = 0; i < MAX_CONN; i++) {
        ct->conns[i].fd = -1;
        ct->conns[i].session_idx = -1;
    }
}

/* Tìm slot trống đầu tiên trong giới hạn max_conn thực tế (bỏ qua những
 * slot ngoài giới hạn đó dù MAX_CONN có lớn hơn) và khởi tạo mới cho fd
 * vừa accept() xong: kind bắt đầu là CONN_NEW (chưa phân loại CONTROL hay
 * DATA cho tới khi frame đầu tiên được xử lý). Trả -1 nếu mọi slot trong
 * giới hạn đều đang dùng, caller phải tự close() fd. */
int conn_alloc(conn_table_t *ct, int fd) {
    int limit = ct->max_conn < MAX_CONN ? ct->max_conn : MAX_CONN;
    for (int i = 0; i < limit; i++) {
        if (!ct->conns[i].in_use) {
            conn_t *c = &ct->conns[i];
            memset(c, 0, sizeof *c);
            c->fd = fd;
            c->kind = CONN_NEW;
            c->in_use = 1;
            c->session_idx = -1;
            recvbuf_init(&c->rb);
            bq_init(&c->sendq);
            return i;
        }
    }
    return -1;
}

/* Có tính idempotent: chỉ lần gọi đầu tiên mới đặt hạn ân hạn 1 giây, nên
 * các lần kích hoạt đóng lặp lại sau đó (vd 1 lỗi khác xảy ra trong lúc
 * đang chờ ân hạn) không đẩy lùi hạn đó ra xa thêm. Conn vẫn đọc/gửi được
 * bình thường cho tới khi hết hạn hoặc hàng đợi gửi đã rỗng, tuỳ cái nào
 * đến trước (được kiểm tra ở main.c). */
void conn_mark_close(conn_t *c, long now) {
    if (c->pending_close) return;
    c->pending_close = 1;
    c->pending_close_deadline_ms = now + 1000;
}

/* Giải phóng buffer hàng đợi gửi và reset slot về toàn 0/chưa dùng để
 * conn_alloc() có thể tái sử dụng. Bản thân fd phải đã được caller close()
 * từ trước (hàm này không bao giờ đụng tới socket). */
void conn_release(conn_table_t *ct, int idx) {
    (void)ct;
    conn_t *c = &ct->conns[idx];
    bq_free(&c->sendq);
    memset(c, 0, sizeof *c);
    c->fd = -1;
    c->session_idx = -1;
}

/* Duyệt tuyến tính tìm 1 kết nối CONTROL đang hoạt động, đã JOIN, có đúng
 * username này. Dùng để tra ra chỉ số conn đang sống của chủ file (nguồn)
 * trong 1 lệnh GET, và để từ chối 1 JOIN có username đã bị người khác dùng. */
int conn_find_by_username(conn_table_t *ct, const char *name, size_t len) {
    if (len > USER_MAX_LEN) return -1;
    int limit = ct->max_conn < MAX_CONN ? ct->max_conn : MAX_CONN;
    for (int i = 0; i < limit; i++) {
        conn_t *c = &ct->conns[i];
        if (c->in_use && c->kind == CONN_CONTROL && c->joined &&
            (size_t)c->username_len == len &&
            memcmp(c->username, name, len) == 0) {
            return i;
        }
    }
    return -1;
}

/* Đóng gói 1 frame hoàn chỉnh (header + payload) cho thông điệp do chính
 * Tracker tự tạo ra (trả lời điều khiển như OK/ERR, hoặc frame điều khiển
 * trên kênh dữ liệu), tính CRC32 trên payload, rồi đưa vào hàng đợi gửi
 * của c. Từ chối (-1) nếu sẽ đẩy hàng đợi vượt quá SEND_QUEUE_MAX thay vì
 * để nó phình to vô hạn; caller tự quyết định xử lý tiếp (vd đóng 1 kết
 * nối bị nghẽn). */
int conn_enqueue_frame(conn_t *c, uint8_t type, uint8_t flags, uint8_t rwnd,
                        uint32_t transfer_id, uint32_t chunk_id,
                        const uint8_t *payload, size_t len) {
    uint8_t hdrbuf[HEADER_LEN];
    frame_header_t h;
    h.magic = MAGIC;
    h.version = PROTO_VERSION;
    h.type = type;
    h.flags = flags;
    h.rwnd = rwnd;
    h.transfer_id = transfer_id;
    h.chunk_id = chunk_id;
    h.length = (uint32_t)len;
    h.crc32 = (len > 0) ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, hdrbuf);

    if (bq_size(&c->sendq) + HEADER_LEN + len > SEND_QUEUE_MAX) return -1;
    if (bq_append(&c->sendq, hdrbuf, HEADER_LEN) != 0) return -1;
    if (len > 0 && bq_append(&c->sendq, payload, len) != 0) return -1;
    return 0;
}

/* Cùng kiểu kiểm tra giới hạn hàng đợi như conn_enqueue_frame, nhưng cho
 * byte đã là 1 frame đóng gói sẵn hoàn chỉnh (kể cả header), đọc nguyên
 * văn từ 1 kết nối khác — dùng để relay CHUNK/ACK/NACK/... giữa 2 kênh dữ
 * liệu của 1 phiên mà không cần đóng gói lại hay tính lại CRC. */
int conn_enqueue_raw(conn_t *c, const uint8_t *frame_bytes, size_t len) {
    if (bq_size(&c->sendq) + len > SEND_QUEUE_MAX) return -1;
    return bq_append(&c->sendq, frame_bytes, len);
}

/* Xem conn.h để biết lý do hàm này tồn tại: 1 lần gọi send() không chặn,
 * cố gắng tốt nhất (best-effort), để 1 frame vừa đưa vào hàng đợi có cơ
 * hội thực sự ra khỏi dây ngay lập tức thay vì phải chờ tới vòng poll()
 * kế tiếp. Byte nào chưa gửi được vẫn nằm lại hàng đợi và sẽ gửi tiếp bình
 * thường ở lần POLLOUT sau. */
void conn_try_flush(conn_t *c) {
    if (!c->in_use || c->fd < 0) return;
    const uint8_t *data = bq_data(&c->sendq);
    if (!data) return;
    ssize_t n = send(c->fd, data, bq_size(&c->sendq), MSG_NOSIGNAL);
    if (n > 0) bq_consume(&c->sendq, (size_t)n);
}
