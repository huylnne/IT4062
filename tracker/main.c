/* tracker/main.c — phân tích tham số dòng lệnh, xử lý tín hiệu, và vòng
 * lặp chính dùng poll() 1 luồng duy nhất (SPEC 7.1). Tracker không dùng
 * pthread, không dùng mutex; mọi thứ ở đây chạy trên 1 luồng duy nhất.
 */
#include "handlers.h"
#include "util.h"
#include "crc32.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <arpa/inet.h>

static volatile sig_atomic_t g_stop = 0;

/* Bộ xử lý SIGINT/SIGTERM: chỉ đặt 1 cờ (an toàn trong signal handler) để
 * vòng lặp poll() chính tự thoát sạch ở lượt lặp kế tiếp, thay vì dọn dẹp
 * trạng thái ngay từ trong signal handler (không an toàn). */
static void on_signal(int sig) { (void)sig; g_stop = 1; }

/* Tạo, bind, và listen 1 socket TCP ở cổng `port`, bật SO_REUSEADDR (để
 * khởi động lại nhanh không bị chặn bởi TIME_WAIT) và chế độ non-blocking.
 * Trả 0 và ghi fd vào *out_fd nếu thành công, -1 nếu có lỗi bất kỳ
 * (socket/bind/listen đều tự đóng fd trước khi trả về lỗi). */
static int make_listen_socket(int port, int *out_fd) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0) { close(fd); return -1; }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) { close(fd); return -1; }
    if (listen(fd, 128) < 0) { close(fd); return -1; }
    if (set_nonblocking(fd) != 0) { close(fd); return -1; }
    *out_fd = fd;
    return 0;
}

/* Đọc được bao nhiêu byte có sẵn từ fd (tối đa READ_BURST lần đọc) vào
 * buffer nhận của conn, và phân phối mọi frame hoàn chỉnh tìm được. */
static void drain_frames(tracker_ctx_t *ctx, int idx, int is_data, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    for (;;) {
        if (!c->in_use || c->pending_close) return;
        frame_header_t hdr; const uint8_t *payload; int err = 0;
        int want_data_restriction = is_data || c->kind == CONN_DATA;
        int r = recvbuf_extract(&c->rb, &hdr, &payload, want_data_restriction, now, &err);
        if (r == 0) break;
        if (r < 0) {
            tracker_begin_close(ctx, idx, now);
            /* vẫn đưa ERR vào hàng đợi dù begin_close đã đánh dấu đóng conn
             * rồi, để phản ánh đúng các lỗi mà bộ tách frame phát hiện
             * (magic/version/type/length sai, hoặc hết giờ frame gửi dở). */
            {
                uint8_t ebuf[2+1+32];
                size_t off = 0; put_u16(ebuf, (uint16_t)err); off = 2;
                const char *m = err_code_name(err);
                size_t mlen = strlen(m);
                put_str(ebuf, sizeof ebuf, &off, m, mlen);
                conn_enqueue_frame(c, MSG_ERR, 0, 0, 0, 0, ebuf, off);
            }
            return;
        }
        /* Kiểm tra CRC32 (SPEC 3.3): mọi frame mà Tracker tự xử lý (lệnh
         * điều khiển và DATA_JOIN) đều được kiểm tra; các frame dữ liệu
         * được relay (CHUNK/ACK/NACK/REQ_RANGE/DONE trên 1 conn DATA đã
         * ghép cặp) chỉ chuyển tiếp nguyên byte, không tính lại CRC. */
        int is_relay_frame = (c->kind == CONN_DATA && hdr.type != MSG_DATA_JOIN);
        if (!is_relay_frame) {
            uint32_t actual = hdr.length ? crc32_compute(payload, hdr.length) : 0;
            if (actual != hdr.crc32) {
                uint8_t ebuf[2+1+16];
                size_t off = 0; put_u16(ebuf, ERR_BAD_FRAME); off = 2;
                put_str(ebuf, sizeof ebuf, &off, "bad crc32", 9);
                conn_enqueue_frame(c, MSG_ERR, 0, 0, 0, 0, ebuf, off);
                tracker_begin_close(ctx, idx, now);
                return;
            }
        }

        if (c->kind == CONN_NEW || c->kind == CONN_CONTROL) {
            if (hdr.type == MSG_DATA_JOIN) handle_data_frame(ctx, idx, &hdr, payload, now);
            else handle_control_frame(ctx, idx, &hdr, payload, now);
        } else {
            handle_data_frame(ctx, idx, &hdr, payload, now);
        }
    }
}

/* Đọc được bao nhiêu byte có sẵn từ fd (tối đa READ_BURST lần đọc) vào
 * buffer nhận của conn, và phân phối mọi frame hoàn chỉnh tìm được. Frame
 * được "rút" ra sau MỖI lần read() riêng lẻ, không phải chỉ 1 lần ở cuối:
 * 1 kết nối dữ liệu có thể mang rất nhiều frame CHUNK cỡ lớn liên tiếp
 * nhau, mà RECV_BUF chỉ chứa được vài frame, nên nếu đợi đọc hết cả đợt
 * (burst) rồi mới rút frame thì buffer sẽ bị tràn. */
static void service_readable(tracker_ctx_t *ctx, int idx, int is_data, long now) {
    for (int burst = 0; burst < READ_BURST; burst++) {
        conn_t *c = &ctx->conns.conns[idx];
        ssize_t n = recvbuf_read_fd(&c->rb, c->fd);
        if (n > 0) {
            /* đã được recvbuf_read_fd tự nối thêm vào buffer */
        } else if (n == 0) {
            tracker_begin_close(ctx, idx, now);
            return;
        } else if (n == -2) {
            /* buffer đã đầy mà vẫn không rút được 1 frame hoàn chỉnh nào:
             * 1 peer tuân thủ đúng giao thức không bao giờ gây ra tình
             * huống này (RECV_BUF đủ chỗ cho 1 frame lớn nhất), nên coi đây
             * là vi phạm giao thức. */
            tracker_begin_close(ctx, idx, now);
            return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) { burst--; continue; }
            tracker_begin_close(ctx, idx, now);
            return;
        }
        drain_frames(ctx, idx, is_data, now);
        if (!ctx->conns.conns[idx].in_use || ctx->conns.conns[idx].pending_close) return;
    }
}

/* Được gọi khi poll() báo POLLOUT cho idx: cố gắng gửi đi càng nhiều càng
 * tốt phần dữ liệu đang chờ trong hàng đợi gửi của conn, tới mức socket
 * còn chấp nhận được ngay lúc này. Lỗi send() khác EAGAIN/EWOULDBLOCK/
 * EINTR nghĩa là phía bên kia đã biến mất, nên conn được lên lịch đóng. */
static void service_writable(tracker_ctx_t *ctx, int idx) {
    conn_t *c = &ctx->conns.conns[idx];
    const uint8_t *data = bq_data(&c->sendq);
    if (!data) return;
    size_t len = bq_size(&c->sendq);
    ssize_t n = send(c->fd, data, len, MSG_NOSIGNAL);
    if (n > 0) {
        bq_consume(&c->sendq, (size_t)n);
    } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        tracker_begin_close(ctx, idx, now_ms());
    }
}

/* Điểm vào chương trình Tracker: parse tham số, mở socket lắng nghe, rồi
 * chạy vòng lặp poll() chính cho tới khi nhận SIGINT/SIGTERM. Mỗi lượt
 * lặp: dựng mảng pollfd -> poll() -> accept() kết nối mới -> xử lý sự
 * kiện đọc/ghi trên từng conn (2 lượt, control trước data) -> chạy các
 * timer định kỳ (tracker_run_timers) -> dọn các conn đã pending_close. */
int main(int argc, char **argv) {
    int port = 9000;
    int max_conn = MAX_CONN;

    /* Tự phân tích argv tối giản: --port và --max-conn, cả 2 đều không bắt buộc. */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--max-conn") == 0 && i + 1 < argc) {
            max_conn = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: %s [--port P] [--max-conn N]\n", argv[0]);
            return 1;
        }
    }
    if (max_conn <= 0 || max_conn > MAX_CONN) {
        fprintf(stderr, "--max-conn must be between 1 and %d\n", MAX_CONN);
        return 1;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    static tracker_ctx_t ctx;
    tracker_ctx_init(&ctx, max_conn);

    int listen_fd;
    if (make_listen_socket(port, &listen_fd) != 0) {
        fprintf(stderr, "failed to listen on port %d: %s\n", port, strerror(errno));
        return 1;
    }
    ctx.conns.listen_fd = listen_fd;

    printf("TRACKER_READY port=%d\n", port);

    struct pollfd pfds[MAX_CONN + 1];

    while (!g_stop) {
        long now = now_ms();
        int nfds = 0;
        pfds[nfds].fd = listen_fd;
        pfds[nfds].events = POLLIN;
        nfds++;

        /* Dựng mảng pollfd cho lượt lặp này từ bảng kết nối đang sống.
         * conn_for_pfd ánh xạ ngược từ 1 slot trong pfds[] về chỉ số conn
         * tương ứng, để vòng lặp xử lý sự kiện bên dưới tìm lại được
         * conn_t. Cờ sự kiện cho mỗi conn: chỉ bật POLLIN nếu không bị
         * paused (backpressure) và chưa pending_close (trừ trường hợp cần
         * đọc nốt vài byte còn sót), và chỉ bật POLLOUT nếu còn dữ liệu
         * trong hàng đợi gửi. */
        int limit = max_conn < MAX_CONN ? max_conn : MAX_CONN;
        int conn_for_pfd[MAX_CONN + 1];
        conn_for_pfd[0] = -1;
        for (int i = 0; i < limit; i++) {
            conn_t *c = &ctx.conns.conns[i];
            if (!c->in_use) continue;
            short events = 0;
            if (!c->paused && !c->pending_close) events |= POLLIN;
            if (c->pending_close) events |= POLLIN; /* đọc nốt byte còn sót, vô hại */
            if (bq_size(&c->sendq) > 0) events |= POLLOUT;
            if (events == 0) events = POLLIN; /* luôn theo dõi để bắt lỗi/HUP */
            pfds[nfds].fd = c->fd;
            pfds[nfds].events = events;
            conn_for_pfd[nfds] = i;
            nfds++;
        }

        int pr = poll(pfds, (nfds_t)nfds, POLL_TIMEOUT);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        now = now_ms();

        if (pfds[0].revents & POLLIN) {
            /* Nhận hết mọi kết nối đang chờ trong accept backlog ở lượt
             * lặp này (không chỉ 1 cái), dừng lại khi accept() sẽ chặn. */
            for (;;) {
                struct sockaddr_in cliaddr; socklen_t clilen = sizeof cliaddr;
                int fd = accept(listen_fd, (struct sockaddr *)&cliaddr, &clilen);
                if (fd < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    break;
                }
                set_nonblocking(fd);
                int one = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                int idx = conn_alloc(&ctx.conns, fd);
                if (idx < 0) {
                    close(fd);
                    continue;
                }
                ctx.conns.conns[idx].last_recv_ms = now;
            }
        }

        /* Chia 2 lượt: xử lý conn CONTROL/NEW trước, conn DATA sau. Điều
         * này quan trọng khi 1 phiên vừa kết thúc đúng lúc người tải đóng
         * các kênh dữ liệu của nó (SPEC 7.6 bước 4): OK/ERR cuối cùng tới
         * trên kênh điều khiển gần như cùng lúc với EOF của các kênh dữ
         * liệu. Xử lý sự kiện điều khiển trước cho phép phiên được đóng
         * theo đúng đường OK/ERR bình thường trước khi thấy các kênh dữ
         * liệu đóng, nên các đóng đó được bỏ qua vô hại (phiên đã not
         * in_use) thay vì bị hiểu nhầm thành CHANNEL_LOST. */
        for (int pass = 0; pass < 2; pass++) {
        for (int p = 1; p < nfds; p++) {
            int idx = conn_for_pfd[p];
            conn_t *c = &ctx.conns.conns[idx];
            if (!c->in_use) continue;
            int is_data_pass = (c->kind == CONN_DATA);
            if ((pass == 0 && is_data_pass) || (pass == 1 && !is_data_pass)) continue;
            if (pfds[p].revents & (POLLHUP | POLLERR)) {
                tracker_begin_close(&ctx, idx, now);
                continue;
            }
            if (pfds[p].revents & POLLOUT) service_writable(&ctx, idx);
            if (!c->in_use) continue;
            if (pfds[p].revents & POLLIN) {
                service_readable(&ctx, idx, c->kind == CONN_DATA, now);
            }
        }
        }

        tracker_run_timers(&ctx, now);

        for (int i = 0; i < limit; i++) {
            conn_t *c = &ctx.conns.conns[i];
            if (c->in_use && c->pending_close) {
                if (bq_size(&c->sendq) == 0 || now >= c->pending_close_deadline_ms) {
                    tracker_finalize_close(&ctx, i, now);
                }
            }
        }
    }

    /* Tắt chương trình: đóng mọi socket còn sống và socket lắng nghe trước
     * khi thoát. */
    for (int i = 0; i < max_conn; i++) {
        if (ctx.conns.conns[i].in_use) close(ctx.conns.conns[i].fd);
    }
    close(listen_fd);
    return 0;
}
