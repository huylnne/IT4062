/* common/validate.h — quy tắc kiểm tra đầu vào dùng chung cho cả Tracker
 * và Peer (SPEC v2 mục 4.3). Không bao giờ tin dữ liệu từ mạng gửi tới;
 * luôn gọi các hàm này trước khi dùng bất kỳ chuỗi hay giá trị kích thước
 * nào nhận được.
 */
#ifndef BTL_VALIDATE_H
#define BTL_VALIDATE_H
#include <stddef.h>
#include <stdint.h>

/* Trả 1 nếu tên file hợp lệ (độ dài 1..255, không có byte NUL/byte điều
 * khiển, không có '/' hay '\\', không phải "." hay ".."), ngược lại trả 0. */
int validate_filename(const char *s, size_t len);

/* Trả 1 nếu username hợp lệ (độ dài 3..32, chỉ gồm ký tự [A-Za-z0-9_]). */
int validate_username(const char *s, size_t len);

/* Trả 1 nếu từ khoá tìm kiếm hợp lệ (độ dài 1..255, không có byte điều khiển). */
int validate_keyword(const char *s, size_t len);

/* Trả 1 nếu 0 < size <= MAX_FILE_SIZE. */
int validate_filesize(uint64_t size);

/* Tìm chuỗi con không phân biệt hoa/thường (chỉ với chữ cái ASCII): trả 1
 * nếu needle xuất hiện ở đâu đó trong haystack. */
int ascii_ci_substr(const char *haystack, size_t hlen,
                     const char *needle, size_t nlen);

#endif
