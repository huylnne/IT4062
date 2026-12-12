/* peer/download.h — phiên tải file (vai trò nhận): slot, giao việc cho
 * luồng ghi đĩa, ACK/NACK/REQ_RANGE, phát hiện chunk thiếu, hoàn tất
 * (SPEC 7.6, 7.7, 7.8).
 */
#ifndef PEER_DOWNLOAD_H
#define PEER_DOWNLOAD_H
#include "peer_ctx.h"
#include <poll.h>

void download_init(peer_ctx_t *ctx);

/* Điểm vào từ CLI: kiểm tra cục bộ, chuẩn bị gửi lệnh GET. Việc gửi GET
 * thật sự do link_send_get (gọi từ cli.c) đảm nhiệm; hàm này chỉ kiểm tra
 * chưa có phiên tải nào khác đang chạy và tên file đúng cú pháp. */
int download_can_start(peer_ctx_t *ctx);

/* Tracker đã chấp nhận GET: tạo và khởi động phiên tải (kết nối dữ liệu,
 * luồng ghi đĩa, theo dõi chunk/slot). */
void download_on_get_ok(peer_ctx_t *ctx, uint32_t tid, const char *owner, size_t owner_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token);
void download_on_busy(peer_ctx_t *ctx, const char *owner, size_t owner_len);
/* Peer nguồn mất kết nối giữa chừng (Tracker báo xuống); huỷ phiên khớp tid. */
void download_on_source_gone(peer_ctx_t *ctx, uint32_t tid);
/* ERR trên kênh điều khiển ứng với tid; huỷ phiên kèm đúng mã lỗi. */
void download_on_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code);
int download_owns_tid(peer_ctx_t *ctx, uint32_t tid);

int download_is_active(peer_ctx_t *ctx);
void download_cancel(peer_ctx_t *ctx); /* lệnh 'cancel' của người dùng */
/* Thêm fd của các kênh dữ liệu đang hoạt động (và wake pipe của luồng ghi
 * đĩa) vào tập poll của nơi gọi. */
void download_collect_pollfds(peer_ctx_t *ctx, struct pollfd *pfds, int *n, int cap);
/* Chuyển 1 sự kiện poll() (đọc được/ghi được) trên fd cho module download
 * xử lý; không làm gì nếu fd không thuộc phiên đang hoạt động. */
void download_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now);
/* Việc định kỳ mỗi tick: khoảng ân hạn CHANNEL_LOST, xả hàng đợi frame bị
 * trễ cố ý (--fault-delay), in dòng PROGRESS có giới hạn tần suất. Gọi mỗi
 * PEER_TICK. */
void download_run_timers(peer_ctx_t *ctx, long now);
/* Kênh điều khiển tới Tracker đã chết; huỷ mọi phiên tải đang chạy (không
 * thể hoàn tất nếu thiếu Tracker). */
void download_on_tracker_lost(peer_ctx_t *ctx);
void download_print_status(peer_ctx_t *ctx);

#endif
