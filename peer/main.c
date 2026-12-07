/* peer/main.c — argument parsing and the single main-thread poll() loop
 * over stdin, the Tracker control fd, every data-channel fd, and the
 * download session's writer wake-pipe (SPEC 7.4, 8.2).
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

/* Set by SIGINT/SIGTERM so the poll loop below exits cleanly instead of
 * dying mid-write; async-signal-safe since it only touches a sig_atomic_t. */
static volatile sig_atomic_t g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

/* Adapter passed to upload_collect_pollfds/download_collect_pollfds so those
 * modules can append their data-channel fds to main's single pollfd array
 * without knowing its layout or remaining capacity. */
typedef struct {
    struct pollfd *pfds;
    int *n;
    int cap;
} collector_t;

/* Callback matching the (fd, events)-adding signature expected by upload/
 * download collectors above; returns -1 instead of overflowing `pfds`. */
static int collector_add(void *user, int fd, short events) {
    collector_t *c = (collector_t *)user;
    if (*c->n >= c->cap) return -1;
    c->pfds[*c->n].fd = fd;
    c->pfds[*c->n].events = events;
    (*c->n)++;
    return 0;
}

/* Accumulates partial CLI command lines across read() calls on stdin (which
 * may deliver less than a full line at a time). */
static char g_linebuf[1 << 20];
static size_t g_linebuf_len = 0;

/* Splits a chunk of raw stdin bytes into complete lines and dispatches each
 * one to cli_handle_line, stripping a trailing '\r' for CRLF input. Bytes
 * past the buffer capacity are silently dropped rather than overflowing. */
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
    fault_opts_t fault; fault_init(&fault);

    /* Minimal hand-rolled argv parser: recognized flags consume their
     * value argument (if any); anything fault_parse_arg doesn't recognize
     * either falls into a known flag above or triggers the usage message. */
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
        else if (fault_parse_arg(&fault, argv[i])) { /* consumed */ }
        else {
            fprintf(stderr, "usage: %s --tracker HOST:PORT --user NAME [--dl DIR] [--streams N] [--exit-when-idle]\n", argv[0]);
            return 1;
        }
    }
    if (!tracker_arg || !user_arg) {
        fprintf(stderr, "--tracker and --user are required\n");
        return 1;
    }
    /* Test-only override (SPEC 8.3): forces a fixed send window regardless
     * of the peer-reported rwnd, independent of the --fault-* CLI flags. */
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

    if (link_initial_connect(&ctx) != 0) {
        fprintf(stderr, "could not connect/join tracker at %s\n", tracker_arg);
        return 1;
    }
    printf("READY user=%s\n", user_arg);

    /* Single-threaded event loop (SPEC 7.4/8.2): one poll() call per tick
     * covering stdin (CLI), the tracker control link, and every upload/
     * download data-channel fd; the writer thread's wake-pipe is folded in
     * via download_collect_pollfds. */
    while (!g_stop) {
        struct pollfd pfds[8 + 2 * MAX_STREAMS * (SESSIONS_PER_SOURCE + 1) + 4];
        int n = 0;
        collector_t col = { pfds, &n, (int)(sizeof pfds / sizeof pfds[0]) };

        /* stdin is omitted once at EOF so poll() doesn't keep firing on it. */
        int stdin_slot = -1;
        if (!ctx.stdin_eof) { pfds[n].fd = 0; pfds[n].events = POLLIN; stdin_slot = n; n++; }

        /* Control link only polled while connected; link_want_pollout tells
         * us whether there's queued outbound data waiting for writability. */
        int link_slot = -1;
        if (ctx.link.fd >= 0) {
            pfds[n].fd = ctx.link.fd;
            pfds[n].events = (short)(POLLIN | (link_want_pollout(&ctx.link) ? POLLOUT : 0));
            link_slot = n; n++;
        }

        upload_collect_pollfds(&ctx, collector_add, &col);
        download_collect_pollfds(&ctx, collector_add, &col);

        int timeout = PEER_TICK;
        int pr = poll(pfds, (nfds_t)n, timeout);
        long now = now_ms();
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        /* Read and line-split any new CLI input; a 0-byte/negative read
         * (peer stdin closed) just marks EOF rather than exiting right away. */
        if (stdin_slot >= 0 && (pfds[stdin_slot].revents & (POLLIN | POLLHUP))) {
            char buf[65536];
            ssize_t r = read(0, buf, sizeof buf);
            if (r > 0) process_stdin_bytes(&ctx, buf, (size_t)r);
            else ctx.stdin_eof = 1;
        }

        /* Control-link readiness: errors/hangup take priority over normal
         * read/write handling since the link is unusable once either fires. */
        if (link_slot >= 0) {
            short rev = pfds[link_slot].revents;
            if (rev & (POLLHUP | POLLERR)) link_on_error(&ctx, now);
            else {
                if (rev & POLLOUT) link_on_writable(&ctx, now);
                if (ctx.link.fd >= 0 && (rev & POLLIN)) link_on_readable(&ctx, now);
            }
        }

        /* Remaining fds are data channels (upload/download) or the writer
         * wake-pipe; both modules are offered every event and each ignores
         * fds it doesn't own. */
        for (int p = 0; p < n; p++) {
            if (p == stdin_slot || p == link_slot) continue;
            if (pfds[p].revents == 0) continue;
            upload_on_fd_event(&ctx, pfds[p].fd, pfds[p].revents, now);
            download_on_fd_event(&ctx, pfds[p].fd, pfds[p].revents, now);
        }

        /* Periodic work independent of poll() events: retries, timeouts,
         * reconnect backoff. */
        link_run_timers(&ctx, now);
        upload_run_timers(&ctx, now);
        download_run_timers(&ctx, now);

        /* --exit-when-idle (used by test harnesses): once stdin is closed
         * and there's no pending tracker command or active transfer left,
         * terminate instead of idling forever. */
        if (ctx.exit_when_idle && ctx.stdin_eof &&
            ctx.link.pending_count == 0 && !download_is_active(&ctx) &&
            upload_count_active(&ctx) == 0) {
            break;
        }
    }
    return 0;
}
