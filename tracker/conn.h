/* tracker/conn.h — bảng kết nối của Tracker (SPEC 7.1).
 * Một mảng phẳng gồm MAX_CONN slot; không cấp phát heap theo từng frame.
 */
#ifndef TRACKER_CONN_H
#define TRACKER_CONN_H

#include <stdint.h>
#include "protocol.h"
#include "frame.h"
#include "util.h"

typedef enum {
    CONN_FREE = 0,   /* slot chưa dùng */
    CONN_NEW,        /* vừa accept(), chưa phân loại */
    CONN_CONTROL,    /* kênh điều khiển đã JOIN */
    CONN_DATA        /* kênh dữ liệu đã ghép vào 1 phiên */
} conn_kind_t;

typedef struct {
    int fd;
    conn_kind_t kind;
    int in_use;

    /* chỉ dùng cho CONTROL */
    char username[USER_MAX_LEN + 1];
    int username_len;
    int joined;              /* đã JOIN xong hay chưa */

    /* chỉ dùng cho DATA */
    int session_idx;         /* chỉ số vào bảng phiên, -1 nếu không có */
    int role_is_a;           /* 1 nếu conn này là phía người tải (A) */
    int channel;              /* số thứ tự kênh, 0..N-1 */
    int matched;              /* đã ghép đủ cặp với phía bên kia hay chưa */

    /* buffer nhận / trạng thái tách frame */
    recv_buf_t rb;

    /* hàng đợi gửi */
    byte_queue_t sendq;

    /* sổ sách phục vụ timer/dọn dẹp */
    long last_recv_ms;        /* lần cuối nhận được frame bất kỳ (CONTROL) */
    int pending_close;        /* đóng sau khi sendq gửi hết hoặc sau 1s ân hạn */
    long pending_close_deadline_ms;
    int paused;                /* backpressure: tạm dừng đọc (POLLIN) */
    long queue_high_since_ms;  /* 0 nếu hiện không vượt QUEUE_HIGH */
    long own_queue_high_since_ms; /* thời điểm sendq của chính conn này vượt QUEUE_HIGH (dùng cho QUEUE_STALL_TIMEOUT) */
} conn_t;

typedef struct {
    conn_t conns[MAX_CONN];
    int max_conn;     /* giới hạn thực tế đang dùng, <= MAX_CONN, lấy từ --max-conn */
    int listen_fd;
} conn_table_t;

/* Xoá trắng bảng, ghi nhận giới hạn số kết nối thực tế (từ --max-conn), và
 * đánh dấu mọi slot's fd/session_idx là chưa dùng (-1). */
void conn_table_init(conn_table_t *ct, int max_conn);

/* Tìm 1 slot trống và khởi tạo cho fd. Trả về chỉ số slot, hoặc -1 nếu bảng
 * đã đầy (caller nên accept() rồi đóng ngay). */
int conn_alloc(conn_table_t *ct, int fd);

/* Đánh dấu conn cần đóng (đóng sau khi hàng đợi gửi hết hoặc sau 1 giây,
 * SPEC 1.3). */
void conn_mark_close(conn_t *c, long now_ms);

/* Giải phóng tài nguyên của 1 conn (sendq) và reset lại slot. Không tự đóng
 * fd; caller phải close() trước khi gọi hàm này. */
void conn_release(conn_table_t *ct, int idx);

/* Tra 1 kết nối CONTROL đang online theo username. Trả về chỉ số, hoặc -1. */
int conn_find_by_username(conn_table_t *ct, const char *name, size_t len);

/* Đưa 1 frame đầy đủ (header + payload) vào hàng đợi gửi của c.
 * Trả 0 nếu thành công, -1 nếu sẽ vượt quá SEND_QUEUE_MAX (caller tự quyết
 * định xử lý tiếp theo, vd đóng 1 conn control, hoặc để 1 conn data rơi vào
 * đường huỷ phiên). */
int conn_enqueue_frame(conn_t *c, uint8_t type, uint8_t flags, uint8_t rwnd,
                        uint32_t transfer_id, uint32_t chunk_id,
                        const uint8_t *payload, size_t len);

/* Đưa nguyên 1 buffer đã đóng gói sẵn (raw) vào hàng đợi gửi (dùng khi relay
 * dữ liệu giữa 2 phiên, để byte CRC/rwnd được chuyển tiếp y nguyên theo
 * đúng SPEC 3.3, không giải mã rồi đóng gói lại). */
int conn_enqueue_raw(conn_t *c, const uint8_t *frame_bytes, size_t len);

/* Thử gửi ngay (best-effort, đồng bộ, không chặn) bất kỳ dữ liệu nào đang
 * chờ trong hàng đợi của c. Dùng để 1 frame OK/ERR/ABORT "kết quả cuối"
 * của phiên vừa đưa vào hàng đợi có cơ hội thực sự rời khỏi socket trước
 * khi các kênh dữ liệu của chính phiên đó bị đóng ngay sau — việc đóng đó
 * diễn ra ngay lập tức (session_teardown không đợi 1 vòng poll), trong khi
 * 1 frame điều khiển chỉ mới "đưa vào hàng đợi" thì phải chờ tới vòng
 * poll() kế tiếp mới thực sự gửi — nên FIN của kênh dữ liệu có thể tới
 * phía bên kia trước cả thông điệp điều khiển của chính nó. Không bao giờ
 * chặn (block). */
void conn_try_flush(conn_t *c);

#endif
