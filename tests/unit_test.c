/* tests/unit_test.c — unit tests for common/ (SPEC v2 section 10.1).
 * Prints "unit_test: <passed>/<total> passed" and exits 0 only if all pass.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../common/frame.h"
#include "../common/crc32.h"
#include "../common/sha256.h"
#include "../common/validate.h"
#include "../common/util.h"
#include "../common/protocol.h"

static int g_total = 0, g_passed = 0;

#define CHECK(cond) do { \
    g_total++; \
    if (cond) { g_passed++; } \
    else { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static void test_integers(void) {
    uint8_t b[8];
    put_u32(b, 0x01020304u);
    CHECK(b[0]==0x01 && b[1]==0x02 && b[2]==0x03 && b[3]==0x04);

    put_u16(b, 0xABCD); CHECK(get_u16(b) == 0xABCD);
    put_u32(b, 0xDEADBEEFu); CHECK(get_u32(b) == 0xDEADBEEFu);
    put_u64(b, 0x0102030405060708ull); CHECK(get_u64(b) == 0x0102030405060708ull);
}

static void test_header(void) {
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = MSG_JOIN;
    h.flags = FLAG_LAST_FRAME; h.rwnd = 0; h.transfer_id = 7; h.chunk_id = 9;
    h.length = 5; h.crc32 = 0xCBF43926u;
    uint8_t buf[HEADER_LEN];
    frame_header_encode(&h, buf);
    frame_header_t h2;
    frame_header_decode(buf, &h2);
    CHECK(h2.magic==h.magic && h2.version==h.version && h2.type==h.type &&
          h2.flags==h.flags && h2.rwnd==h.rwnd && h2.transfer_id==h.transfer_id &&
          h2.chunk_id==h.chunk_id && h2.length==h.length && h2.crc32==h.crc32);
    CHECK(frame_header_validate(&h2, 0) == 0);

    frame_header_t bad = h;
    bad.magic = 0x1234; CHECK(frame_header_validate(&bad, 0) == ERR_BAD_FRAME);
    bad = h; bad.version = 1; CHECK(frame_header_validate(&bad, 0) == ERR_BAD_VERSION);
    bad = h; bad.type = 0x7F; CHECK(frame_header_validate(&bad, 0) == ERR_UNKNOWN_TYPE);
    bad = h; bad.flags |= 0x04; CHECK(frame_header_validate(&bad, 0) == ERR_BAD_FRAME);
    bad = h; bad.length = MAX_PAYLOAD + 1; CHECK(frame_header_validate(&bad, 0) == ERR_BAD_FRAME);
    bad = h; bad.type = MSG_JOIN; bad.rwnd = 1; CHECK(frame_header_validate(&bad, 0) == ERR_BAD_FRAME);
}

static void test_str(void) {
    uint8_t buf[300];
    size_t off = 0;
    char payload255[255];
    memset(payload255, 'x', 255);
    CHECK(put_str(buf, sizeof buf, &off, payload255, 255) == 0);
    CHECK(off == 256);
    size_t roff = 0; const uint8_t *out; size_t outlen;
    CHECK(get_str(buf, off, &roff, &out, &outlen) == 0);
    CHECK(outlen == 255 && memcmp(out, payload255, 255) == 0);

    uint8_t truncated[1] = {5}; /* báo độ dài 5 nhưng không có dữ liệu theo sau */
    size_t t = 0;
    CHECK(get_str(truncated, 1, &t, &out, &outlen) == -1);
}

static void test_crc32(void) {
    CHECK(crc32_compute((const uint8_t*)"123456789", 9) == 0xCBF43926u);
    CHECK(crc32_compute(NULL, 0) == 0);
    uint32_t c = crc32_init();
    c = crc32_update(c, (const uint8_t*)"123456", 6);
    c = crc32_update(c, (const uint8_t*)"789", 3);
    CHECK(crc32_final(c) == 0xCBF43926u);
}

static void hexcmp_check(const uint8_t *digest, const char *expect_hex) {
    char hex[65];
    sha256_to_hex(digest, hex);
    CHECK(strcmp(hex, expect_hex) == 0);
}

static void test_sha256(void) {
    sha256_ctx_t ctx; uint8_t d[32];
    sha256_init(&ctx); sha256_final(&ctx, d);
    hexcmp_check(d, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    sha256_init(&ctx); sha256_update(&ctx, (const uint8_t*)"abc", 3); sha256_final(&ctx, d);
    hexcmp_check(d, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    /* một triệu ký tự 'a' */
    sha256_init(&ctx);
    uint8_t chunk[1000];
    memset(chunk, 'a', sizeof chunk);
    for (int i = 0; i < 1000; i++) sha256_update(&ctx, chunk, sizeof chunk);
    sha256_final(&ctx, d);
    hexcmp_check(d, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    /* chia dữ liệu ngẫu nhiên thành nhiều lần update so với một lần: kết quả phải giống nhau */
    uint8_t data[5000];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i * 2654435761u);
    sha256_ctx_t c1, c2; uint8_t d1[32], d2[32];
    sha256_init(&c1); sha256_update(&c1, data, sizeof data); sha256_final(&c1, d1);
    sha256_init(&c2);
    size_t pos = 0;
    while (pos < sizeof data) {
        size_t step = 1 + (pos % 37);
        if (step > sizeof data - pos) step = sizeof data - pos;
        sha256_update(&c2, data + pos, step);
        pos += step;
    }
    sha256_final(&c2, d2);
    CHECK(memcmp(d1, d2, 32) == 0);
}

static void test_validate(void) {
    CHECK(validate_filename("a.txt", 5));
    CHECK(validate_filename("report (1).pdf", strlen("report (1).pdf")));
    char n255[255]; memset(n255, 'a', 255);
    CHECK(validate_filename(n255, 255));
    CHECK(!validate_filename("", 0));
    CHECK(!validate_filename(".", 1));
    CHECK(!validate_filename("..", 2));
    CHECK(!validate_filename("a/b", 3));
    CHECK(!validate_filename("a\\b", 3));
    char n256[256]; memset(n256, 'a', 256);
    CHECK(!validate_filename(n256, 256));
    char withnul[3] = {'a', 0x00, 'b'};
    CHECK(!validate_filename(withnul, 3));
    char with1f[3] = {'a', 0x1F, 'b'};
    CHECK(!validate_filename(with1f, 3));

    CHECK(validate_username("huy_01", 6));
    CHECK(!validate_username("ab", 2));
    char u33[33]; memset(u33, 'a', 33);
    CHECK(!validate_username(u33, 33));
    CHECK(!validate_username("bad name", 8));
    CHECK(!validate_username("t\xe1\xbb\x87n", 5)); /* non-ascii "tên" */

    CHECK(!validate_filesize(0));
    CHECK(validate_filesize(1));
    CHECK(validate_filesize(2147483648ull));
    CHECK(!validate_filesize(2147483649ull));
}

static void test_recvbuf(void) {
    /* một frame bị chia nhỏ từng byte một */
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = MSG_PING;
    h.length = 0; h.crc32 = 0;
    uint8_t frame[HEADER_LEN];
    frame_header_encode(&h, frame);

    recv_buf_t rb; recvbuf_init(&rb);
    frame_header_t out; const uint8_t *payload; int err;
    int got = 0;
    for (int i = 0; i < HEADER_LEN; i++) {
        CHECK(recvbuf_append(&rb, frame + i, 1) == 0);
        int r = recvbuf_extract(&rb, &out, &payload, 0, now_ms(), &err);
        if (r == 1) { got = 1; CHECK(i == HEADER_LEN - 1); }
        else CHECK(r == 0);
    }
    CHECK(got == 1);
    CHECK(out.type == MSG_PING);

    /* hai frame trong một lần đọc */
    recv_buf_t rb2; recvbuf_init(&rb2);
    uint8_t two[HEADER_LEN*2];
    memcpy(two, frame, HEADER_LEN);
    memcpy(two + HEADER_LEN, frame, HEADER_LEN);
    CHECK(recvbuf_append(&rb2, two, sizeof two) == 0);
    int r1 = recvbuf_extract(&rb2, &out, &payload, 0, now_ms(), &err);
    CHECK(r1 == 1);
    int r2 = recvbuf_extract(&rb2, &out, &payload, 0, now_ms(), &err);
    CHECK(r2 == 1);
    int r3 = recvbuf_extract(&rb2, &out, &payload, 0, now_ms(), &err);
    CHECK(r3 == 0);

    /* một frame đầy đủ nối tiếp phần dữ liệu còn sót lại của frame trước */
    recv_buf_t rb3; recvbuf_init(&rb3);
    CHECK(recvbuf_append(&rb3, frame, HEADER_LEN - 3) == 0);
    int r4 = recvbuf_extract(&rb3, &out, &payload, 0, now_ms(), &err);
    CHECK(r4 == 0);
    CHECK(recvbuf_append(&rb3, frame + HEADER_LEN - 3, 3) == 0);
    CHECK(recvbuf_append(&rb3, frame, HEADER_LEN) == 0);
    int r5 = recvbuf_extract(&rb3, &out, &payload, 0, now_ms(), &err);
    CHECK(r5 == 1);
    int r6 = recvbuf_extract(&rb3, &out, &payload, 0, now_ms(), &err);
    CHECK(r6 == 1);
}

static void test_chunk_count(void) {
    CHECK(chunk_count_for_size(1) == 1);
    CHECK(chunk_count_for_size(16384) == 1);
    CHECK(chunk_count_for_size(16385) == 2);
    CHECK(chunk_count_for_size(20000000) == 1221);
    CHECK(chunk_count_for_size(20971520) == 1280);
}

static void test_gather_ranges(void) {
    /* N=1, đang chờ chunk 3, đã có chunk 5: thiếu 3,4 */
    uint8_t missing[16] = {0};
    missing[3] = 1; missing[4] = 1;
    chunk_range_t out[8];
    int n = gather_missing_ranges(missing, 3, 5, 1, out, 8);
    CHECK(n == 1 && out[0].first == 3 && out[0].last == 4);

    /* N=4, channel 1 đang chờ chunk 5, đã có chunk 13: thiếu 5,9 */
    uint8_t missing2[16] = {0};
    missing2[5] = 1; missing2[9] = 1;
    int n2 = gather_missing_ranges(missing2, 5, 13, 4, out, 8);
    CHECK(n2 == 1 && out[0].first == 5 && out[0].last == 9);

    /* hai chunk thiếu liên tiếp trên cùng một channel -> gộp thành một range */
    uint8_t missing3[20] = {0};
    missing3[2] = 1; missing3[6] = 1; /* bước nhảy 4: 2,6 là dãy liên tiếp */
    int n3 = gather_missing_ranges(missing3, 2, 10, 4, out, 8);
    CHECK(n3 == 1 && out[0].first == 2 && out[0].last == 6);
}

static void test_final_name(void) {
    char out[300];
    CHECK(make_candidate_name("a.pdf", 5, 0, out, sizeof out) == 0 && strcmp(out, "a.pdf") == 0);
    CHECK(make_candidate_name("a.pdf", 5, 1, out, sizeof out) == 0 && strcmp(out, "a (1).pdf") == 0);
    CHECK(make_candidate_name("a.pdf", 5, 2, out, sizeof out) == 0 && strcmp(out, "a (2).pdf") == 0);
    CHECK(make_candidate_name("x", 1, 1, out, sizeof out) == 0 && strcmp(out, "x (1)") == 0);
    CHECK(make_candidate_name(".bashrc", 7, 1, out, sizeof out) == 0 && strcmp(out, ".bashrc (1)") == 0);
}

int main(void) {
    test_integers();
    test_header();
    test_str();
    test_crc32();
    test_sha256();
    test_validate();
    test_recvbuf();
    test_chunk_count();
    test_gather_ranges();
    test_final_name();

    printf("unit_test: %d/%d passed\n", g_passed, g_total);
    return (g_passed == g_total && g_total >= 50) ? 0 : 1;
}
