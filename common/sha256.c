/* common/sha256.c — cài đặt SHA-256 chuẩn theo FIPS 180-4. */
#include "sha256.h"
#include <string.h>
#include <stdio.h>

static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

/* Xoay phải 1 word 32-bit đi n bit; đây là phép toán bit duy nhất mà hàm
 * vòng lặp SHA-256 và phần mở rộng lịch trình message được xây từ đó. */
static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

/* Nén 1 khối message 64 byte vào ctx->state, theo đúng FIPS 180-4 mục
 * 6.2.2. Được gọi 1 lần cho mỗi khối đầy đủ mà sha256_update gom đủ, và gọi
 * thêm 1 lần nữa (với khối cuối đã đệm) từ sha256_final. */
static void sha256_block(sha256_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    /* w[0..15]: chính là khối dữ liệu, đọc thành 16 word 32-bit big-endian. */
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
    }
    /* w[16..63]: mở rộng lịch trình message — mỗi word mới trộn trực tiếp 2
     * word trước đó và 2 word khác qua các hàm sigma, để cuối cùng mọi bit
     * đầu vào đều ảnh hưởng tới mọi word đầu ra. */
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    /* Các biến làm việc, khởi tạo từ trạng thái hash đang tích luỹ. */
    uint32_t a=ctx->state[0],b=ctx->state[1],c=ctx->state[2],d=ctx->state[3];
    uint32_t e=ctx->state[4],f=ctx->state[5],g=ctx->state[6],h=ctx->state[7];
    /* 64 vòng nén: Ch/Maj là các hàm bit "chọn"/"đa số", K[i] là hằng số
     * vòng cố định (căn bậc 3 của 64 số nguyên tố đầu tiên) — cả 2 đều do
     * chuẩn quy định, để tránh mọi điểm yếu cấu trúc đơn giản trong quá
     * trình trộn dữ liệu. */
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    /* Cộng dồn ngược (feed-forward): cộng kết quả khối này vào trạng thái
     * đang chạy (không ghi đè) — đây chính là cách các khối được nối với
     * nhau một cách an toàn. */
    ctx->state[0]+=a; ctx->state[1]+=b; ctx->state[2]+=c; ctx->state[3]+=d;
    ctx->state[4]+=e; ctx->state[5]+=f; ctx->state[6]+=g; ctx->state[7]+=h;
}

/* Đưa ctx về các giá trị hash khởi tạo cố định theo FIPS 180-4 (phần thập
 * phân của căn bậc 2 của 8 số nguyên tố đầu tiên) và coi như chưa có dữ
 * liệu nào vào. */
void sha256_init(sha256_ctx_t *ctx) {
    ctx->state[0]=0x6a09e667; ctx->state[1]=0xbb67ae85;
    ctx->state[2]=0x3c6ef372; ctx->state[3]=0xa54ff53a;
    ctx->state[4]=0x510e527f; ctx->state[5]=0x9b05688c;
    ctx->state[6]=0x1f83d9ab; ctx->state[7]=0x5be0cd19;
    ctx->total_len = 0;
    ctx->buf_len = 0;
}

/* Đưa thêm len byte dữ liệu mới vào hash, giữ lại phần dư chưa đủ 1 khối 64
 * byte (ctx->buf) cho tới khi có thêm dữ liệu hoặc sha256_final đệm nốt.
 * Có thể gọi nhiều lần với các đoạn dữ liệu kích thước bất kỳ (vd đọc file
 * dần dần), kết quả phải giống hệt như gọi 1 lần với toàn bộ dữ liệu. */
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    ctx->total_len += len;
    /* Bù đầy phần khối dở từ lần gọi trước, nén ngay khi đủ 64 byte. */
    if (ctx->buf_len > 0) {
        size_t need = 64 - ctx->buf_len;
        size_t take = len < need ? len : need;
        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        data += take; len -= take;
        if (ctx->buf_len == 64) {
            sha256_block(ctx, ctx->buf);
            ctx->buf_len = 0;
        }
    }
    /* Xử lý thẳng các khối đầy đủ còn lại ngay trên buffer của caller
     * (không cần copy thêm vì đã khớp đúng ranh giới khối). */
    while (len >= 64) {
        sha256_block(ctx, data);
        data += 64; len -= 64;
    }
    /* Giữ lại phần còn dư (< 64 byte) cho lần gọi sau. */
    if (len > 0) {
        memcpy(ctx->buf, data, len);
        ctx->buf_len = len;
    }
}

/* Thực hiện đệm Merkle-Damgard theo FIPS 180-4 (1 bit 0x80, rồi các byte 0,
 * rồi tổng độ dài gốc tính theo bit, ghi big-endian 8 byte ở cuối), nén
 * (các) khối cuối cùng vừa đệm xong, rồi xuất 8 word trạng thái thành
 * digest 32 byte dạng big-endian. Sau khi gọi hàm này ctx coi như đã dùng
 * xong — không được gọi tiếp sha256_update mà không sha256_init lại trước. */
void sha256_final(sha256_ctx_t *ctx, uint8_t out[SHA256_DIGEST_LEN]) {
    uint64_t bitlen = ctx->total_len * 8; /* lấy trước khi việc đệm làm total_len tăng thêm */
    uint8_t pad = 0x80;
    sha256_update(ctx, &pad, 1);
    uint8_t zero = 0x00;
    /* Đệm thêm byte 0 cho tới khi khối hiện tại còn đúng 8 byte trống (chỗ
     * dành cho độ dài) — có thể phải tràn sang nguyên 1 khối mới nếu byte
     * 0x80 không còn đủ chỗ. */
    while (ctx->buf_len != 56) {
        sha256_update(ctx, &zero, 1);
    }
    uint8_t lenbytes[8];
    for (int i = 0; i < 8; i++) lenbytes[i] = (uint8_t)(bitlen >> (56 - 8*i));
    /* ghi thẳng độ dài vào buffer, không gọi qua sha256_update (tránh cập
     * nhật nhầm total_len thêm lần nữa) */
    memcpy(ctx->buf + ctx->buf_len, lenbytes, 8);
    ctx->buf_len += 8;
    sha256_block(ctx, ctx->buf);
    ctx->buf_len = 0;
    for (int i = 0; i < 8; i++) {
        out[i*4] = (uint8_t)(ctx->state[i] >> 24);
        out[i*4+1] = (uint8_t)(ctx->state[i] >> 16);
        out[i*4+2] = (uint8_t)(ctx->state[i] >> 8);
        out[i*4+3] = (uint8_t)(ctx->state[i]);
    }
}

/* Chuyển 1 digest 32 byte thành 64 ký tự hex chữ thường, dạng text dùng
 * trong thông điệp ERR HASH_MISMATCH và payload của SHARE/GET-OK. */
void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_LEN], char out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < SHA256_DIGEST_LEN; i++) {
        out[i*2] = hex[(digest[i] >> 4) & 0xF];
        out[i*2+1] = hex[digest[i] & 0xF];
    }
    out[64] = '\0';
}
