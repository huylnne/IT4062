/* common/cipher.c — xem cipher.h. */
#include "cipher.h"
#include "sha256.h"
#include <string.h>

/* Sinh dòng khoá (keystream) 32 byte 1 lần bằng
 * SHA256(key || nonce), với nonce = transfer_id(4) + chunk_id(4) +
 * block_counter(4) — mỗi khối 32 byte của buf dùng 1 giá trị counter khác
 * nhau, nên không có 2 khối nào trong cùng 1 chunk dùng chung keystream. */
void cipher_xor(const uint8_t *key, size_t keylen, uint32_t transfer_id,
                 uint32_t chunk_id, uint8_t *buf, size_t len) {
    uint8_t nonce[12];
    nonce[0] = (uint8_t)(transfer_id >> 24); nonce[1] = (uint8_t)(transfer_id >> 16);
    nonce[2] = (uint8_t)(transfer_id >> 8);  nonce[3] = (uint8_t)transfer_id;
    nonce[4] = (uint8_t)(chunk_id >> 24);    nonce[5] = (uint8_t)(chunk_id >> 16);
    nonce[6] = (uint8_t)(chunk_id >> 8);     nonce[7] = (uint8_t)chunk_id;

    uint32_t counter = 0;
    size_t off = 0;
    while (off < len) {
        nonce[8]  = (uint8_t)(counter >> 24); nonce[9]  = (uint8_t)(counter >> 16);
        nonce[10] = (uint8_t)(counter >> 8);  nonce[11] = (uint8_t)counter;

        uint8_t block[SHA256_DIGEST_LEN];
        sha256_ctx_t ctx;
        sha256_init(&ctx);
        sha256_update(&ctx, key, keylen);
        sha256_update(&ctx, nonce, sizeof nonce);
        sha256_final(&ctx, block);

        size_t n = len - off;
        if (n > SHA256_DIGEST_LEN) n = SHA256_DIGEST_LEN;
        for (size_t i = 0; i < n; i++) buf[off + i] ^= block[i];
        off += n;
        counter++;
    }
}
