/* common/crc32.c — table-based CRC-32 (IEEE 802.3), reflected poly 0xEDB88320. */
#include "crc32.h"

/* Lazily-built lookup table: table[i] is the CRC remainder of byte value i,
 * precomputed so crc32_update can process one input byte per iteration
 * instead of one bit per iteration. table_ready guards against rebuilding
 * it on every call (it is immutable once built, so no locking is needed:
 * concurrent first-time builds would just redundantly write the same
 * values). */
static uint32_t table[256];
static int table_ready = 0;

/* Fills `table` using the standard bit-at-a-time construction for the
 * reflected (bit-reversed) IEEE 802.3 polynomial 0xEDB88320. Each entry is
 * produced by feeding 8 zero bits through the CRC shift register starting
 * from state i. */
static void build_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    table_ready = 1;
}

/* Starts an incremental CRC computation. The seed 0xFFFFFFFF (rather than 0)
 * is part of the IEEE/zlib CRC-32 definition: it makes leading zero bytes
 * in the input still affect the result. */
uint32_t crc32_init(void) {
    if (!table_ready) build_table();
    return 0xFFFFFFFFu;
}

/* Feeds data[0..len) through the running CRC state. May be called any
 * number of times between crc32_init() and crc32_final() to checksum data
 * that arrives in pieces (e.g. successive socket reads). */
uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    if (!table_ready) build_table();
    for (size_t i = 0; i < len; i++) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

/* Finishes an incremental computation. The final XOR (mirrors the initial
 * seed) is, like crc32_init's seed, part of the IEEE/zlib definition. */
uint32_t crc32_final(uint32_t crc) {
    return crc ^ 0xFFFFFFFFu;
}

/* One-shot convenience wrapper: init + update + final in one call, for
 * callers that already have the whole buffer in memory. */
uint32_t crc32_compute(const uint8_t *data, size_t len) {
    if (len == 0) return 0; /* empty payload => crc32 is 0, per spec 3.3 */
    uint32_t c = crc32_init();
    c = crc32_update(c, data, len);
    return crc32_final(c);
}
