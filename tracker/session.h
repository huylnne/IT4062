/* tracker/session.h — phiên truyền file: mở phiên (GET), ghép cặp
 * DATA_JOIN, chuyển tiếp dữ liệu, backpressure, huỷ/abort/đóng
 * (SPEC 7.2, 7.3).
 */
#ifndef TRACKER_SESSION_H
#define TRACKER_SESSION_H

#include <stdint.h>
#include "protocol.h"
#include "conn.h"
#include "catalog.h"

typedef enum { SESSION_FREE = 0, SESSION_OPENING, SESSION_ACTIVE } session_state_t;

typedef struct {
    int in_use;
    uint32_t transfer_id;
    session_state_t state;

    int conn_a;      /* chỉ số conn CONTROL của người tải */
    int conn_b;      /* chỉ số conn CONTROL của nguồn */
    char requester[USER_MAX_LEN + 1];
    int requester_len;
    char owner[USER_MAX_LEN + 1];
    int owner_len;
    char filename[NAME_MAX_LEN + 1];
    int filename_len;
    uint64_t size;
    uint32_t total_chunks;
    int streams; /* N */
    uint32_t token_a, token_b;

    int data_a[MAX_STREAMS]; /* chỉ số conn, -1 nếu chưa join */
    int data_b[MAX_STREAMS];
    int channels_matched;

    long created_at_ms;
    long last_relay_ms;

    /* Khoảng ân hạn sau khi 1 kết nối data đóng "đàng hoàng" (theo SPEC 7.6
     * bước 4, người tải đóng kênh dữ liệu ngay sau khi gửi OK/ERR cuối
     * cùng trên kênh điều khiển — thông điệp điều khiển đó có thể đến
     * trước hoặc sau EOF của kênh dữ liệu một chút, vì đi trên 2 kết nối
     * TCP tách biệt). Cho thông điệp điều khiển 1 khoảng thời gian ngắn để
     * tới nơi và đóng phiên bình thường, trước khi vội kết luận là
     * CHANNEL_LOST. */
    int data_closed_pending;
    long data_closed_grace_until_ms;
} session_t;

typedef struct {
    session_t sessions[MAX_SESSIONS];
    uint32_t next_transfer_id;
} session_table_t;

/* Xoá trắng bảng, khởi tạo next_transfer_id = 1 (0 dành riêng cho nghĩa
 * "không có phiên nào"), và đánh dấu mọi ô data_a/data_b là chưa join (-1). */
void session_table_init(session_table_t *st);

/* Đếm số phiên ACTIVE+OPENING mà conn_b == source_conn (dùng để kiểm tra
 * giới hạn SESSIONS_PER_SOURCE). */
int session_count_for_source(session_table_t *st, int source_conn);

/* Trả 1 nếu conn_idx (với vai trò A) đang có bất kỳ phiên OPENING/ACTIVE
 * nào (kiểm tra cho lỗi BUSY_DOWNLOAD). */
int session_downloader_busy(session_table_t *st, int conn_idx);

/* Cấp 1 phiên mới ở trạng thái OPENING. Trả về chỉ số phiên, hoặc -1 nếu
 * bảng đã đầy. */
int session_alloc(session_table_t *st, long now_ms);

/* Tìm 1 phiên theo transfer_id. Trả về chỉ số, hoặc -1. */
int session_find(session_table_t *st, uint32_t tid);

/* Giải phóng slot phiên (không đụng tới các conn liên quan). */
void session_release(session_table_t *st, int idx);

#endif
