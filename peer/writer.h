/* peer/writer.h — luồng ghi đĩa riêng của phiên tải (download). Đây là file
 * DUY NHẤT trong cả chương trình dùng pthread/mutex (SPEC "Mỗi phiên tải có
 * đúng một luồng ghi đĩa chỉ chạy pwrite()").
 */
#ifndef PEER_WRITER_H
#define PEER_WRITER_H
#include "peer_ctx.h"

/* Khởi động luồng ghi đĩa cho phiên s (đã có sẵn fd_file, slots[] được cấp
 * phát từ trước). Trả về 0 nếu thành công, -1 nếu lỗi. */
int writer_start(download_session_t *s, const fault_opts_t *fault);

/* Báo cho luồng ghi đĩa thoát ra rồi join lại (chờ nó kết thúc hẳn). Gọi an
 * toàn ngay cả khi writer_start thất bại giữa chừng (có kiểm tra
 * s->writer_started ở nơi khác). */
void writer_stop(download_session_t *s);

/* Gọi từ luồng chính: giao slot `slot` (đã chứa sẵn dữ liệu chunk) cho luồng
 * ghi đĩa để nó tự gọi pwrite(). */
void writer_submit(download_session_t *s, int slot);

/* Gọi từ luồng chính, sau khi wake pipe báo có hoạt động: gom hết mọi kết
 * quả ghi đã xong, cập nhật chunk_state/used/received_count. Đặt *io_error
 * = 1 nếu có lần pwrite nào lỗi (nơi gọi phải huỷ phiên với FILE_IO); nếu
 * không thì giữ nguyên giá trị cũ. */
void writer_drain_results(download_session_t *s);
int writer_had_io_error(download_session_t *s);

#endif
