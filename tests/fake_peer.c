/* tests/fake_peer.c — a scripted fake peer used to exercise the Tracker's
 * protocol handling (SPEC 10.2). Usage: fake_peer HOST PORT SCENARIO.
 * Prints "PASS <scenario>" or "FAIL <scenario> <reason>" and exits 0/1.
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
#include <arpa/inet.h>
#include <netdb.h>

static char g_scenario[128];

static void fail(const char *reason) {
    printf("FAIL %s %s\n", g_scenario, reason);
    exit(1);
}
static void pass(void) {
    printf("PASS %s\n", g_scenario);
    exit(0);
}

static int connect_to(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) fail("socket");
    struct sockaddr_in addr; memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        struct hostent *he = gethostbyname(host);
        if (!he) fail("resolve");
        memcpy(&addr.sin_addr, he->h_addr, sizeof addr.sin_addr);
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) fail("connect");
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

static void send_frame(int fd, uint8_t type, uint8_t flags, uint8_t rwnd,
                        uint32_t tid, uint32_t cid, const uint8_t *payload, size_t len) {
    uint8_t buf[HEADER_LEN + MAX_PAYLOAD];
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = type; h.flags = flags;
    h.rwnd = rwnd; h.transfer_id = tid; h.chunk_id = cid; h.length = (uint32_t)len;
    h.crc32 = len ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, buf);
    if (len) memcpy(buf + HEADER_LEN, payload, len);
    size_t total = HEADER_LEN + len;
    size_t off = 0;
    while (off < total) {
        ssize_t n = write(fd, buf + off, total - off);
        if (n < 0) { if (errno == EINTR) continue; fail("write"); }
        off += (size_t)n;
    }
}

static void send_raw(int fd, const uint8_t *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) { if (errno == EINTR) continue; fail("write-raw"); }
        off += (size_t)n;
    }
}

/* Reads exactly one frame within timeout_ms. Returns 1 on success, 0 on
 * timeout, -1 on EOF/error. */
static int recv_frame(int fd, int timeout_ms, frame_header_t *hdr,
                       uint8_t *payload, size_t *paylen) {
    uint8_t buf[HEADER_LEN];
    size_t got = 0;
    long deadline = now_ms() + timeout_ms;
    while (got < HEADER_LEN) {
        long remain = deadline - now_ms();
        if (remain <= 0) return 0;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)remain);
        if (pr == 0) return 0;
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        ssize_t n = read(fd, buf + got, HEADER_LEN - got);
        if (n == 0) return -1;
        if (n < 0) { if (errno == EAGAIN || errno == EINTR) continue; return -1; }
        got += (size_t)n;
    }
    frame_header_decode(buf, hdr);
    size_t need = hdr->length;
    got = 0;
    while (got < need) {
        long remain = deadline - now_ms();
        if (remain <= 0) return 0;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)remain);
        if (pr == 0) return 0;
        if (pr < 0) { if (errno == EINTR) continue; return -1; }
        ssize_t n = read(fd, payload + got, need - got);
        if (n == 0) return -1;
        if (n < 0) { if (errno == EAGAIN || errno == EINTR) continue; return -1; }
        got += (size_t)n;
    }
    if (paylen) *paylen = need;
    return 1;
}

/* Returns 1 if the connection appears closed within timeout_ms (read()
 * returns 0 or error), 0 if it is still open/no data after timeout. */
static int wait_closed(int fd, int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    uint8_t tmp[64];
    while (now_ms() < deadline) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 50);
        if (pr > 0) {
            ssize_t n = read(fd, tmp, sizeof tmp);
            if (n <= 0) return 1;
        }
    }
    return 0;
}

static void str_payload(uint8_t *buf, size_t cap, size_t *off, const char *s) {
    put_str(buf, cap, off, s, strlen(s));
}

static void expect_frame(int fd, int timeout_ms, uint8_t type, const char *what) {
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    int r = recv_frame(fd, timeout_ms, &h, pl, &pl_len);
    if (r != 1) fail(what);
    if (h.type != type) fail(what);
}

/* ---- scenarios ---- */

static void sc_join_ok(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "fake_one");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd, 2000, MSG_OK, "join_ok: expected OK");
    pass();
}

static void sc_join_bad_name(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "ab");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR BAD_USERNAME");
    size_t o = 0; uint16_t code = get_u16(pl); o = 2; (void)o;
    if (code != ERR_BAD_USERNAME) fail("wrong code");
    off = 0;
    str_payload(buf, sizeof buf, &off, "fake_two");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd, 2000, MSG_OK, "expected OK after retry");
    pass();
}

static void sc_join_dup(const char *host, int port) {
    int fd1 = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "dupname");
    send_frame(fd1, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd1, 2000, MSG_OK, "join1 OK");

    int fd2 = connect_to(host, port);
    off = 0; str_payload(buf, sizeof buf, &off, "dupname");
    send_frame(fd2, MSG_JOIN, 0, 0, 0, 0, buf, off);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd2, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    uint16_t code = get_u16(pl);
    if (code != ERR_NAME_TAKEN) fail("expected NAME_TAKEN");
    pass();
}

static void sc_join_twice(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "twicer");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd, 2000, MSG_OK, "first join");
    off = 0; str_payload(buf, sizeof buf, &off, "twicer2");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_ALREADY_JOINED) fail("expected ALREADY_JOINED");
    pass();
}

static void sc_cmd_before_join(const char *host, int port) {
    int fd = connect_to(host, port);
    send_frame(fd, MSG_LIST, 0, 0, 0, 0, NULL, 0);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_NOT_JOINED) fail("expected NOT_JOINED");
    if (wait_closed(fd, 300)) fail("connection should stay open");
    pass();
}

static void sc_bad_magic(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[HEADER_LEN] = {0};
    put_u16(buf, 0x1234);
    buf[2] = PROTO_VERSION; buf[3] = MSG_PING;
    send_raw(fd, buf, HEADER_LEN);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_BAD_FRAME) fail("expected BAD_FRAME");
    if (!wait_closed(fd, 2000)) fail("expected close within 2s");
    pass();
}

static void sc_bad_version(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[HEADER_LEN] = {0};
    put_u16(buf, MAGIC);
    buf[2] = 1; buf[3] = MSG_PING;
    send_raw(fd, buf, HEADER_LEN);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_BAD_VERSION) fail("expected BAD_VERSION");
    if (!wait_closed(fd, 2000)) fail("expected close");
    pass();
}

static void sc_unknown_type(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[HEADER_LEN] = {0};
    put_u16(buf, MAGIC);
    buf[2] = PROTO_VERSION; buf[3] = 0x7F;
    send_raw(fd, buf, HEADER_LEN);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_UNKNOWN_TYPE) fail("expected UNKNOWN_TYPE");
    if (!wait_closed(fd, 2000)) fail("expected close");
    pass();
}

static void sc_huge_length(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[HEADER_LEN] = {0};
    put_u16(buf, MAGIC);
    buf[2] = PROTO_VERSION; buf[3] = MSG_PING;
    put_u32(buf + 14, 0xFFFFFFFFu);
    send_raw(fd, buf, HEADER_LEN);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_BAD_FRAME) fail("expected BAD_FRAME");
    if (!wait_closed(fd, 2000)) fail("expected close");
    pass();
}

static void sc_bad_crc(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t payload[300]; size_t off = 0;
    str_payload(payload, sizeof payload, &off, "someone");
    uint8_t buf[HEADER_LEN]; frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = MSG_JOIN;
    h.length = (uint32_t)off; h.crc32 = 0xDEADBEEFu; /* cố tình sai */
    frame_header_encode(&h, buf);
    send_raw(fd, buf, HEADER_LEN);
    send_raw(fd, payload, off);
    frame_header_t rh; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &rh, pl, &pl_len) != 1 || rh.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_BAD_FRAME) fail("expected BAD_FRAME");
    if (!wait_closed(fd, 2000)) fail("expected close");
    pass();
}

/* Chỉ có ý nghĩa khi chạy với SLOW=1 (PARTIAL_FRAME_TIMEOUT=5000ms + biên độ). */
static void sc_partial_frame(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[10] = {0};
    put_u16(buf, MAGIC);
    send_raw(fd, buf, 10);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 6000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR within 6s");
    if (get_u16(pl) != ERR_BAD_FRAME) fail("expected BAD_FRAME");
    pass();
}

static void sc_slow_bytes(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "slowpoke");
    uint8_t frame[HEADER_LEN + 300]; frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = MSG_JOIN; h.length = (uint32_t)off;
    h.crc32 = off ? crc32_compute(buf, off) : 0;
    frame_header_encode(&h, frame);
    memcpy(frame + HEADER_LEN, buf, off);
    size_t total = HEADER_LEN + off;
    for (size_t i = 0; i < total; i++) {
        send_raw(fd, frame + i, 1);
        usleep(20 * 1000);
    }
    expect_frame(fd, 3000, MSG_OK, "expected OK despite slow bytes");
    pass();
}

static void sc_quit(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "quitter");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd, 2000, MSG_OK, "join");
    send_frame(fd, MSG_QUIT, 0, 0, 0, 0, NULL, 0);
    expect_frame(fd, 2000, MSG_OK, "quit ok");
    if (!wait_closed(fd, 2000)) fail("expected close after quit");
    pass();
}

static void sc_list_empty(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "lister_empty");
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd, 2000, MSG_OK, "join");
    send_frame(fd, MSG_LIST, 0, 0, 0, 0, NULL, 0);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_LIST_RESP) fail("expected LIST_RESP");
    if (!(h.flags & FLAG_LAST_FRAME)) fail("expected LAST_FRAME");
    if (get_u16(pl) != 0) fail("expected count 0");
    pass();
}

static void join_as(int fd, const char *user) {
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, user);
    send_frame(fd, MSG_JOIN, 0, 0, 0, 0, buf, off);
    expect_frame(fd, 2000, MSG_OK, "join");
}

static void send_share(int fd, const char *name, uint64_t size) {
    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, name);
    put_u64(buf + off, size); off += 8;
    send_frame(fd, MSG_SHARE, 0, 0, 0, 0, buf, off);
}

static uint16_t expect_err_code(int fd, int timeout_ms, const char *what) {
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, timeout_ms, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail(what);
    return get_u16(pl);
}

static void sc_share_errors(const char *host, int port) {
    int fd = connect_to(host, port);
    join_as(fd, "share_err_user");

    send_share(fd, "../x", 10);
    if (expect_err_code(fd, 2000, "../x") != ERR_BAD_FILENAME) fail("expected BAD_FILENAME for ../x");

    send_share(fd, "a/b", 10);
    if (expect_err_code(fd, 2000, "a/b") != ERR_BAD_FILENAME) fail("expected BAD_FILENAME for a/b");

    send_share(fd, "zerosize.txt", 0);
    if (expect_err_code(fd, 2000, "size0") != ERR_BAD_SIZE) fail("expected BAD_SIZE for 0");

    send_share(fd, "toobig.txt", 2147483649ull);
    if (expect_err_code(fd, 2000, "toobig") != ERR_BAD_SIZE) fail("expected BAD_SIZE for too big");

    send_share(fd, "ok.txt", 123);
    expect_frame(fd, 2000, MSG_OK, "first share of ok.txt");

    send_share(fd, "ok.txt", 123);
    if (expect_err_code(fd, 2000, "dup") != ERR_ALREADY_SHARED) fail("expected ALREADY_SHARED");

    pass();
}

static void sc_share_list2000(const char *host, int port) {
    int fd = connect_to(host, port);
    join_as(fd, "lister2000");
    char name[32];
    for (int i = 0; i < 2000; i++) {
        snprintf(name, sizeof name, "f%d.bin", i);
        send_share(fd, name, 1000 + (unsigned)i);
        expect_frame(fd, 2000, MSG_OK, "share");
    }
    send_frame(fd, MSG_LIST, 0, 0, 0, 0, NULL, 0);
    int frames = 0; int total = 0; int last_frame_seen = 0;
    for (;;) {
        frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
        if (recv_frame(fd, 3000, &h, pl, &pl_len) != 1 || h.type != MSG_LIST_RESP) fail("expected LIST_RESP");
        frames++;
        uint16_t count = get_u16(pl);
        total += count;
        if (h.flags & FLAG_LAST_FRAME) { last_frame_seen = 1; break; }
        if (frames > 1 && count == 0) fail("empty non-last frame");
    }
    if (!last_frame_seen) fail("never saw LAST_FRAME");
    if (total < 2000) fail("not all entries listed");
    if (frames < 10) fail("expected at least 10 frames");
    pass();
}

static void sc_search_case(const char *host, int port) {
    int fd = connect_to(host, port);
    join_as(fd, "search_case_user");
    send_share(fd, "Report.PDF", 555);
    expect_frame(fd, 2000, MSG_OK, "share");

    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "port");
    send_frame(fd, MSG_SEARCH, 0, 0, 0, 0, buf, off);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_LIST_RESP) fail("expected LIST_RESP");
    if (get_u16(pl) != 1) fail("expected 1 match for case-insensitive search");
    pass();
}

static void sc_get_errors(const char *host, int port) {
    int fd1 = connect_to(host, port);
    join_as(fd1, "get_err_self");
    send_share(fd1, "selfie.bin", 10);
    expect_frame(fd1, 2000, MSG_OK, "share");

    uint8_t buf[300]; size_t off = 0;
    str_payload(buf, sizeof buf, &off, "get_err_self");
    str_payload(buf, sizeof buf, &off, "selfie.bin");
    buf[off++] = 0;
    send_frame(fd1, MSG_GET, 0, 0, 0, 0, buf, off);
    if (expect_err_code(fd1, 2000, "self_get") != ERR_SELF_GET) fail("expected SELF_GET");

    int fd2 = connect_to(host, port);
    join_as(fd2, "get_err_offline_owner");

    off = 0;
    str_payload(buf, sizeof buf, &off, "get_err_offline_owner");
    str_payload(buf, sizeof buf, &off, "doesnotexist.bin");
    buf[off++] = 0;
    send_frame(fd1, MSG_GET, 0, 0, 0, 0, buf, off);
    if (expect_err_code(fd1, 2000, "not_found") != ERR_NOT_FOUND) fail("expected NOT_FOUND");

    send_share(fd2, "willgooffline.bin", 10);
    expect_frame(fd2, 2000, MSG_OK, "share2");
    close(fd2);
    usleep(300 * 1000); /* chờ để Tracker nhận ra kết nối đã mất */

    off = 0;
    str_payload(buf, sizeof buf, &off, "get_err_offline_owner");
    str_payload(buf, sizeof buf, &off, "willgooffline.bin");
    buf[off++] = 0;
    send_frame(fd1, MSG_GET, 0, 0, 0, 0, buf, off);
    if (expect_err_code(fd1, 2000, "owner_offline") != ERR_OWNER_OFFLINE) fail("expected OWNER_OFFLINE");

    pass();
}

static void sc_data_join_bad_token(const char *host, int port) {
    int fd = connect_to(host, port);
    uint8_t buf[5];
    buf[0] = 0; /* channel */
    put_u32(buf + 1, 0xDEADBEEFu); /* token: vô nghĩa, không có session nào như vậy */
    send_frame(fd, MSG_DATA_JOIN, 0, 0, 999999 /* transfer_id không tồn tại */, 0, buf, sizeof buf);
    frame_header_t h; uint8_t pl[MAX_PAYLOAD]; size_t pl_len;
    if (recv_frame(fd, 2000, &h, pl, &pl_len) != 1 || h.type != MSG_ERR) fail("expected ERR");
    if (get_u16(pl) != ERR_BAD_TOKEN) fail("expected BAD_TOKEN");
    if (!wait_closed(fd, 2000)) fail("expected close");
    pass();
}

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: %s HOST PORT SCENARIO\n", argv[0]);
        return 1;
    }
    const char *host = argv[1];
    int port = atoi(argv[2]);
    snprintf(g_scenario, sizeof g_scenario, "%s", argv[3]);

    if (strcmp(g_scenario, "join_ok") == 0) sc_join_ok(host, port);
    else if (strcmp(g_scenario, "join_bad_name") == 0) sc_join_bad_name(host, port);
    else if (strcmp(g_scenario, "join_dup") == 0) sc_join_dup(host, port);
    else if (strcmp(g_scenario, "join_twice") == 0) sc_join_twice(host, port);
    else if (strcmp(g_scenario, "cmd_before_join") == 0) sc_cmd_before_join(host, port);
    else if (strcmp(g_scenario, "bad_magic") == 0) sc_bad_magic(host, port);
    else if (strcmp(g_scenario, "bad_version") == 0) sc_bad_version(host, port);
    else if (strcmp(g_scenario, "unknown_type") == 0) sc_unknown_type(host, port);
    else if (strcmp(g_scenario, "huge_length") == 0) sc_huge_length(host, port);
    else if (strcmp(g_scenario, "bad_crc") == 0) sc_bad_crc(host, port);
    else if (strcmp(g_scenario, "partial_frame") == 0) sc_partial_frame(host, port);
    else if (strcmp(g_scenario, "slow_bytes") == 0) sc_slow_bytes(host, port);
    else if (strcmp(g_scenario, "quit") == 0) sc_quit(host, port);
    else if (strcmp(g_scenario, "list_empty") == 0) sc_list_empty(host, port);
    else if (strcmp(g_scenario, "share_errors") == 0) sc_share_errors(host, port);
    else if (strcmp(g_scenario, "share_list2000") == 0) sc_share_list2000(host, port);
    else if (strcmp(g_scenario, "search_case") == 0) sc_search_case(host, port);
    else if (strcmp(g_scenario, "get_errors") == 0) sc_get_errors(host, port);
    else if (strcmp(g_scenario, "data_join_bad_token") == 0) sc_data_join_bad_token(host, port);
    else fail("unknown scenario");
    return 1; /* không bao giờ tới đây: mọi hàm sc_* đều gọi pass()/fail() rồi exit() */
}
