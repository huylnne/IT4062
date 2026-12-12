/* tracker/handlers.h — trạng thái Tracker và phân loại lệnh trên kênh
 * điều khiển (SPEC 7.2.1, 7.2.2), ghép cặp DATA_JOIN và chuyển tiếp dữ
 * liệu (SPEC 7.2.2, phần data-join/relay), huỷ/kết thúc/đóng phiên và
 * điều tiết ngược (SPEC 7.2.3, 7.3).
 */
#ifndef TRACKER_HANDLERS_H
#define TRACKER_HANDLERS_H

#include "conn.h"
#include "catalog.h"
#include "session.h"

typedef struct {
    conn_table_t conns;
    catalog_t catalog;
    session_table_t sessions;
} tracker_ctx_t;

void tracker_ctx_init(tracker_ctx_t *ctx, int max_conn);

/* Phân loại và xử lý 1 frame vừa nhận đủ trên 1 kết nối CONTROL (hoặc NEW).
 * conn_idx là chỉ số kết nối trong ctx->conns. now là now_ms(). */
void handle_control_frame(tracker_ctx_t *ctx, int conn_idx,
                           const frame_header_t *hdr, const uint8_t *payload,
                           long now);

/* Phân loại và xử lý 1 frame vừa nhận đủ trên 1 kết nối DATA (có thể vẫn
 * đang CONN_NEW nếu đây là frame đầu tiên của nó, bắt buộc phải là
 * DATA_JOIN). */
void handle_data_frame(tracker_ctx_t *ctx, int conn_idx,
                        const frame_header_t *hdr, const uint8_t *payload,
                        long now);

/* Chạy mọi kiểm tra hết giờ định kỳ (SPEC 7.1 bước 4): frame gửi dở,
 * im lặng trên kênh điều khiển, DATA_JOIN_TIMEOUT, SESSION_IDLE_TIMEOUT,
 * hàng đợi nghẽn. Đồng thời áp dụng tạm dừng/mở lại do điều tiết ngược
 * (backpressure pause/unpause, SPEC 7.3). */
void tracker_run_timers(tracker_ctx_t *ctx, long now);

/* Dọn dẹp 1 kết nối đã được đánh dấu pending_close và đã gửi hết hàng đợi
 * (hoặc đã hết khoảng ân hạn) -- SPEC 7.1.1. Đóng fd và trả lại slot. Nơi
 * gọi tự duyệt rồi gọi hàm này thay vì giải phóng trực tiếp ngay giữa lượt
 * đọc/ghi chính. */
void tracker_finalize_close(tracker_ctx_t *ctx, int conn_idx, long now);

/* Bắt đầu đóng conn_idx (SPEC 7.1.1): chạy các việc phát sinh khi "1 kết
 * nối vừa bị đánh dấu đóng" (dọn catalog, báo SOURCE_GONE/ABORT/
 * CHANNEL_LOST cho phiên liên quan) rồi đánh dấu pending_close. Gọi nhiều
 * lần vẫn an toàn. */
void tracker_begin_close(tracker_ctx_t *ctx, int conn_idx, long now);

#endif
