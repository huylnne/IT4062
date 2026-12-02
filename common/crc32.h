/* common/crc32.h — CRC-32 (IEEE 802.3 / zlib), SPEC 2.5. */
#ifndef BTL_CRC32_H
#define BTL_CRC32_H
#include <stddef.h>
#include <stdint.h>

/* One-shot CRC32 over data[0..len). Empty payload yields 0. */
uint32_t crc32_compute(const uint8_t *data, size_t len);

/* Incremental API: crc must be seeded with crc32_init(), fed through
 * crc32_update() any number of times, and finished with crc32_final(). */
uint32_t crc32_init(void);
uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t crc32_final(uint32_t crc);

#endif
