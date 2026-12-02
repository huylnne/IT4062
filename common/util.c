/* common/util.c — see util.h for contracts. */
#include "util.h"
#include "protocol.h"
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/random.h>

long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    return 0;
}

int random_bytes(void *buf, size_t len) {
    uint8_t *p = buf;
    size_t got = 0;
    while (got < len) {
        ssize_t r = getrandom(p + got, len - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

uint32_t random_token(void) {
    uint32_t v = 0;
    do {
        if (random_bytes(&v, sizeof(v)) != 0) {
            /* fallback, should not happen on Linux */
            v = (uint32_t)(now_ms() * 2654435761u) ^ (uint32_t)getpid();
        }
    } while (v == 0);
    return v;
}

uint32_t chunk_count_for_size(uint64_t size) {
    if (size == 0) return 0;
    return (uint32_t)((size + CHUNK_SIZE - 1) / CHUNK_SIZE);
}

/* ---- byte_queue_t ---- */

void bq_init(byte_queue_t *q) {
    q->data = NULL;
    q->len = 0;
    q->cap = 0;
    q->off = 0;
}

void bq_free(byte_queue_t *q) {
    free(q->data);
    q->data = NULL;
    q->len = q->cap = q->off = 0;
}

static int bq_ensure(byte_queue_t *q, size_t extra) {
    size_t used = q->len - q->off;
    if (q->off > 0 && (q->cap - q->len) < extra) {
        /* compact: drop already-sent prefix */
        memmove(q->data, q->data + q->off, used);
        q->len = used;
        q->off = 0;
    }
    if (q->cap - q->len >= extra) return 0;
    size_t newcap = q->cap ? q->cap * 2 : 4096;
    while (newcap - q->len < extra) newcap *= 2;
    uint8_t *nd = realloc(q->data, newcap);
    if (!nd) return -1;
    q->data = nd;
    q->cap = newcap;
    return 0;
}

int bq_append(byte_queue_t *q, const uint8_t *data, size_t len) {
    if (len == 0) return 0;
    if (bq_ensure(q, len) != 0) return -1;
    memcpy(q->data + q->len, data, len);
    q->len += len;
    return 0;
}

size_t bq_size(const byte_queue_t *q) {
    return q->len - q->off;
}

void bq_consume(byte_queue_t *q, size_t n) {
    q->off += n;
    if (q->off == q->len) {
        q->off = 0;
        q->len = 0;
    }
}

const uint8_t *bq_data(const byte_queue_t *q) {
    if (q->len == q->off) return NULL;
    return q->data + q->off;
}

/* ---- missing ranges (SPEC 7.7) ---- */

int gather_missing_ranges(const uint8_t *chunk_missing, uint32_t next_expected,
                           uint32_t end, uint32_t stride,
                           chunk_range_t *out, int max_ranges) {
    int n = 0;
    uint32_t m = next_expected;
    int in_run = 0;
    uint32_t run_first = 0, run_last = 0;
    while (m < end) {
        if (chunk_missing[m]) {
            if (!in_run) {
                in_run = 1;
                run_first = m;
                run_last = m;
            } else {
                run_last = m;
            }
        } else {
            if (in_run) {
                if (n < max_ranges) {
                    out[n].first = run_first;
                    out[n].last = run_last;
                    n++;
                }
                in_run = 0;
            }
        }
        if (m > UINT32_MAX - stride) break; /* overflow guard */
        m += stride;
    }
    if (in_run && n < max_ranges) {
        out[n].first = run_first;
        out[n].last = run_last;
        n++;
    }
    return n;
}

/* ---- non-overwriting final name (SPEC 7.6) ---- */

int make_candidate_name(const char *base, size_t base_len, int n,
                         char *out, size_t cap) {
    if (n == 0) {
        if (base_len + 1 > cap) return -1;
        memcpy(out, base, base_len);
        out[base_len] = '\0';
        return 0;
    }
    /* find last '.' that is not the first character */
    long dot = -1;
    for (size_t i = base_len; i > 0; i--) {
        if (base[i-1] == '.') {
            if (i - 1 == 0) { dot = -1; }
            else dot = (long)(i - 1);
            break;
        }
    }
    size_t stem_len = (dot >= 0) ? (size_t)dot : base_len;
    const char *ext = (dot >= 0) ? base + dot : "";
    size_t ext_len = (dot >= 0) ? base_len - (size_t)dot : 0;

    int written = snprintf(out, cap, "%.*s (%d)%.*s",
                            (int)stem_len, base, n, (int)ext_len, ext);
    if (written < 0 || (size_t)written >= cap) return -1;
    return 0;
}

/* ---- error code names ---- */
const char *err_code_name(int code) {
    switch (code) {
    case ERR_BAD_FRAME: return "BAD_FRAME";
    case ERR_NOT_JOINED: return "NOT_JOINED";
    case ERR_ALREADY_JOINED: return "ALREADY_JOINED";
    case ERR_NAME_TAKEN: return "NAME_TAKEN";
    case ERR_BAD_USERNAME: return "BAD_USERNAME";
    case ERR_BAD_FILENAME: return "BAD_FILENAME";
    case ERR_BAD_SIZE: return "BAD_SIZE";
    case ERR_ALREADY_SHARED: return "ALREADY_SHARED";
    case ERR_NOT_FOUND: return "NOT_FOUND";
    case ERR_OWNER_OFFLINE: return "OWNER_OFFLINE";
    case ERR_SELF_GET: return "SELF_GET";
    case ERR_TIMEOUT: return "TIMEOUT";
    case ERR_NO_PROGRESS: return "NO_PROGRESS";
    case ERR_FILE_IO: return "FILE_IO";
    case ERR_HASH_MISMATCH: return "HASH_MISMATCH";
    case ERR_UNKNOWN_TYPE: return "UNKNOWN_TYPE";
    case ERR_FULL: return "FULL";
    case ERR_BAD_VERSION: return "BAD_VERSION";
    case ERR_BUSY_DOWNLOAD: return "BUSY_DOWNLOAD";
    case ERR_DATA_JOIN_TIMEOUT: return "DATA_JOIN_TIMEOUT";
    case ERR_BAD_TOKEN: return "BAD_TOKEN";
    case ERR_CHANNEL_LOST: return "CHANNEL_LOST";
    default: return "UNKNOWN";
    }
}
