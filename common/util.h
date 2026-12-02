/* common/util.h — misc shared helpers: monotonic clock in ms, non-blocking
 * socket setup, a byte-queue "send queue" abstraction, random token
 * generation, chunk-count arithmetic, missing-chunk-range gathering (SPEC
 * 7.7) and non-overwriting final-name generation (SPEC 7.6).
 */
#ifndef BTL_UTIL_H
#define BTL_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Current time in milliseconds since an arbitrary epoch (CLOCK_MONOTONIC). */
long now_ms(void);

/* Sets O_NONBLOCK on fd. Returns 0 on success, -1 on error (errno set). */
int set_nonblocking(int fd);

/* Fills buf[0..len) with cryptographically random bytes from
 * getrandom()/ /dev/urandom. Returns 0 on success, -1 on error. */
int random_bytes(void *buf, size_t len);
/* Returns a random non-zero 32-bit token. */
uint32_t random_token(void);

/* ceil(size / CHUNK_SIZE), size and CHUNK_SIZE as in protocol.h. size==0
 * is not a valid file size (caller should reject before calling this),
 * but this function still returns 0 for size==0 for robustness. */
uint32_t chunk_count_for_size(uint64_t size);

/* ---- growable byte queue used for Tracker send queues ---- */
typedef struct {
    uint8_t *data;
    size_t   len;    /* bytes queued, not yet sent */
    size_t   cap;    /* allocated capacity of data */
    size_t   off;     /* read offset (bytes [0,off) already sent, pending free) */
} byte_queue_t;

void bq_init(byte_queue_t *q);
void bq_free(byte_queue_t *q);
/* Appends data to the queue, growing storage as needed. Returns 0 or -1 (ENOMEM). */
int bq_append(byte_queue_t *q, const uint8_t *data, size_t len);
/* Bytes currently queued and unsent. */
size_t bq_size(const byte_queue_t *q);
/* Marks n bytes (from the front) as sent/consumed. */
void bq_consume(byte_queue_t *q, size_t n);
/* Pointer to the first unsent byte (NULL if empty). */
const uint8_t *bq_data(const byte_queue_t *q);

/* ---- missing-chunk range gathering, SPEC 7.7 ---- */
typedef struct { uint32_t first, last; } chunk_range_t;
/* chunk_state: array indexed by chunk id; values 0=present/not-missing (do
 * not request), nonzero=caller's "missing" marker (any nonzero works, this
 * function treats any nonzero entry at indices next_expected, next_expected
 * + stride, ... < end as missing and worth requesting).
 * Gathers consecutive (step=stride) missing indices in [next_expected, end)
 * into ranges, writing up to max_ranges entries into out[]. Returns the
 * number of ranges produced. */
int gather_missing_ranges(const uint8_t *chunk_missing, uint32_t next_expected,
                           uint32_t end, uint32_t stride,
                           chunk_range_t *out, int max_ranges);

/* ---- non-overwriting final name, SPEC 7.6 ----
 * Given a base filename (e.g. "report.pdf"), writes into out (cap bytes)
 * the n-th disambiguated candidate name: n==0 -> "report.pdf" itself,
 * n==1 -> "report (1).pdf", n==2 -> "report (2).pdf", etc. Insertion point
 * is before the extension (text after the last '.', unless the '.' is the
 * first character of the name, e.g. ".bashrc" has no extension).
 * Returns 0 on success, -1 if it would not fit in cap. */
int make_candidate_name(const char *base, size_t base_len, int n,
                         char *out, size_t cap);

#endif
