/* peer/link.h — kênh điều khiển (link) của Peer tới Tracker: JOIN, hàng
 * đợi (FIFO) lệnh đang chờ trả lời, PING/PONG, phát hiện mất kết nối và
 * reconnect kèm backoff (SPEC 7.4, 7.10).
 */
#ifndef PEER_LINK_H
#define PEER_LINK_H
#include "peer_ctx.h"

/* Phân tích chuỗi HOST:PORT vào các trường của link. Trả về 0 nếu thành
 * công, -1 nếu sai định dạng. */
int link_parse_tracker_addr(link_ctx_t *lk, const char *hostport);

void link_init(link_ctx_t *lk, const char *username);

/* Lần kết nối đầu tiên, kiểu chờ đồng bộ (gần như blocking), chỉ dùng lúc
 * khởi động (SPEC 7.10 "Khởi động lần đầu"): thử connect + JOIN trong thời
 * hạn CONNECT_TIMEOUT, chờ đồng bộ (vì lúc này phần còn lại của chương
 * trình chưa chạy). Trả về 0 nếu thành công (state chuyển thành READY),
 * -1 nếu thất bại (nơi gọi phải in lỗi ra stderr rồi exit(1)). */
int link_initial_connect(peer_ctx_t *ctx);

/* Các biến thể non-blocking, dùng bởi vòng lặp chính khi chương trình đã
 * chạy. */
void link_begin_connect(peer_ctx_t *ctx, long now);
int link_want_pollout(const link_ctx_t *lk);

/* Gọi khi poll() báo fd của link có thể đọc/ghi/có lỗi. */
void link_on_readable(peer_ctx_t *ctx, long now);
void link_on_writable(peer_ctx_t *ctx, long now);
void link_on_error(peer_ctx_t *ctx, long now);

/* Chạy các kiểm tra định kỳ: tới hạn gửi PING, PEER_SILENCE_TIMEOUT, tới
 * giờ thử reconnect theo backoff. Gọi mỗi PEER_TICK. */
void link_run_timers(peer_ctx_t *ctx, long now);

/* Dỡ bỏ link (luồng xử lý TRACKER_LOST, SPEC 7.10) và lên lịch thử
 * reconnect. */
void link_handle_disconnect(peer_ctx_t *ctx, long now);

/* ---- các hàm gửi lệnh: mỗi hàm đưa frame yêu cầu vào hàng đợi gửi và
 * thêm 1 pending_cmd_t, để khi có trả lời thì khớp đúng với lệnh CLI nào
 * đang chờ để in kết quả. ---- */
int link_send_join(peer_ctx_t *ctx);
int link_send_quit(peer_ctx_t *ctx);
int link_send_share(peer_ctx_t *ctx, const char *path, const char *filename,
                     size_t filename_len, uint64_t size);
int link_send_unshare(peer_ctx_t *ctx, const char *filename, size_t filename_len);
int link_send_list(peer_ctx_t *ctx);
int link_send_search(peer_ctx_t *ctx, const char *keyword, size_t keyword_len);
int link_send_get(peer_ctx_t *ctx, const char *owner, size_t owner_len,
                   const char *filename, size_t filename_len, uint8_t streams);
int link_send_cancel(peer_ctx_t *ctx, uint32_t tid);
/* Gửi 1 frame điều khiển thô (dùng bởi download/upload để gửi OK/ERR/CANCEL
 * cho 1 phiên đang hoạt động, và bởi main.c cho các frame gắn với phiên). */
int link_send_frame(peer_ctx_t *ctx, uint8_t type, uint8_t flags,
                     uint32_t tid, const uint8_t *payload, size_t len);

/* Chờ (tối đa timeout_ms) cho tới khi hàng đợi gửi của kênh điều khiển đã
 * đẩy hết xuống socket, hoặc link chết giữa chừng. Dùng ngay trước khi 1
 * phiên tải/gửi đóng các kênh *dữ liệu* của nó, để thông điệp OK/ERR cuối
 * cùng trên kênh điều khiển có cơ hội tốt hơn nhiều để tới Tracker trước
 * khi EOF của kênh dữ liệu tới (SPEC 7.6 bước 4 / 7.8): nếu không, Tracker
 * đôi khi sẽ thấy kênh dữ liệu đóng trước và hiểu nhầm 1 lần kết thúc bình
 * thường thành CHANNEL_LOST. Đây chỉ là cách giảm thiểu rủi ro tốt nhất có
 * thể (best-effort), không phải điều giao thức đảm bảo chắc chắn — xem
 * NOTES.md. */
void link_flush_blocking(peer_ctx_t *ctx, int timeout_ms);

#endif
