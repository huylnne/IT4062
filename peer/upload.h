/* peer/upload.h — phiên gửi file (vai trò nguồn): pread + SHA-256, N kết
 * nối dữ liệu, máy trạng thái từng chunk, gửi lại khi lỗi, cwnd (SPEC 7.5).
 */
#ifndef PEER_UPLOAD_H
#define PEER_UPLOAD_H
#include "peer_ctx.h"
#include <poll.h>

void upload_init(peer_ctx_t *ctx);

/* Các "hook" mở phiên / báo sự kiện phiên, được link.c gọi khi có frame
 * tương ứng tới trên kênh điều khiển. */
void upload_on_send_req(peer_ctx_t *ctx, uint32_t tid, const char *requester, size_t requester_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token);
void upload_on_session_ok(peer_ctx_t *ctx, uint32_t tid);
void upload_on_session_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code);
void upload_on_abort(peer_ctx_t *ctx, uint32_t tid, uint16_t reason);
/* Gọi khi có sự kiện phiên nào đó trên kênh điều khiển ứng với tid này mà
 * không thuộc về phiên upload nào — không làm gì cả cũng là xử lý hợp lệ. */
int upload_owns_tid(peer_ctx_t *ctx, uint32_t tid);

/* Tích hợp với vòng lặp chính: khai báo fd cần poll(), xử lý I/O, chạy kiểm
 * tra định kỳ (hết giờ thì gửi lại), xử lý khi 1 kết nối dữ liệu bất ngờ bị
 * đóng. */
int upload_count_active(peer_ctx_t *ctx);
void upload_collect_pollfds(peer_ctx_t *ctx, struct pollfd *pfds, int *n, int cap);
void upload_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now);
void upload_run_timers(peer_ctx_t *ctx, long now);
void upload_on_connect_progress(peer_ctx_t *ctx, long now);

#endif
