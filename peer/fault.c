/* peer/fault.c — xem fault.h. */
#include "fault.h"
#include <stdlib.h>
#include <string.h>

/* Xoá trắng mọi tuỳ chọn fault: mặc định không rớt/hỏng/trễ/đóng kênh gì cả. */
void fault_init(fault_opts_t *f) {
    memset(f, 0, sizeof *f);
}

/* Hàm phụ cho dạng tham số phổ biến "--flag=<số nguyên>": nếu arg bắt đầu
 * bằng prefix thì đọc phần còn lại thành số nguyên vào *out và trả về 1;
 * ngược lại để nguyên *out và trả về 0. */
static int parse_prefixed_int(const char *arg, const char *prefix, int *out) {
    size_t plen = strlen(prefix);
    if (strncmp(arg, prefix, plen) != 0) return 0;
    *out = atoi(arg + plen);
    return 1;
}

/* Nhận diện 1 tham số dòng lệnh --fault-* và điền vào field tương ứng của f.
 * --fault-drop= nhận 1 danh sách chunk id cách nhau bởi dấu phẩy (lần gửi
 * đầu của mỗi chunk đó sẽ bị âm thầm không gửi); các tuỳ chọn còn lại nhận
 * 1 số nguyên duy nhất. Trả về 0 (và không đụng tới f) với bất kỳ thứ gì
 * khác, để main.c tự rơi xuống nhánh báo lỗi usage của riêng nó. */
int fault_parse_arg(fault_opts_t *f, const char *arg) {
    if (strncmp(arg, "--fault-drop=", 13) == 0) {
        const char *p = arg + 13;
        f->drop_count = 0;
        while (*p && f->drop_count < FAULT_DROP_MAX) {
            char *end;
            long v = strtol(p, &end, 10);
            if (end == p) break;
            f->drop_chunks[f->drop_count++] = (uint32_t)v;
            p = (*end == ',') ? end + 1 : end;
        }
        return 1;
    }
    int v;
    if (parse_prefixed_int(arg, "--fault-corrupt=", &v)) {
        f->has_corrupt = 1; f->corrupt_chunk = (uint32_t)v; return 1;
    }
    if (parse_prefixed_int(arg, "--fault-delay=", &v)) { f->fault_delay_ms = v; return 1; }
    if (parse_prefixed_int(arg, "--fault-disk-delay=", &v)) { f->fault_disk_delay_ms = v; return 1; }
    if (parse_prefixed_int(arg, "--fault-close-channel=", &v)) {
        f->has_close_channel = 1; f->close_channel = v; return 1;
    }
    return 0;
}

/* Nơi gọi hàm này chỉ nên áp dụng kết quả cho lần gửi *đầu tiên* của 1
 * chunk (kiểm tra qua chunk_retries == 0 ở nơi gọi trong upload.c), nên 1
 * chunk bị rớt vẫn sẽ tới nơi khi được gửi lại. */
int fault_should_drop(const fault_opts_t *f, uint32_t chunk_id) {
    for (int i = 0; i < f->drop_count; i++) if (f->drop_chunks[i] == chunk_id) return 1;
    return 0;
}

/* Đúng nếu chunk_id là chunk duy nhất bị cố ý làm hỏng CRC (chỉ áp dụng
 * lần gửi đầu, giống fault_should_drop). */
int fault_should_corrupt(const fault_opts_t *f, uint32_t chunk_id) {
    return f->has_corrupt && f->corrupt_chunk == chunk_id;
}
