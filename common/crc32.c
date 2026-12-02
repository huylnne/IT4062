/* common/crc32.c — table-based CRC-32 (IEEE 802.3), reflected poly 0xEDB88320. */
#include "crc32.h"

static uint32_t table[256];
static int table_ready = 0;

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

uint32_t crc32_init(void) {
    if (!table_ready) build_table();
    return 0xFFFFFFFFu;
}

uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    if (!table_ready) build_table();
    for (size_t i = 0; i < len; i++) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

uint32_t crc32_final(uint32_t crc) {
    return crc ^ 0xFFFFFFFFu;
}

uint32_t crc32_compute(const uint8_t *data, size_t len) {
    if (len == 0) return 0; /* empty payload => crc32 is 0, per spec 3.3 */
    uint32_t c = crc32_init();
    c = crc32_update(c, data, len);
    return crc32_final(c);
}
