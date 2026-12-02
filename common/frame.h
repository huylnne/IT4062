/* common/frame.h
 * Big-endian integer encode/decode, frame header encode/decode, string
 * (str) encode/decode, and the per-connection receive buffer / frame
 * splitter described in SPEC v2 section 3.2.
 */
#ifndef BTL_FRAME_H
#define BTL_FRAME_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "protocol.h"

/* ---- big-endian integer helpers ---- */
void put_u16(uint8_t *p, uint16_t v);
void put_u32(uint8_t *p, uint32_t v);
void put_u64(uint8_t *p, uint64_t v);
uint16_t get_u16(const uint8_t *p);
uint32_t get_u32(const uint8_t *p);
uint64_t get_u64(const uint8_t *p);

/* ---- frame header ---- */
typedef struct {
    uint16_t magic;
    uint8_t  version;
    uint8_t  type;
    uint8_t  flags;
    uint8_t  rwnd;
    uint32_t transfer_id;
    uint32_t chunk_id;
    uint32_t length;
    uint32_t crc32;
} frame_header_t;

/* Encodes hdr into buf[0..HEADER_LEN). buf must have room for HEADER_LEN. */
void frame_header_encode(const frame_header_t *hdr, uint8_t *buf);
/* Decodes buf[0..HEADER_LEN) into hdr. Never fails (pure field extraction);
 * semantic validation is done by frame_header_validate. */
void frame_header_decode(const uint8_t *buf, frame_header_t *hdr);

/* Validates a decoded header against SPEC 3.2 step 2.
 * Returns 0 if valid. On error returns one of ERR_BAD_FRAME,
 * ERR_BAD_VERSION, ERR_UNKNOWN_TYPE (see protocol.h), in that priority:
 * magic, then version, then type, then reserved flag bits, then length.
 * is_data_conn selects the restricted type set allowed on a DATA connection
 * (CHUNK, ACK, NACK, REQ_RANGE, DONE, DATA_JOIN) -- pass 0 for a control
 * or not-yet-classified connection. */
int frame_header_validate(const frame_header_t *hdr, int is_data_conn);

/* ---- str type: 1-byte length + content, no NUL ---- */
/* Appends a str field to buf at *off, bumping *off. cap is total buf size.
 * Returns 0 on success, -1 if len > 255 or would not fit in cap. */
int put_str(uint8_t *buf, size_t cap, size_t *off, const char *s, size_t len);
/* Reads a str field from buf at *off (buf has `avail` bytes from *off).
 * On success returns 0, sets *out to point inside buf (no copy), *out_len,
 * and advances *off. Returns -1 if truncated. */
int get_str(const uint8_t *buf, size_t avail, size_t *off,
            const uint8_t **out, size_t *out_len);

/* ---- receive buffer / frame splitter (SPEC 3.2) ---- */
typedef struct {
    uint8_t  data[RECV_BUF];
    size_t   len;            /* bytes written so far (append position) */
    size_t   off;            /* bytes already consumed from the front */
    long     partial_since_ms; /* 0 = not currently mid-frame, else start time */
} recv_buf_t;

void recvbuf_init(recv_buf_t *rb);

/* Appends up to n bytes (already read from the socket) into the buffer.
 * Returns 0 on success, -1 if it would overflow RECV_BUF (caller should
 * treat as BAD_FRAME, since a well-formed frame never exceeds RECV_BUF). */
int recvbuf_append(recv_buf_t *rb, const uint8_t *data, size_t n);

/* Tries to extract one complete frame from the front of the buffer.
 * On success: returns 1, fills *hdr, sets *payload to point inside rb->data
 * (valid until the buffer is next compacted -- i.e. until the next
 * recvbuf_append or recvbuf_read_fd call; a further recvbuf_extract call
 * alone never invalidates it, since consumed frames are only reclaimed by
 * advancing an internal offset, not by shifting memory). Sets
 * rb->partial_since_ms appropriately.
 * On header/content validation failure: returns -1 and *err_code is set to
 * the appropriate ERR_* code (connection must be closed by caller).
 * If not enough data yet: returns 0 (and starts the partial timer when the
 * first byte of a new frame is present). */
int recvbuf_extract(recv_buf_t *rb, frame_header_t *hdr,
                     const uint8_t **payload, int is_data_conn,
                     long now_ms, int *err_code);

/* Reads once from fd directly into the unused tail of the buffer (no
 * separate scratch-buffer + recvbuf_append step, which could overflow:
 * a read() can return up to its request size even when the buffer
 * already holds a partial frame left over from a previous read). Returns
 * what read() returned (>0 bytes, 0 for EOF, -1 for error with errno
 * set), and on success (>0) also advances rb->len. Returns -2 without
 * calling read() if the buffer has no room at all (never happens for a
 * conforming peer, since RECV_BUF always fits one full max-size frame). */
ssize_t recvbuf_read_fd(recv_buf_t *rb, int fd);

#endif /* BTL_FRAME_H */
