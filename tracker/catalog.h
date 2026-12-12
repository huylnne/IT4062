/* tracker/catalog.h — catalog file đang chia sẻ, lưu trong RAM (SPEC 7.1,
 * 7.2.1). Khoá là (username của conn sở hữu, tên file); giữ nguyên thứ tự
 * thêm vào (insertion order).
 */
#ifndef TRACKER_CATALOG_H
#define TRACKER_CATALOG_H

#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

typedef struct {
    int in_use;
    int owner_conn;              /* chỉ số (index) của conn CONTROL sở hữu file này */
    char owner[USER_MAX_LEN + 1];
    int owner_len;
    char filename[NAME_MAX_LEN + 1];
    int filename_len;
    uint64_t size;
} catalog_entry_t;

typedef struct {
    catalog_entry_t entries[MAX_CATALOG];
    int order[MAX_CATALOG]; /* chỉ số vào entries[], theo đúng thứ tự thêm vào */
    int count;              /* số entry đang tồn tại (in_use) */
} catalog_t;

/* Xoá trắng catalog (mọi entry đều rảnh, count = 0). Gọi đúng 1 lần lúc
 * khởi động. */
void catalog_init(catalog_t *cat);

/* Trả về 1 nếu (owner,filename) đã tồn tại trong catalog. */
int catalog_find(catalog_t *cat, const char *owner, size_t owner_len,
                  const char *filename, size_t filename_len);

/* Thêm 1 entry mới. Trả 0 nếu thành công, -1 nếu catalog đã đầy (ERR_FULL). */
int catalog_add(catalog_t *cat, int owner_conn, const char *owner, size_t owner_len,
                 const char *filename, size_t filename_len, uint64_t size);

/* Xoá entry (owner,filename) nếu có. Trả 1 nếu xoá được, 0 nếu không tìm thấy. */
int catalog_remove(catalog_t *cat, const char *owner, size_t owner_len,
                    const char *filename, size_t filename_len);

/* Xoá toàn bộ entry thuộc sở hữu của owner_conn (dọn dẹp khi peer ngắt
 * kết nối). */
void catalog_remove_all_by_conn(catalog_t *cat, int owner_conn);

/* Tra kích thước của (owner,filename); trả 1 và ghi vào *size_out nếu tìm
 * thấy. */
int catalog_get_size(catalog_t *cat, const char *owner, size_t owner_len,
                      const char *filename, size_t filename_len, uint64_t *size_out);

#endif
