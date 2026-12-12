/* peer/fault.h — các tuỳ chọn mô phỏng lỗi mạng, chỉ dùng để test (SPEC 8.3). */
#ifndef PEER_FAULT_H
#define PEER_FAULT_H
#include "peer_ctx.h"

void fault_init(fault_opts_t *f);
/* Đọc 1 tham số dòng lệnh kiểu --fault-* hoặc PEER_FIXED_WINDOW. Trả về 1
 * nếu nhận ra và đã dùng hết argv[i] (dạng "--x=y" gộp trong 1 tham số),
 * trả về 0 nếu không phải tuỳ chọn fault. */
int fault_parse_arg(fault_opts_t *f, const char *arg);
/* Đúng nếu chunk_id nằm trong danh sách chủ động không gửi lần đầu. */
int fault_should_drop(const fault_opts_t *f, uint32_t chunk_id);
/* Đúng nếu chunk_id là chunk duy nhất bị cố ý làm hỏng ở lần gửi đầu. */
int fault_should_corrupt(const fault_opts_t *f, uint32_t chunk_id);

#endif
