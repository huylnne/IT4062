/* tracker/session.c — xem session.h. Phần xử lý DATA_JOIN thật sự, relay,
 * và logic timeout/backpressure nằm ở tracker/handlers.c và main.c vì cần
 * truy cập bảng kết nối và trạng thái poll; file này chỉ quản lý riêng
 * bảng phiên.
 */
#include "session.h"
#include <string.h>

/* Xoá trắng bảng, khởi tạo next_transfer_id = 1 (0 dành riêng cho nghĩa
 * "không có phiên nào"), và đánh dấu mọi ô data_a/data_b là chưa join (-1). */
void session_table_init(session_table_t *st) {
    memset(st, 0, sizeof *st);
    st->next_transfer_id = 1;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        for (int c = 0; c < MAX_STREAMS; c++) {
            st->sessions[i].data_a[c] = -1;
            st->sessions[i].data_b[c] = -1;
        }
    }
}

/* Dùng khi xử lý GET để áp giới hạn SESSIONS_PER_SOURCE: chỉ đếm những
 * phiên vẫn đang diễn ra (OPENING hoặc ACTIVE), không tính phiên đã giải
 * phóng, nơi source_conn đang đóng vai trò nguồn (conn_b). */
int session_count_for_source(session_table_t *st, int source_conn) {
    int n = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &st->sessions[i];
        if (s->in_use && (s->state == SESSION_OPENING || s->state == SESSION_ACTIVE) &&
            s->conn_b == source_conn) {
            n++;
        }
    }
    return n;
}

/* Dùng khi xử lý GET để áp quy tắc "mỗi peer chỉ tải 1 file 1 lúc"
 * (BUSY_DOWNLOAD): trả true nếu conn_idx đã là người tải (conn_a) của 1
 * phiên nào đó đang diễn ra. */
int session_downloader_busy(session_table_t *st, int conn_idx) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &st->sessions[i];
        if (s->in_use && (s->state == SESSION_OPENING || s->state == SESSION_ACTIVE) &&
            s->conn_a == conn_idx) {
            return 1;
        }
    }
    return 0;
}

/* Tìm 1 slot trống, gán cho nó 1 transfer_id mới duy nhất, và đặt trạng
 * thái SESSION_OPENING (đang chờ cả 2 phía mở kênh dữ liệu bằng DATA_JOIN).
 * Caller (hàm xử lý GET) sau đó tự điền requester/owner/filename/size/...
 * Trả -1 nếu MAX_SESSIONS đều đang dùng hết. */
int session_alloc(session_table_t *st, long now_ms) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!st->sessions[i].in_use) {
            session_t *s = &st->sessions[i];
            memset(s, 0, sizeof *s);
            s->in_use = 1;
            s->state = SESSION_OPENING;
            s->transfer_id = st->next_transfer_id++;
            if (st->next_transfer_id == 0) st->next_transfer_id = 1; /* chặn tràn số về 0 */
            s->created_at_ms = now_ms;
            s->last_relay_ms = now_ms;
            for (int c = 0; c < MAX_STREAMS; c++) { s->data_a[c] = -1; s->data_b[c] = -1; }
            return i;
        }
    }
    return -1;
}

/* Tra 1 phiên theo transfer_id mang trong DATA_JOIN (hoặc frame nào khác
 * thuộc phạm vi 1 phiên). tid = 0 là giá trị dành riêng/không hợp lệ, luôn
 * tra không ra. */
int session_find(session_table_t *st, uint32_t tid) {
    if (tid == 0) return -1;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (st->sessions[i].in_use && st->sessions[i].transfer_id == tid) return i;
    }
    return -1;
}

/* Giải phóng 1 slot phiên để dùng lại, khi 1 lượt truyền hoàn tất, gặp lỗi,
 * hoặc bị huỷ. Chỉ reset session_t; việc đóng/gỡ các conn data/control
 * liên quan là trách nhiệm của caller. */
void session_release(session_table_t *st, int idx) {
    memset(&st->sessions[idx], 0, sizeof st->sessions[idx]);
    for (int c = 0; c < MAX_STREAMS; c++) {
        st->sessions[idx].data_a[c] = -1;
        st->sessions[idx].data_b[c] = -1;
    }
}
