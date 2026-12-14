/* tests/fake_tracker.c — a scripted fake Tracker used to exercise Peer's
 * reconnect/resilience behavior (SPEC 10.2). Usage: fake_tracker PORT SCENARIO.
 * This test double is driven entirely by e2e shell scripts, which observe
 * Peer's stdout; fake_tracker itself just plays the scripted server role
 * and exits 0 when its own part of the scenario is done (or when killed).
 *
 * STATUS (see NOTES.md): "silent", "drop_conn", "name_taken" and
 * "bad_get_ok" are implemented; "resync" and "retry_exhaust" are NOT
 * (see NOTES.md).
 */
#include "frame.h"
#include "crc32.h"
#include "util.h"
#include "protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

static int listen_on(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); exit(1); }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr; memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET; addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) { perror("bind"); exit(1); }
    if (listen(fd, 16) != 0) { perror("listen"); exit(1); }
    return fd;
}

static int accept_one(int lfd) {
    struct sockaddr_in a; socklen_t al = sizeof a;
    int fd = accept(lfd, (struct sockaddr *)&a, &al);
    if (fd < 0) { perror("accept"); exit(1); }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

static int recv_frame(int fd, int timeout_ms, frame_header_t *hdr, uint8_t *payload) {
    uint8_t buf[HEADER_LEN]; size_t got = 0;
    long deadline = now_ms() + timeout_ms;
    while (got < HEADER_LEN) {
        long remain = deadline - now_ms();
        if (remain <= 0) return 0;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)remain);
        if (pr == 0) return 0;
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        ssize_t n = read(fd, buf + got, HEADER_LEN - got);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    frame_header_decode(buf, hdr);
    got = 0;
    while (got < hdr->length) {
        long remain = deadline - now_ms();
        if (remain <= 0) return 0;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)remain);
        if (pr == 0) return 0;
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        ssize_t n = read(fd, payload + got, hdr->length - got);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 1;
}

static void send_frame(int fd, uint8_t type, uint8_t flags, uint32_t tid,
                        const uint8_t *payload, size_t len) {
    uint8_t buf[HEADER_LEN + MAX_PAYLOAD];
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = type; h.flags = flags;
    h.transfer_id = tid; h.length = (uint32_t)len;
    h.crc32 = len ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, buf);
    if (len) memcpy(buf + HEADER_LEN, payload, len);
    size_t total = HEADER_LEN + len, off = 0;
    while (off < total) {
        ssize_t n = write(fd, buf + off, total - off);
        if (n < 0) { if (errno == EINTR) continue; return; }
        off += (size_t)n;
    }
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: %s PORT SCENARIO\n", argv[0]); return 1; }
    int port = atoi(argv[1]);
    const char *scenario = argv[2];
    int lfd = listen_on(port);
    printf("FAKE_TRACKER_READY port=%d\n", port);
    fflush(stdout);

    if (strcmp(scenario, "silent") == 0) {
        int fd = accept_one(lfd);
        frame_header_t h; uint8_t pl[MAX_PAYLOAD];
        if (recv_frame(fd, 5000, &h, pl) == 1 && h.type == MSG_JOIN) {
            send_frame(fd, MSG_OK, 0, 0, NULL, 0);
        }
        /* sau đó im lặng mãi mãi (không trả lời cả PING) */
        pause();
    } else if (strcmp(scenario, "drop_conn") == 0) {
        int fd = accept_one(lfd);
        frame_header_t h; uint8_t pl[MAX_PAYLOAD];
        if (recv_frame(fd, 5000, &h, pl) == 1 && h.type == MSG_JOIN) {
            send_frame(fd, MSG_OK, 0, 0, NULL, 0);
        }
        close(fd);
        return 0;
    } else if (strcmp(scenario, "name_taken") == 0) {
        for (int attempt = 0; attempt < 3; attempt++) {
            int fd = accept_one(lfd);
            frame_header_t h; uint8_t pl[MAX_PAYLOAD];
            if (recv_frame(fd, 10000, &h, pl) == 1 && h.type == MSG_JOIN) {
                if (attempt < 2) {
                    uint8_t buf[2 + 1]; put_u16(buf, ERR_NAME_TAKEN); buf[2] = 0;
                    send_frame(fd, MSG_ERR, 0, 0, buf, 3);
                } else {
                    send_frame(fd, MSG_OK, 0, 0, NULL, 0);
                    pause(); /* giữ tiến trình sống; script e2e chỉ cần thấy RECONNECTED */
                }
            }
            close(fd);
        }
        return 0;
    } else if (strcmp(scenario, "bad_get_ok") == 0) {
        int fd = accept_one(lfd);
        frame_header_t h; uint8_t pl[MAX_PAYLOAD];
        if (recv_frame(fd, 5000, &h, pl) != 1 || h.type != MSG_JOIN) return 1;
        send_frame(fd, MSG_OK, 0, 0, NULL, 0);
        if (recv_frame(fd, 5000, &h, pl) != 1 || h.type != MSG_GET) return 1;
        uint8_t buf[8 + 4 + 1 + 4];
        put_u64(buf, 0); /* kích thước không hợp lệ: khiến peer trả về BAD_FRAME */
        put_u32(buf + 8, 0);
        buf[12] = 1;
        put_u32(buf + 13, 0x12345678u);
        send_frame(fd, MSG_GET_OK, 0, 1, buf, sizeof buf);
        /* Peer sẽ trả lời ERR trên tid 1; không quan tâm nội dung cụ thể. */
        recv_frame(fd, 3000, &h, pl);
        close(fd);
        return 0;
    } else {
        fprintf(stderr, "fake_tracker: scenario '%s' not implemented (see NOTES.md)\n", scenario);
        return 1;
    }
    return 0;
}
