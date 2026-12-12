/* peer/shares.h — danh sách file đang chia sẻ của chính peer này (SPEC 7.4).
 * Chỉ lưu trong RAM, không ghi ra đĩa. */
#ifndef PEER_SHARES_H
#define PEER_SHARES_H
#include "peer_ctx.h"

void shares_init(shares_list_t *sl);
/* Thêm (path, filename, size). Trả về 0 nếu thành công, -1 nếu danh sách
 * đầy hoặc filename đã tồn tại. */
int shares_add(shares_list_t *sl, const char *path, const char *filename,
               size_t filename_len, uint64_t size);
/* Xoá theo filename. Trả về 1 nếu xoá được, 0 nếu không tìm thấy. */
int shares_remove(shares_list_t *sl, const char *filename, size_t filename_len);
/* Tìm theo filename. Trả về con trỏ tới entry, hoặc NULL nếu không có. */
share_entry_t *shares_find(shares_list_t *sl, const char *filename, size_t filename_len);

#endif
