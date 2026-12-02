/* tracker/conn.c — connection table management (SPEC 7.1). */
#include "conn.h"
#include "crc32.h"
#include <string.h>
#include <sys/socket.h>

void conn_table_init(conn_table_t *ct, int max_conn) {
    memset(ct, 0, sizeof *ct);
    ct->max_conn = max_conn;
    ct->listen_fd = -1;
    for (int i = 0; i < MAX_CONN; i++) {
        ct->conns[i].fd = -1;
        ct->conns[i].session_idx = -1;
    }
}

int conn_alloc(conn_table_t *ct, int fd) {
    int limit = ct->max_conn < MAX_CONN ? ct->max_conn : MAX_CONN;
    for (int i = 0; i < limit; i++) {
        if (!ct->conns[i].in_use) {
            conn_t *c = &ct->conns[i];
            memset(c, 0, sizeof *c);
            c->fd = fd;
            c->kind = CONN_NEW;
            c->in_use = 1;
            c->session_idx = -1;
            recvbuf_init(&c->rb);
            bq_init(&c->sendq);
            return i;
        }
    }
    return -1;
}

void conn_mark_close(conn_t *c, long now) {
    if (c->pending_close) return;
    c->pending_close = 1;
    c->pending_close_deadline_ms = now + 1000;
}

void conn_release(conn_table_t *ct, int idx) {
    (void)ct;
    conn_t *c = &ct->conns[idx];
    bq_free(&c->sendq);
    memset(c, 0, sizeof *c);
    c->fd = -1;
    c->session_idx = -1;
}

int conn_find_by_username(conn_table_t *ct, const char *name, size_t len) {
    if (len > USER_MAX_LEN) return -1;
    int limit = ct->max_conn < MAX_CONN ? ct->max_conn : MAX_CONN;
    for (int i = 0; i < limit; i++) {
        conn_t *c = &ct->conns[i];
        if (c->in_use && c->kind == CONN_CONTROL && c->joined &&
            (size_t)c->username_len == len &&
            memcmp(c->username, name, len) == 0) {
            return i;
        }
    }
    return -1;
}

int conn_enqueue_frame(conn_t *c, uint8_t type, uint8_t flags, uint8_t rwnd,
                        uint32_t transfer_id, uint32_t chunk_id,
                        const uint8_t *payload, size_t len) {
    uint8_t hdrbuf[HEADER_LEN];
    frame_header_t h;
    h.magic = MAGIC;
    h.version = PROTO_VERSION;
    h.type = type;
    h.flags = flags;
    h.rwnd = rwnd;
    h.transfer_id = transfer_id;
    h.chunk_id = chunk_id;
    h.length = (uint32_t)len;
    h.crc32 = (len > 0) ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, hdrbuf);

    if (bq_size(&c->sendq) + HEADER_LEN + len > SEND_QUEUE_MAX) return -1;
    if (bq_append(&c->sendq, hdrbuf, HEADER_LEN) != 0) return -1;
    if (len > 0 && bq_append(&c->sendq, payload, len) != 0) return -1;
    return 0;
}

int conn_enqueue_raw(conn_t *c, const uint8_t *frame_bytes, size_t len) {
    if (bq_size(&c->sendq) + len > SEND_QUEUE_MAX) return -1;
    return bq_append(&c->sendq, frame_bytes, len);
}

void conn_try_flush(conn_t *c) {
    if (!c->in_use || c->fd < 0) return;
    const uint8_t *data = bq_data(&c->sendq);
    if (!data) return;
    ssize_t n = send(c->fd, data, bq_size(&c->sendq), MSG_NOSIGNAL);
    if (n > 0) bq_consume(&c->sendq, (size_t)n);
}
