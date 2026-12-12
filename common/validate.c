/* common/validate.c — cài đặt kiểm tra tên file/username/từ khoá/kích
 * thước theo SPEC v2 mục 4.3. Viết 1 lần, dùng chung cho cả Tracker và Peer.
 */
#include "validate.h"
#include "protocol.h"
#include <string.h>
#include <ctype.h>

/* Đúng với ký tự điều khiển ASCII (gồm cả DEL, 0x7F) — các ký tự này bị
 * từ chối trong tên file/từ khoá để không làm hỏng output terminal hay
 * dòng log khi sau này in/hiển thị ra. */
static int is_control_byte(unsigned char c) {
    return c < 0x20 || c == 0x7F;
}

/* Từ chối tên rỗng/quá dài, 2 trường hợp đặc biệt "." và "..", byte NUL và
 * các byte điều khiển khác, cùng ký tự phân cách đường dẫn ('/' và '\\') —
 * riêng 2 ký tự này bị chặn để tên file không thể dùng để thoát ra ngoài
 * thư mục chia sẻ/tải về dự định. */
int validate_filename(const char *s, size_t len) {
    if (len < 1 || len > NAME_MAX_LEN) return 0;
    if (len == 1 && s[0] == '.') return 0;
    if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x00 || is_control_byte(c)) return 0;
        if (c == '/' || c == '\\') return 0;
    }
    return 1;
}

/* Giới hạn username vào 1 tập ký tự an toàn, dễ chịu ([A-Za-z0-9_]), để
 * luôn in lại được trong log/thông báo mà không cần escape gì thêm. */
int validate_username(const char *s, size_t len) {
    if (len < USER_MIN_LEN || len > USER_MAX_LEN) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_';
        if (!ok) return 0;
    }
    return 1;
}

/* Từ khoá tìm kiếm (payload của MSG_SEARCH) ít khắt khe hơn tên file —
 * byte in được nào cũng chấp nhận — nhưng vẫn không được chứa byte điều
 * khiển. */
int validate_keyword(const char *s, size_t len) {
    if (len < 1 || len > NAME_MAX_LEN) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (is_control_byte(c)) return 0;
    }
    return 1;
}

/* Từ chối cả size == 0 lẫn mọi giá trị vượt MAX_FILE_SIZE (2 GiB): file
 * rỗng không có chunk nào để truyền, sẽ phải xử lý riêng (special-case)
 * xuyên suốt logic truyền theo chunk — nên đơn giản nhất là cấm luôn từ
 * đầu. */
int validate_filesize(uint64_t size) {
    return size > 0 && size <= MAX_FILE_SIZE;
}

/* Chỉ chuyển chữ thường với ký tự chữ cái ASCII; mọi ký tự khác giữ
 * nguyên (không xử lý theo locale hay đa byte, vì tên file/từ khoá ở đây
 * được coi là byte thô, không phải text Unicode). */
static unsigned char ascii_lower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return (unsigned char)(c - 'A' + 'a');
    return c;
}

/* Tìm chuỗi con không phân biệt hoa/thường theo cách đơn giản O(hlen*nlen),
 * dùng để khớp từ khoá MSG_SEARCH với tên file đang chia sẻ. Kích thước
 * catalog (MAX_CATALOG) và độ dài từ khoá đều đủ nhỏ nên cách quét đơn
 * giản này là đủ dùng, không cần thuật toán so khớp chuỗi phức tạp hơn. */
int ascii_ci_substr(const char *haystack, size_t hlen,
                     const char *needle, size_t nlen) {
    if (nlen == 0) return 1;
    if (nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        for (; j < nlen; j++) {
            if (ascii_lower((unsigned char)haystack[i+j]) !=
                ascii_lower((unsigned char)needle[j])) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}
