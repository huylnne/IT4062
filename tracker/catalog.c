/* tracker/catalog.c — xem catalog.h. Duyệt tuyến tính là đủ nhanh: MAX_CATALOG
 * chỉ 4096, và các thao tác chỉ xảy ra lúc SHARE/UNSHARE/ngắt kết nối, không
 * phải đường xử lý nóng (hot path) chạy mỗi frame.
 */
#include "catalog.h"
#include <string.h>

/* Xoá trắng catalog (mọi entry đều rảnh, count = 0). Gọi đúng 1 lần lúc
 * khởi động. */
void catalog_init(catalog_t *cat) {
    memset(cat, 0, sizeof *cat);
}

/* Duyệt các entry theo đúng thứ tự thêm vào (qua cat->order) tìm 1 entry
 * đang dùng (in_use) khớp chính xác (owner,filename). Hàm tra cứu dùng
 * chung cho catalog_find/catalog_remove/catalog_get_size. Trả về chỉ số
 * (index) vào cat->entries[], hoặc -1 nếu không tìm thấy. */
static int find_idx(catalog_t *cat, const char *owner, size_t owner_len,
                     const char *filename, size_t filename_len) {
    for (int k = 0; k < cat->count; k++) {
        int i = cat->order[k];
        catalog_entry_t *e = &cat->entries[i];
        if (!e->in_use) continue;
        if ((size_t)e->owner_len == owner_len &&
            memcmp(e->owner, owner, owner_len) == 0 &&
            (size_t)e->filename_len == filename_len &&
            memcmp(e->filename, filename, filename_len) == 0) {
            return i;
        }
    }
    return -1;
}

/* Kiểm tra tồn tại (dùng ngoài file này): SHARE gọi hàm này để từ chối
 * công bố trùng (owner,filename). */
int catalog_find(catalog_t *cat, const char *owner, size_t owner_len,
                  const char *filename, size_t filename_len) {
    return find_idx(cat, owner, owner_len, filename, filename_len) >= 0;
}

/* Thêm 1 entry catalog mới cho file mà 1 conn CONTROL vừa công bố qua
 * SHARE. Trả -1 nếu catalog đã đầy MAX_CATALOG (caller báo ERR_FULL), hoặc
 * (trường hợp phòng vệ) nếu không tìm được slot trống dù count < MAX_CATALOG
 * (không nên xảy ra nếu count luôn đồng bộ đúng). Không tự kiểm tra trùng
 * lặp; caller phải gọi catalog_find() trước. */
int catalog_add(catalog_t *cat, int owner_conn, const char *owner, size_t owner_len,
                 const char *filename, size_t filename_len, uint64_t size) {
    if (cat->count >= MAX_CATALOG) return -1;
    /* tìm 1 slot trống (mảng entries có thể có "lỗ hổng" do đã xoá trước đó) */
    int slot = -1;
    for (int i = 0; i < MAX_CATALOG; i++) {
        if (!cat->entries[i].in_use) { slot = i; break; }
    }
    if (slot < 0) return -1;
    catalog_entry_t *e = &cat->entries[slot];
    e->in_use = 1;
    e->owner_conn = owner_conn;
    memcpy(e->owner, owner, owner_len);
    e->owner_len = (int)owner_len;
    memcpy(e->filename, filename, filename_len);
    e->filename_len = (int)filename_len;
    e->size = size;
    cat->order[cat->count++] = slot;
    return 0;
}

/* Xoá `slot` khỏi mảng order[] (mảng theo thứ tự thêm vào), dồn các entry
 * phía sau lên và giảm count. Không đụng tới entries[slot] — caller tự xoá
 * in_use trước/sau khi gọi hàm này. */
static void remove_from_order(catalog_t *cat, int slot) {
    for (int k = 0; k < cat->count; k++) {
        if (cat->order[k] == slot) {
            memmove(&cat->order[k], &cat->order[k+1],
                    (size_t)(cat->count - k - 1) * sizeof(int));
            cat->count--;
            return;
        }
    }
}

/* Xoá 1 entry (owner,filename) duy nhất — dùng cho lệnh UNSHARE. */
int catalog_remove(catalog_t *cat, const char *owner, size_t owner_len,
                    const char *filename, size_t filename_len) {
    int slot = find_idx(cat, owner, owner_len, filename, filename_len);
    if (slot < 0) return 0;
    cat->entries[slot].in_use = 0;
    remove_from_order(cat, slot);
    return 1;
}

/* Dọn dẹp hàng loạt khi 1 conn CONTROL ngắt kết nối: xoá mọi entry catalog
 * mà nó sở hữu, để các peer khác không còn thấy những file không còn ai
 * phục vụ nữa. Gom trước danh sách slot cần xoá rồi mới xoá, để tránh sửa
 * cat->order ngay trong lúc đang duyệt nó. */
void catalog_remove_all_by_conn(catalog_t *cat, int owner_conn) {
    int slots[MAX_CATALOG];
    int n = 0;
    for (int k = 0; k < cat->count; k++) {
        int i = cat->order[k];
        if (cat->entries[i].in_use && cat->entries[i].owner_conn == owner_conn) {
            slots[n++] = i;
        }
    }
    for (int j = 0; j < n; j++) {
        cat->entries[slots[j]].in_use = 0;
        remove_from_order(cat, slots[j]);
    }
}

/* Dùng khi xử lý GET để biết kích thước file (số chunk tổng do caller tự
 * tính thêm) trước khi mở 1 phiên truyền. */
int catalog_get_size(catalog_t *cat, const char *owner, size_t owner_len,
                      const char *filename, size_t filename_len, uint64_t *size_out) {
    int slot = find_idx(cat, owner, owner_len, filename, filename_len);
    if (slot < 0) return 0;
    *size_out = cat->entries[slot].size;
    return 1;
}
