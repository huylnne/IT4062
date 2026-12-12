/* common/sha256.h — SHA-256 (FIPS 180-4), incremental API. SPEC 2.6. */
#ifndef BTL_SHA256_H
#define BTL_SHA256_H
#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_LEN 32

typedef struct {
    uint32_t state[8];
    uint64_t total_len; /* tổng số byte đã xử lý */
    uint8_t  buf[64];
    size_t   buf_len;
} sha256_ctx_t;

void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void sha256_final(sha256_ctx_t *ctx, uint8_t out[SHA256_DIGEST_LEN]);

/* Hàm tiện: ghi ra 64 ký tự hex chữ thường + NUL kết thúc chuỗi (cần đủ
 * 65 byte chỗ chứa). */
void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_LEN], char out[65]);

#endif
