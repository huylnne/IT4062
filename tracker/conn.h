/* tracker/conn.h — the Tracker's connection table (SPEC 7.1).
 * One flat array of MAX_CONN slots; no per-frame heap allocation.
 */
#ifndef TRACKER_CONN_H
#define TRACKER_CONN_H

#include <stdint.h>
#include "protocol.h"
#include "frame.h"
#include "util.h"

typedef enum {
    CONN_FREE = 0,   /* slot unused */
    CONN_NEW,        /* accepted, not yet classified */
    CONN_CONTROL,    /* JOINed control channel */
    CONN_DATA        /* joined data channel of a session */
} conn_kind_t;

typedef struct {
    int fd;
    conn_kind_t kind;
    int in_use;

    /* CONTROL only */
    char username[USER_MAX_LEN + 1];
    int username_len;
    int joined;              /* has completed JOIN */

    /* DATA only */
    int session_idx;         /* index into session table, -1 if none */
    int role_is_a;           /* 1 if this conn is the downloader side */
    int channel;              /* 0..N-1 */
    int matched;              /* channel pairing complete */

    /* receive buffer / frame splitter state */
    recv_buf_t rb;

    /* send queue */
    byte_queue_t sendq;

    /* bookkeeping */
    long last_recv_ms;        /* last time any frame was received (CONTROL) */
    int pending_close;        /* close after sendq drains or 1s grace */
    long pending_close_deadline_ms;
    int paused;                /* backpressure: stop reading (POLLIN) */
    long queue_high_since_ms;  /* 0 if not currently over QUEUE_HIGH */
    long own_queue_high_since_ms; /* own sendq over QUEUE_HIGH since (QUEUE_STALL_TIMEOUT) */
} conn_t;

typedef struct {
    conn_t conns[MAX_CONN];
    int max_conn;     /* effective limit, <= MAX_CONN, from --max-conn */
    int listen_fd;
} conn_table_t;

/* Zeroes the table, records the effective connection-count limit (from
 * --max-conn), and marks every slot's fd/session_idx as unused (-1). */
void conn_table_init(conn_table_t *ct, int max_conn);

/* Finds a free slot and initializes it for fd. Returns slot index, or -1 if
 * the table is full (caller should accept() then close immediately). */
int conn_alloc(conn_table_t *ct, int fd);

/* Marks conn for close (after send queue drains or 1s, SPEC 1.3). */
void conn_mark_close(conn_t *c, long now_ms);

/* Frees a conn's resources (sendq) and resets the slot. Does not close fd;
 * caller must have already close()'d it. */
void conn_release(conn_table_t *ct, int idx);

/* Looks up an online CONTROL connection by username. Returns index, or -1. */
int conn_find_by_username(conn_table_t *ct, const char *name, size_t len);

/* Enqueues a full frame (header + payload) onto c's send queue.
 * Returns 0 on success, -1 if it would exceed SEND_QUEUE_MAX (caller
 * decides what to do, e.g. close a control conn, or let a data conn hit
 * the session-cancel path). */
int conn_enqueue_frame(conn_t *c, uint8_t type, uint8_t flags, uint8_t rwnd,
                        uint32_t transfer_id, uint32_t chunk_id,
                        const uint8_t *payload, size_t len);

/* Enqueues a raw, already-framed buffer verbatim (used by session relay,
 * so CRC/rwnd bytes are forwarded unmodified per SPEC 3.3). */
int conn_enqueue_raw(conn_t *c, const uint8_t *frame_bytes, size_t len);

/* Makes one best-effort attempt to send() whatever is currently queued for
 * c, right now, synchronously. Used so a just-enqueued session-final OK/
 * ERR/ABORT has a chance to actually leave the socket before the data
 * channels of the very same session get closed a moment later -- closing
 * those is otherwise immediate (session_teardown doesn't wait for a poll
 * cycle), while a merely-enqueued control frame would otherwise sit
 * unsent until the next poll() iteration, so the data channels' FIN could
 * reach the peer before its own control message does. Never blocks. */
void conn_try_flush(conn_t *c);

#endif
