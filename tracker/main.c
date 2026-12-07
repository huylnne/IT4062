/* tracker/main.c — argument parsing, signal handling, and the single-
 * threaded poll() main loop (SPEC 7.1). Tracker uses no pthread and no
 * mutex; everything here runs in one thread.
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

/* SIGINT/SIGTERM handler: only sets a flag (async-signal-safe) so the main
 * poll() loop can exit cleanly on its next iteration instead of tearing down
 * state from inside a signal handler. */
static void on_signal(int sig) { (void)sig; g_stop = 1; }

/* Creates, binds, and listens on a TCP socket for `port`, sets SO_REUSEADDR
 * (so a quick restart isn't blocked by TIME_WAIT) and non-blocking mode.
 * Returns 0 and writes the fd to *out_fd on success, -1 on any failure
 * (socket/bind/listen all close the fd before returning). */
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

/* Reads as many bytes as available (up to READ_BURST reads) from fd into
 * conn's receive buffer and dispatches every complete frame found. */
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
            /* still enqueue the ERR even though begin_close already marks
             * the conn for close, replicating the splitter-detected errors
             * (magic/version/type/length/partial timeout). */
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
        /* CRC32 check (SPEC 3.3): every frame the Tracker processes itself
         * (control commands and DATA_JOIN) is checked; relayed data frames
         * (CHUNK/ACK/NACK/REQ_RANGE/DONE on an already-matched DATA conn)
         * are forwarded byte-for-byte without recomputing CRC. */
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

/* Reads as many bytes as available (up to READ_BURST reads) from fd into
 * conn's receive buffer and dispatches every complete frame found. Frames
 * are drained after every individual read(), not only once at the end:
 * a data connection can carry many back-to-back full-size CHUNK frames,
 * and RECV_BUF only holds a handful of them, so waiting until the whole
 * burst finished before extracting would overflow the buffer. */
static void service_readable(tracker_ctx_t *ctx, int idx, int is_data, long now) {
    for (int burst = 0; burst < READ_BURST; burst++) {
        conn_t *c = &ctx->conns.conns[idx];
        ssize_t n = recvbuf_read_fd(&c->rb, c->fd);
        if (n > 0) {
            /* appended in place by recvbuf_read_fd */
        } else if (n == 0) {
            tracker_begin_close(ctx, idx, now);
            return;
        } else if (n == -2) {
            /* buffer already full with no complete frame extractable: a
             * conforming peer never causes this (RECV_BUF fits one max
             * frame), so treat it as a protocol violation. */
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

/* Called when poll() reports POLLOUT for idx: attempts to drain as much of
 * the conn's queued send buffer as the socket will currently accept. A
 * send() error other than EAGAIN/EWOULDBLOCK/EINTR means the peer is gone,
 * so the conn is scheduled for close. */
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

int main(int argc, char **argv) {
    int port = 9000;
    int max_conn = MAX_CONN;

    /* Minimal manual argv parsing: --port and --max-conn, both optional. */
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

        /* Build the pollfd array for this iteration from the live conn
         * table. conn_for_pfd maps a pfds[] slot back to its conn index so
         * the event-processing loop below can find the conn_t again.
         * Per-conn event mask: POLLIN only if not paused (backpressure) and
         * not already pending_close (except to drain trailing bytes), and
         * POLLOUT only if there is queued data to send. */
        int limit = max_conn < MAX_CONN ? max_conn : MAX_CONN;
        int conn_for_pfd[MAX_CONN + 1];
        conn_for_pfd[0] = -1;
        for (int i = 0; i < limit; i++) {
            conn_t *c = &ctx.conns.conns[i];
            if (!c->in_use) continue;
            short events = 0;
            if (!c->paused && !c->pending_close) events |= POLLIN;
            if (c->pending_close) events |= POLLIN; /* drain any trailing bytes harmlessly */
            if (bq_size(&c->sendq) > 0) events |= POLLOUT;
            if (events == 0) events = POLLIN; /* always watch for errors/HUP */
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
            /* Drain every pending connection in the accept backlog this
             * iteration (not just one), stopping once accept() would block. */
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

        /* Two passes: CONTROL/NEW conns before DATA conns. This matters
         * when a session finishes right as the downloader closes its data
         * channels (SPEC 7.6 step 4): its final OK/ERR arrives on the
         * control channel at essentially the same moment as the data
         * channels' EOF. Processing control events first lets the session
         * be closed via the normal OK/ERR path before the data-channel
         * closures are seen, so they are harmlessly ignored (session no
         * longer in_use) instead of being mistaken for CHANNEL_LOST. */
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

    /* Shutdown: close every live socket and the listener before exiting. */
    for (int i = 0; i < max_conn; i++) {
        if (ctx.conns.conns[i].in_use) close(ctx.conns.conns[i].fd);
    }
    close(listen_fd);
    return 0;
}
