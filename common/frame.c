/* common/frame.c
 * Implements big-endian integer codecs, frame header encode/decode/validate,
 * str field codec, and the receive-buffer frame splitter (SPEC 3.2).
 */
#include "frame.h"
#include <string.h>
#include <unistd.h>

void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}
void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}
void put_u64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)(v >> 48);
    p[2] = (uint8_t)(v >> 40);
    p[3] = (uint8_t)(v >> 32);
    p[4] = (uint8_t)(v >> 24);
    p[5] = (uint8_t)(v >> 16);
    p[6] = (uint8_t)(v >> 8);
    p[7] = (uint8_t)(v);
}
uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
uint64_t get_u64(const uint8_t *p) {
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

void frame_header_encode(const frame_header_t *hdr, uint8_t *buf) {
    put_u16(buf + 0, hdr->magic);
    buf[2] = hdr->version;
    buf[3] = hdr->type;
    buf[4] = hdr->flags;
    buf[5] = hdr->rwnd;
    put_u32(buf + 6, hdr->transfer_id);
    put_u32(buf + 10, hdr->chunk_id);
    put_u32(buf + 14, hdr->length);
    put_u32(buf + 18, hdr->crc32);
}

void frame_header_decode(const uint8_t *buf, frame_header_t *hdr) {
    hdr->magic = get_u16(buf + 0);
    hdr->version = buf[2];
    hdr->type = buf[3];
    hdr->flags = buf[4];
    hdr->rwnd = buf[5];
    hdr->transfer_id = get_u32(buf + 6);
    hdr->chunk_id = get_u32(buf + 10);
    hdr->length = get_u32(buf + 14);
    hdr->crc32 = get_u32(buf + 18);
}

static int type_is_known(uint8_t t) {
    switch (t) {
    case MSG_JOIN: case MSG_QUIT: case MSG_SHARE: case MSG_UNSHARE:
    case MSG_LIST: case MSG_SEARCH: case MSG_GET: case MSG_PING:
    case MSG_DATA_JOIN:
    case MSG_OK: case MSG_ERR: case MSG_LIST_RESP: case MSG_PONG:
    case MSG_SEND_REQ: case MSG_GET_OK: case MSG_BUSY:
    case MSG_CANCEL: case MSG_ABORT: case MSG_SOURCE_GONE:
    case MSG_CHUNK: case MSG_ACK: case MSG_NACK: case MSG_REQ_RANGE:
    case MSG_DONE:
        return 1;
    default:
        return 0;
    }
}

static int type_allowed_on_data_conn(uint8_t t) {
    switch (t) {
    case MSG_CHUNK: case MSG_ACK: case MSG_NACK: case MSG_REQ_RANGE:
    case MSG_DONE: case MSG_DATA_JOIN:
        return 1;
    default:
        return 0;
    }
}

/* rwnd is only meaningful on ACK, NACK, REQ_RANGE; must be 0 otherwise. */
static int rwnd_allowed(uint8_t t) {
    return t == MSG_ACK || t == MSG_NACK || t == MSG_REQ_RANGE;
}

int frame_header_validate(const frame_header_t *hdr, int is_data_conn) {
    if (hdr->magic != MAGIC) return ERR_BAD_FRAME;
    if (hdr->version != PROTO_VERSION) return ERR_BAD_VERSION;
    if (!type_is_known(hdr->type)) return ERR_UNKNOWN_TYPE;
    if (hdr->flags & FLAG_RESERVED_MASK) return ERR_BAD_FRAME;
    if (hdr->length > MAX_PAYLOAD) return ERR_BAD_FRAME;
    if (!rwnd_allowed(hdr->type) && hdr->rwnd != 0) return ERR_BAD_FRAME;
    if (is_data_conn && !type_allowed_on_data_conn(hdr->type)) return ERR_BAD_FRAME;
    return 0;
}

int put_str(uint8_t *buf, size_t cap, size_t *off, const char *s, size_t len) {
    if (len > 255) return -1;
    if (*off + 1 + len > cap) return -1;
    buf[*off] = (uint8_t)len;
    if (len > 0) memcpy(buf + *off + 1, s, len);
    *off += 1 + len;
    return 0;
}

int get_str(const uint8_t *buf, size_t avail, size_t *off,
            const uint8_t **out, size_t *out_len) {
    if (*off + 1 > avail) return -1;
    size_t n = buf[*off];
    if (*off + 1 + n > avail) return -1;
    *out = buf + *off + 1;
    *out_len = n;
    *off += 1 + n;
    return 0;
}

void recvbuf_init(recv_buf_t *rb) {
    rb->len = 0;
    rb->off = 0;
    rb->partial_since_ms = 0;
}

/* Reclaims space by sliding the unconsumed region [off,len) down to 0.
 * Must only be called when the caller no longer needs any previously
 * returned payload pointer (i.e. not from inside recvbuf_extract itself:
 * doing so there would invalidate the very payload it is about to return,
 * since the unconsumed region generally extends past the just-extracted
 * frame's payload bytes -- this was a real bug once, see git history). */
static void recvbuf_compact(recv_buf_t *rb) {
    if (rb->off == 0) return;
    size_t used = rb->len - rb->off;
    if (used > 0) memmove(rb->data, rb->data + rb->off, used);
    rb->len = used;
    rb->off = 0;
}

int recvbuf_append(recv_buf_t *rb, const uint8_t *data, size_t n) {
    if (RECV_BUF - rb->len < n) recvbuf_compact(rb);
    if (RECV_BUF - rb->len < n) return -1;
    memcpy(rb->data + rb->len, data, n);
    rb->len += n;
    return 0;
}

ssize_t recvbuf_read_fd(recv_buf_t *rb, int fd) {
    if (RECV_BUF - rb->len < 1) recvbuf_compact(rb);
    size_t cap = RECV_BUF - rb->len;
    if (cap == 0) return -2;
    ssize_t n = read(fd, rb->data + rb->len, cap);
    if (n > 0) rb->len += (size_t)n;
    return n;
}

int recvbuf_extract(recv_buf_t *rb, frame_header_t *hdr,
                     const uint8_t **payload, int is_data_conn,
                     long now_ms, int *err_code) {
    size_t avail = rb->len - rb->off;
    if (avail == 0) {
        rb->partial_since_ms = 0;
        return 0;
    }
    if (rb->partial_since_ms == 0) rb->partial_since_ms = now_ms ? now_ms : 1;

    if (rb->partial_since_ms &&
        (now_ms - rb->partial_since_ms) > PARTIAL_FRAME_TIMEOUT) {
        *err_code = ERR_BAD_FRAME;
        return -1;
    }

    if (avail < HEADER_LEN) return 0;

    frame_header_t h;
    frame_header_decode(rb->data + rb->off, &h);
    int v = frame_header_validate(&h, is_data_conn);
    if (v != 0) {
        *err_code = v;
        return -1;
    }
    size_t total = HEADER_LEN + h.length;
    if (avail < total) return 0;

    *hdr = h;
    *payload = rb->data + rb->off + HEADER_LEN;

    /* Consume by advancing the read offset only -- no memmove here, so the
     * payload pointer just handed to the caller stays valid (see
     * recvbuf_compact's comment). The buffer is reclaimed lazily, next
     * time more room is needed to append. */
    rb->off += total;
    size_t remain = rb->len - rb->off;
    rb->partial_since_ms = (remain > 0) ? now_ms : 0;
    return 1;
}
