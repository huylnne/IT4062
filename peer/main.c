/* peer/main.c — phân tích tham số dòng lệnh và vòng lặp poll() chính (1
 * luồng duy nhất) cho stdin, fd điều khiển tới Tracker, mọi fd kênh dữ
 * liệu, và wake-pipe của luồng ghi đĩa (writer) thuộc phiên tải (SPEC 7.4,
 * 8.2).
 */
#include "peer_ctx.h"
#include "link.h"
#include "cli.h"
#include "shares.h"
#include "fault.h"
#include "upload.h"
#include "download.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>

/* Được SIGINT/SIGTERM đặt, để vòng lặp poll() bên dưới thoát ra gọn gàng
 * thay vì chết giữa chừng lúc đang ghi; an toàn trong signal handler vì
 * chỉ đụng tới 1 biến sig_atomic_t. */
static volatile sig_atomic_t g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

/* Gom các dòng lệnh CLI bị đọc dở qua nhiều lần read() trên stdin (1 lần
 * read() có thể trả về chưa đủ 1 dòng trọn vẹn). */
static char g_linebuf[1 << 20];
static size_t g_linebuf_len = 0;

/* Tách 1 đoạn byte thô từ stdin thành từng dòng hoàn chỉnh rồi chuyển mỗi
 * dòng cho cli_handle_line, bỏ ký tự '\r' thừa ở cuối nếu input kiểu
 * CRLF. Byte vượt quá dung lượng buffer thì âm thầm bỏ đi thay vì tràn bộ
 * nhớ. */
static void process_stdin_bytes(peer_ctx_t *ctx, const char *data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (c == '\n') {
            g_linebuf[g_linebuf_len] = '\0';
            size_t l = g_linebuf_len;
            if (l > 0 && g_linebuf[l-1] == '\r') g_linebuf[l-1] = '\0';
            cli_handle_line(ctx, g_linebuf);
            g_linebuf_len = 0;
        } else if (g_linebuf_len + 1 < sizeof g_linebuf) {
            g_linebuf[g_linebuf_len++] = c;
        }
    }
}

int main(int argc, char **argv) {
    const char *tracker_arg = NULL;
    const char *user_arg = NULL;
    const char *dl_arg = "download";
    uint8_t streams_arg = 0;
    int exit_when_idle = 0;
    const char *key_arg = NULL;
    fault_opts_t fault; fault_init(&fault);

    /* Bộ phân tích tham số dòng lệnh tự viết tay, tối giản: cờ nào nhận ra
     * thì đọc luôn giá trị đi kèm (nếu có); cái gì fault_parse_arg không
     * nhận ra thì hoặc rơi vào 1 cờ đã biết ở trên, hoặc in thông báo cách
     * dùng rồi thoát. */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tracker") == 0 && i + 1 < argc) tracker_arg = argv[++i];
        else if (strcmp(argv[i], "--user") == 0 && i + 1 < argc) user_arg = argv[++i];
        else if (strcmp(argv[i], "--dl") == 0 && i + 1 < argc) dl_arg = argv[++i];
        else if (strcmp(argv[i], "--streams") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v != 0 && v != 1 && v != 2 && v != 4 && v != 8) {
                fprintf(stderr, "--streams must be one of 0,1,2,4,8\n"); return 1;
            }
            streams_arg = (uint8_t)v;
        } else if (strcmp(argv[i], "--exit-when-idle") == 0) exit_when_idle = 1;
        else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) key_arg = argv[++i];
        else if (fault_parse_arg(&fault, argv[i])) { /* đã xử lý xong */ }
        else {
            fprintf(stderr, "usage: %s --tracker HOST:PORT --user NAME [--dl DIR] [--streams N] [--key SECRET] [--exit-when-idle]\n", argv[0]);
            return 1;
        }
    }
    if (!tracker_arg || !user_arg) {
        fprintf(stderr, "--tracker and --user are required\n");
        return 1;
    }
    if (key_arg && strlen(key_arg) > DATA_KEY_MAX_LEN) {
        fprintf(stderr, "--key must be at most %d bytes\n", DATA_KEY_MAX_LEN);
        return 1;
    }
    /* Chỉ dùng cho test (SPEC 8.3): ép cửa sổ gửi cố định bất kể rwnd phía
     * nhận báo về, độc lập với các cờ --fault-* trên dòng lệnh. */
    const char *fixed_window_env = getenv("PEER_FIXED_WINDOW");
    if (fixed_window_env) fault.fixed_window = atoi(fixed_window_env);

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    static peer_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    link_init(&ctx.link, user_arg);
    if (link_parse_tracker_addr(&ctx.link, tracker_arg) != 0) {
        fprintf(stderr, "bad --tracker address: %s\n", tracker_arg);
        return 1;
    }
    shares_init(&ctx.shares);
    upload_init(&ctx);
    download_init(&ctx);
    ctx.fault = fault;
    snprintf(ctx.dl_dir, sizeof ctx.dl_dir, "%s", dl_arg);
    ctx.requested_streams = streams_arg;
    ctx.exit_when_idle = exit_when_idle;
    if (key_arg) {
        ctx.data_key_len = strlen(key_arg);
        memcpy(ctx.data_key, key_arg, ctx.data_key_len);
    }

    if (link_initial_connect(&ctx) != 0) {
        fprintf(stderr, "could not connect/join tracker at %s\n", tracker_arg);
        return 1;
    }
    printf("READY user=%s\n", user_arg);

    /* Vòng lặp sự kiện 1 luồng duy nhất (SPEC 7.4/8.2): mỗi nhịp gọi 1 lần
     * poll(), bao quát stdin (CLI), kênh điều khiển tới Tracker, và mọi fd
     * kênh dữ liệu của upload/download; wake-pipe của luồng ghi đĩa cũng
     * được gộp vào qua download_collect_pollfds. */
    while (!g_stop) {
        struct pollfd pfds[8 + 2 * MAX_STREAMS * (SESSIONS_PER_SOURCE + 1) + 4];
        int n = 0;
        int cap = (int)(sizeof pfds / sizeof pfds[0]);

        /* Bỏ qua stdin khi đã EOF, để poll() không cứ báo sẵn sàng mãi trên nó. */
        int stdin_slot = -1;
        if (!ctx.stdin_eof) { pfds[n].fd = 0; pfds[n].events = POLLIN; stdin_slot = n; n++; }

        /* Chỉ poll kênh điều khiển khi đang có kết nối; link_want_pollout
         * cho biết có đang còn dữ liệu chờ gửi (cần POLLOUT) hay không. */
        int link_slot = -1;
        if (ctx.link.fd >= 0) {
            pfds[n].fd = ctx.link.fd;
            pfds[n].events = (short)(POLLIN | (link_want_pollout(&ctx.link) ? POLLOUT : 0));
            link_slot = n; n++;
        }

        upload_collect_pollfds(&ctx, pfds, &n, cap);
        download_collect_pollfds(&ctx, pfds, &n, cap);

        int timeout = PEER_TICK;
        int pr = poll(pfds, (nfds_t)n, timeout);
        long now = now_ms();
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        /* Đọc và tách dòng mọi input CLI mới; đọc được 0 byte hoặc lỗi
         * (stdin của peer đã đóng) chỉ đánh dấu EOF chứ không thoát ngay. */
        if (stdin_slot >= 0 && (pfds[stdin_slot].revents & (POLLIN | POLLHUP))) {
            char buf[65536];
            ssize_t r = read(0, buf, sizeof buf);
            if (r > 0) process_stdin_bytes(&ctx, buf, (size_t)r);
            else ctx.stdin_eof = 1;
        }

        /* Trạng thái sẵn sàng của kênh điều khiển: lỗi/đóng kết nối được
         * ưu tiên xử lý trước đọc/ghi bình thường, vì 1 khi 1 trong 2 cái
         * đó xảy ra thì link coi như không dùng được nữa. */
        if (link_slot >= 0) {
            short rev = pfds[link_slot].revents;
            if (rev & (POLLHUP | POLLERR)) link_on_error(&ctx, now);
            else {
                if (rev & POLLOUT) link_on_writable(&ctx, now);
                if (ctx.link.fd >= 0 && (rev & POLLIN)) link_on_readable(&ctx, now);
            }
        }

        /* Các fd còn lại là kênh dữ liệu (upload/download) hoặc wake-pipe
         * của writer; cả 2 module đều được đưa mọi sự kiện, mỗi module tự
         * bỏ qua fd không thuộc về mình. */
        for (int p = 0; p < n; p++) {
            if (p == stdin_slot || p == link_slot) continue;
            if (pfds[p].revents == 0) continue;
            upload_on_fd_event(&ctx, pfds[p].fd, pfds[p].revents, now);
            download_on_fd_event(&ctx, pfds[p].fd, pfds[p].revents, now);
        }

        /* Công việc định kỳ, độc lập với sự kiện poll(): gửi lại, hết
         * giờ, backoff reconnect. */
        link_run_timers(&ctx, now);
        upload_run_timers(&ctx, now);
        download_run_timers(&ctx, now);

        /* --exit-when-idle (dùng cho bộ test tự động): khi stdin đã đóng
         * và không còn lệnh nào chờ Tracker trả lời hay phiên truyền nào
         * đang chạy, thoát hẳn thay vì chờ vô thời hạn. */
        if (ctx.exit_when_idle && ctx.stdin_eof &&
            ctx.link.pending_count == 0 && !download_is_active(&ctx) &&
            upload_count_active(&ctx) == 0) {
            break;
        }
    }
    return 0;
}
