/* peer/shares.c — xem shares.h. */
#include "shares.h"
#include <stdio.h>
#include <string.h>

/* Xoá trắng bảng; mọi entry bắt đầu ở trạng thái chưa dùng (in_use = 0). */
void shares_init(shares_list_t *sl) {
    memset(sl, 0, sizeof *sl);
}

/* Duyệt tuần tự bảng kích thước cố định, tìm entry đang dùng có filename
 * khớp chính xác (so theo độ dài + byte, không phải so chuỗi NUL-terminated). */
share_entry_t *shares_find(shares_list_t *sl, const char *filename, size_t filename_len) {
    for (int i = 0; i < SHARES_MAX; i++) {
        if (sl->entries[i].in_use &&
            (size_t)sl->entries[i].filename_len == filename_len &&
            memcmp(sl->entries[i].filename, filename, filename_len) == 0) {
            return &sl->entries[i];
        }
    }
    return NULL;
}

/* Từ chối thẳng nếu filename đã tồn tại (mỗi tên chỉ được chia sẻ 1 lần);
 * ngược lại tìm slot trống đầu tiên (không nhất thiết tuần tự sau khi đã có
 * lần xoá) rồi điền dữ liệu vào. */
int shares_add(shares_list_t *sl, const char *path, const char *filename,
               size_t filename_len, uint64_t size) {
    if (shares_find(sl, filename, filename_len)) return -1;
    if (sl->count >= SHARES_MAX) return -1;
    for (int i = 0; i < SHARES_MAX; i++) {
        if (!sl->entries[i].in_use) {
            share_entry_t *e = &sl->entries[i];
            e->in_use = 1;
            snprintf(e->path, sizeof e->path, "%s", path);
            memcpy(e->filename, filename, filename_len);
            e->filename_len = (int)filename_len;
            e->size = size;
            sl->count++;
            return 0;
        }
    }
    return -1;
}

/* Đánh dấu entry khớp là trống (không đụng tới file thật trên đĩa); slot
 * này sẽ được shares_add tái sử dụng ở lần gọi sau. */
int shares_remove(shares_list_t *sl, const char *filename, size_t filename_len) {
    share_entry_t *e = shares_find(sl, filename, filename_len);
    if (!e) return 0;
    e->in_use = 0;
    sl->count--;
    return 1;
}
