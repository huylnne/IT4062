/* common/util.c — xem util.h để biết hợp đồng từng hàm. */
#include "util.h"
#include "protocol.h"
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/random.h>

/* Dùng CLOCK_MONOTONIC (không phải giờ hệ thống) để các bộ đếm giờ hết
 * hạn (PARTIAL_FRAME_TIMEOUT, CHUNK_ACK_TIMEOUT...) không bị ảnh hưởng nếu
 * đồng hồ hệ thống bị chỉnh tay/nhảy do NTP. Mốc 0 là tuỳ ý, chỉ có ý nghĩa
 * khi lấy hiệu giữa 2 lần gọi now_ms(). */
long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Đặt fd sang chế độ non-blocking (read/write/accept/connect trả về
 * EAGAIN/EWOULDBLOCK thay vì bị chặn đứng chờ) — bắt buộc cho vòng lặp sự
 * kiện 1 luồng dựa trên poll() mà cả Tracker lẫn Peer dùng. */
int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    return 0;
}

/* Điền buf bằng len byte lấy từ bộ sinh số ngẫu nhiên an toàn mật mã của
 * kernel. Lặp lại để xử lý trường hợp đọc thiếu/bị ngắt bởi EINTR, vì
 * getrandom() không đảm bảo luôn trả đủ số byte yêu cầu trong 1 lần gọi. */
int random_bytes(void *buf, size_t len) {
    uint8_t *p = buf;
    size_t got = 0;
    while (got < len) {
        ssize_t r = getrandom(p + got, len - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

/* Sinh 1 token ngẫu nhiên cho phiên/lượt truyền. Lặp lại tới khi khác 0 vì
 * giá trị 0 được caller dành riêng để báo "chưa có token"/"chưa đặt"; nhánh
 * dự phòng (trộn giờ hệ thống với PID) chỉ chạy khi getrandom() thật sự
 * lỗi, điều không nên xảy ra trên 1 hệ Linux bình thường. */
uint32_t random_token(void) {
    uint32_t v = 0;
    do {
        if (random_bytes(&v, sizeof(v)) != 0) {
            /* dự phòng, không nên xảy ra trên Linux */
            v = (uint32_t)(now_ms() * 2654435761u) ^ (uint32_t)getpid();
        }
    } while (v == 0);
    return v;
}

/* Xem util.h: tính ceil(size / CHUNK_SIZE), với size==0 được xử lý riêng
 * trả về 0 chunk thay vì chia (tránh chia cho 0 về mặt khái niệm, dù phép
 * tính ở đây không thực sự chia cho size). */
uint32_t chunk_count_for_size(uint64_t size) {
    if (size == 0) return 0;
    return (uint32_t)((size + CHUNK_SIZE - 1) / CHUNK_SIZE);
}

/* ---- byte_queue_t ---- */

/* Khởi tạo 1 hàng đợi rỗng, chưa có bộ nhớ chứa gì (sẽ cấp phát khi cần,
 * ngay lần bq_append đầu tiên). */
void bq_init(byte_queue_t *q) {
    q->data = NULL;
    q->len = 0;
    q->cap = 0;
    q->off = 0;
}

/* Giải phóng bộ nhớ chứa của hàng đợi. Gọi an toàn kể cả khi hàng đợi đã
 * rỗng hoặc mới được khởi tạo bằng 0. */
void bq_free(byte_queue_t *q) {
    free(q->data);
    q->data = NULL;
    q->len = q->cap = q->off = 0;
}

/* Đảm bảo có ít nhất `extra` byte trống sau q->len: trước tiên thử dồn lại
 * (gạt bỏ phần đã tiêu thụ [0,off) để không tiếp tục chiếm dung lượng),
 * nếu vẫn chưa đủ thì tăng gấp đôi cấp phát cho tới khi vừa. Tăng theo kiểu
 * nhân đôi giữ chi phí append trung bình là O(1), dù hàng đợi gửi lớn dần
 * từng lần ghi nhỏ một. */
static int bq_ensure(byte_queue_t *q, size_t extra) {
    size_t used = q->len - q->off;
    if (q->off > 0 && (q->cap - q->len) < extra) {
        /* dồn lại: bỏ phần đầu đã gửi xong */
        memmove(q->data, q->data + q->off, used);
        q->len = used;
        q->off = 0;
    }
    if (q->cap - q->len >= extra) return 0;
    size_t newcap = q->cap ? q->cap * 2 : 4096;
    while (newcap - q->len < extra) newcap *= 2;
    uint8_t *nd = realloc(q->data, newcap);
    if (!nd) return -1;
    q->data = nd;
    q->cap = newcap;
    return 0;
}

/* Thêm len byte vào cuối hàng đợi (vd 1 frame gửi đi đang chờ được đẩy
 * xuống socket non-blocking). */
int bq_append(byte_queue_t *q, const uint8_t *data, size_t len) {
    if (len == 0) return 0;
    if (bq_ensure(q, len) != 0) return -1;
    memcpy(q->data + q->len, data, len);
    q->len += len;
    return 0;
}

/* Số byte còn đang chờ được ghi ra (độ dài hàng đợi trừ phần đã tiêu
 * thụ/gửi xong). */
size_t bq_size(const byte_queue_t *q) {
    return q->len - q->off;
}

/* Đánh dấu n byte đầu tiên đã gửi xong, bằng cách tăng offset đọc (không
 * di chuyển dữ liệu ở đây; việc thu hồi chỗ trống diễn ra lười biếng trong
 * bq_ensure). Trở về trạng thái rỗng hẳn khi đã tiêu thụ hết, để lần append
 * sau bắt đầu lại từ offset 0 thay vì để q->off cứ lớn dần mãi. */
void bq_consume(byte_queue_t *q, size_t n) {
    q->off += n;
    if (q->off == q->len) {
        q->off = 0;
        q->len = 0;
    }
}

/* Con trỏ tới byte đầu tiên chưa gửi, dùng thẳng được cho write()/send();
 * trả NULL khi hàng đợi rỗng để caller bỏ qua hẳn việc thử ghi. */
const uint8_t *bq_data(const byte_queue_t *q) {
    if (q->len == q->off) return NULL;
    return q->data + q->off;
}

/* ---- gom khoảng thiếu (SPEC 7.7) ---- */

/* Quét chunk_missing tại các chỉ số next_expected, next_expected+stride,
 * ... cho tới (không tính) end, và gom các chỉ số thiếu liên tiếp (theo
 * đơn vị `stride`, không nhất thiết là 1 — dùng để nhiều kênh song song
 * mỗi kênh tự xin 1 tập chunk xen kẽ riêng) thành các khoảng [first,last].
 * Đây là cách 1 Peer biến bitmap trạng thái từng chunk của mình thành 1
 * yêu cầu gửi lại REQ_RANGE/NACK gọn gàng, thay vì liệt kê từng chunk id
 * thiếu một. */
int gather_missing_ranges(const uint8_t *chunk_missing, uint32_t next_expected,
                           uint32_t end, uint32_t stride,
                           chunk_range_t *out, int max_ranges) {
    int n = 0;
    uint32_t m = next_expected;
    int in_run = 0;
    uint32_t run_first = 0, run_last = 0;
    while (m < end) {
        if (chunk_missing[m]) {
            /* kéo dài chuỗi chunk thiếu hiện tại, hoặc bắt đầu 1 chuỗi mới */
            if (!in_run) {
                in_run = 1;
                run_first = m;
                run_last = m;
            } else {
                run_last = m;
            }
        } else {
            /* chunk đã có: chốt lại chuỗi đang dở (nếu có) */
            if (in_run) {
                if (n < max_ranges) {
                    out[n].first = run_first;
                    out[n].last = run_last;
                    n++;
                }
                in_run = 0;
            }
        }
        if (m > UINT32_MAX - stride) break; /* chặn tràn số */
        m += stride;
    }
    /* chốt nốt chuỗi còn đang dở khi quét tới hết `end` */
    if (in_run && n < max_ranges) {
        out[n].first = run_first;
        out[n].last = run_last;
        n++;
    }
    return n;
}

/* ---- tên file cuối cùng không ghi đè (SPEC 7.6) ---- */

/* Xem util.h để biết quy tắc đánh số ứng viên. Caller thường thử lần lượt
 * n = 0, 1, 2, ... đối chiếu với hệ thống file/catalog, rồi dùng tên đầu
 * tiên chưa tồn tại — để tránh âm thầm ghi đè 1 file trùng tên với lượt
 * tải đang chạy hoặc đã xong trước đó. */
int make_candidate_name(const char *base, size_t base_len, int n,
                         char *out, size_t cap) {
    if (n == 0) {
        if (base_len + 1 > cap) return -1;
        memcpy(out, base, base_len);
        out[base_len] = '\0';
        return 0;
    }
    /* tìm dấu '.' cuối cùng mà không phải ký tự đầu tiên */
    long dot = -1;
    for (size_t i = base_len; i > 0; i--) {
        if (base[i-1] == '.') {
            if (i - 1 == 0) { dot = -1; } /* dấu chấm ở đầu (vd ".bashrc"): coi như không có phần mở rộng */
            else dot = (long)(i - 1);
            break;
        }
    }
    size_t stem_len = (dot >= 0) ? (size_t)dot : base_len;
    const char *ext = (dot >= 0) ? base + dot : "";
    size_t ext_len = (dot >= 0) ? base_len - (size_t)dot : 0;

    /* Chèn " (n)" ngay trước phần mở rộng, vd "report (2).pdf". */
    int written = snprintf(out, cap, "%.*s (%d)%.*s",
                            (int)stem_len, base, n, (int)ext_len, ext);
    if (written < 0 || (size_t)written >= cap) return -1;
    return 0;
}

/* ---- tên gọi của mã lỗi ---- */
/* Bảng tra cứu thẳng từ enum ERR_* (protocol.h) sang token dạng ASCII dùng
 * trên dây truyền/trong log (vd cho "ERR <TÊN>" hoặc
 * "FAILED reason=<TÊN>"); phải tự tay giữ đồng bộ với enum — thêm 1 mã
 * ERR_* mới thì phải thêm 1 case tương ứng ở đây. */
const char *err_code_name(int code) {
    switch (code) {
    case ERR_BAD_FRAME: return "BAD_FRAME";
    case ERR_NOT_JOINED: return "NOT_JOINED";
    case ERR_ALREADY_JOINED: return "ALREADY_JOINED";
    case ERR_NAME_TAKEN: return "NAME_TAKEN";
    case ERR_BAD_USERNAME: return "BAD_USERNAME";
    case ERR_BAD_FILENAME: return "BAD_FILENAME";
    case ERR_BAD_SIZE: return "BAD_SIZE";
    case ERR_ALREADY_SHARED: return "ALREADY_SHARED";
    case ERR_NOT_FOUND: return "NOT_FOUND";
    case ERR_OWNER_OFFLINE: return "OWNER_OFFLINE";
    case ERR_SELF_GET: return "SELF_GET";
    case ERR_TIMEOUT: return "TIMEOUT";
    case ERR_NO_PROGRESS: return "NO_PROGRESS";
    case ERR_FILE_IO: return "FILE_IO";
    case ERR_HASH_MISMATCH: return "HASH_MISMATCH";
    case ERR_UNKNOWN_TYPE: return "UNKNOWN_TYPE";
    case ERR_FULL: return "FULL";
    case ERR_BAD_VERSION: return "BAD_VERSION";
    case ERR_BUSY_DOWNLOAD: return "BUSY_DOWNLOAD";
    case ERR_DATA_JOIN_TIMEOUT: return "DATA_JOIN_TIMEOUT";
    case ERR_BAD_TOKEN: return "BAD_TOKEN";
    case ERR_CHANNEL_LOST: return "CHANNEL_LOST";
    default: return "UNKNOWN";
    }
}
