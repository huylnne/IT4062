/* common/cipher.h — optional pre-shared-key confidentiality for DATA-
 * channel CHUNK payloads (SPEC extension, not part of the original wire
 * protocol: a peer that doesn't pass --key behaves exactly as before,
 * byte-for-byte, so the protocol/tests are unaffected unless opted in).
 *
 * This is a simple, self-contained stream cipher built on the project's
 * own SHA-256 (no external crypto library), suitable for keeping the
 * file's bytes unreadable to a passive eavesdropper on the network *and*
 * to the Tracker itself, which only relays raw bytes between the two
 * peers and is never given the key. It is NOT a vetted/audited cipher and
 * provides no authentication (a bit flipped in transit is still only
 * caught by the existing CRC32 check, not a cryptographic MAC) — stated
 * explicitly as a known limitation, not an oversight.
 */
#ifndef BTL_CIPHER_H
#define BTL_CIPHER_H

#include <stdint.h>
#include <stddef.h>

#define DATA_KEY_MAX_LEN 64

/* XORs buf[0..len) in place with a keystream derived from
 * SHA256(key || transfer_id || chunk_id || block_counter), one 32-byte
 * block per 32 bytes of buf. Calling this twice with the same key/tid/
 * chunk_id on the same bytes recovers the original plaintext (XOR is its
 * own inverse), so the same function is used to both encrypt and decrypt.
 * Binding the keystream to (transfer_id, chunk_id) means every distinct
 * chunk of every distinct transfer gets an independent keystream, even
 * though the key itself is reused across the whole run; re-sending the
 * exact same chunk (a retry) intentionally reuses the same keystream,
 * which is safe since it's the same plaintext, not a different one. */
void cipher_xor(const uint8_t *key, size_t keylen, uint32_t transfer_id,
                 uint32_t chunk_id, uint8_t *buf, size_t len);

#endif
