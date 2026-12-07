/* common/sha256.c — standard FIPS 180-4 SHA-256 implementation. */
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

/* Right-rotate a 32-bit word by n bits; the only bitwise primitive the
 * SHA-256 round function and message schedule are built from. */
static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

/* Compresses one 64-byte message block into ctx->state, per FIPS 180-4
 * section 6.2.2. Called once per full block accumulated by sha256_update
 * and once more (on the padded final block) from sha256_final. */
static void sha256_block(sha256_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    /* w[0..15]: the block itself, parsed as 16 big-endian 32-bit words. */
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
    }
    /* w[16..63]: message schedule expansion -- each new word mixes two
     * earlier words directly and two more through the sigma functions, so
     * that every input bit eventually influences every output word. */
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    /* Working variables seeded from the running hash state. */
    uint32_t a=ctx->state[0],b=ctx->state[1],c=ctx->state[2],d=ctx->state[3];
    uint32_t e=ctx->state[4],f=ctx->state[5],g=ctx->state[6],h=ctx->state[7];
    /* 64 compression rounds: Ch/Maj are the bitwise choice/majority
     * functions and K[i] are the fixed round constants (cube roots of the
     * first 64 primes), both mandated by the spec to avoid any simple
     * structural weakness in the mixing. */
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    /* Feed-forward: add this block's result back into the running state
     * (not overwrite), which is what chains blocks together securely. */
    ctx->state[0]+=a; ctx->state[1]+=b; ctx->state[2]+=c; ctx->state[3]+=d;
    ctx->state[4]+=e; ctx->state[5]+=f; ctx->state[6]+=g; ctx->state[7]+=h;
}

/* Resets ctx to the fixed FIPS 180-4 initial hash values (fractional parts
 * of the square roots of the first 8 primes) and an empty input so far. */
void sha256_init(sha256_ctx_t *ctx) {
    ctx->state[0]=0x6a09e667; ctx->state[1]=0xbb67ae85;
    ctx->state[2]=0x3c6ef372; ctx->state[3]=0xa54ff53a;
    ctx->state[4]=0x510e527f; ctx->state[5]=0x9b05688c;
    ctx->state[6]=0x1f83d9ab; ctx->state[7]=0x5be0cd19;
    ctx->total_len = 0;
    ctx->buf_len = 0;
}

/* Feeds len bytes of new data into the hash, buffering any leftover that
 * doesn't fill a complete 64-byte block (ctx->buf) until either more data
 * arrives or sha256_final pads it out. May be called repeatedly with
 * arbitrarily sized chunks (e.g. as a file is read incrementally), which
 * must produce the same digest as one call with all the data at once. */
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    ctx->total_len += len;
    /* Top up a pending partial block left over from a previous call first,
     * and compress it as soon as it reaches 64 bytes. */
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
    /* Consume remaining full blocks straight out of the caller's buffer
     * (no extra copy needed since they're already block-aligned). */
    while (len >= 64) {
        sha256_block(ctx, data);
        data += 64; len -= 64;
    }
    /* Stash whatever's left (< 64 bytes) for next time. */
    if (len > 0) {
        memcpy(ctx->buf, data, len);
        ctx->buf_len = len;
    }
}

/* Applies FIPS 180-4 Merkle-Damgard padding (a single 0x80 bit, zeros, then
 * the original bit length as a big-endian 64-bit trailer) and compresses
 * the resulting final block(s), then extracts the 8 state words as the
 * big-endian 32-byte digest. After this call ctx is spent -- callers must
 * not sha256_update it further without re-calling sha256_init. */
void sha256_final(sha256_ctx_t *ctx, uint8_t out[SHA256_DIGEST_LEN]) {
    uint64_t bitlen = ctx->total_len * 8; /* capture before padding grows total_len */
    uint8_t pad = 0x80;
    sha256_update(ctx, &pad, 1);
    uint8_t zero = 0x00;
    /* Pad with zero bytes until exactly 8 bytes (the length trailer) are
     * left in the current block; this may also roll over into a whole
     * extra block if the 0x80 byte didn't leave room. */
    while (ctx->buf_len != 56) {
        sha256_update(ctx, &zero, 1);
    }
    uint8_t lenbytes[8];
    for (int i = 0; i < 8; i++) lenbytes[i] = (uint8_t)(bitlen >> (56 - 8*i));
    /* append length directly without recursing through total_len update */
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

/* Renders a 32-byte digest as 64 lowercase hex characters + NUL, the
 * textual form used for ERR HASH_MISMATCH messages and SHARE/GET-OK
 * payloads. */
void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_LEN], char out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < SHA256_DIGEST_LEN; i++) {
        out[i*2] = hex[(digest[i] >> 4) & 0xF];
        out[i*2+1] = hex[digest[i] & 0xF];
    }
    out[64] = '\0';
}
