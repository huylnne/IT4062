/* tracker/session.c — see session.h. The actual DATA_JOIN handling, relay
 * and timeout/backpressure logic live in tracker/handlers.c and main.c
 * since they need access to the connection table and poll state; this
 * file only owns the session table itself.
 */
#include "session.h"
#include <string.h>

void session_table_init(session_table_t *st) {
    memset(st, 0, sizeof *st);
    st->next_transfer_id = 1;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        for (int c = 0; c < MAX_STREAMS; c++) {
            st->sessions[i].data_a[c] = -1;
            st->sessions[i].data_b[c] = -1;
        }
    }
}

/* Used when handling GET to enforce SESSIONS_PER_SOURCE: counts only
 * sessions still in progress (OPENING or ACTIVE), not freed ones, where
 * source_conn is serving as the source side (conn_b). */
int session_count_for_source(session_table_t *st, int source_conn) {
    int n = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &st->sessions[i];
        if (s->in_use && (s->state == SESSION_OPENING || s->state == SESSION_ACTIVE) &&
            s->conn_b == source_conn) {
            n++;
        }
    }
    return n;
}

/* Used when handling GET to enforce the one-concurrent-download-per-peer
 * rule (BUSY_DOWNLOAD): true if conn_idx is already the downloader (conn_a)
 * of some in-progress session. */
int session_downloader_busy(session_table_t *st, int conn_idx) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &st->sessions[i];
        if (s->in_use && (s->state == SESSION_OPENING || s->state == SESSION_ACTIVE) &&
            s->conn_a == conn_idx) {
            return 1;
        }
    }
    return 0;
}

/* Finds a free slot, assigns it a fresh unique transfer_id, and sets state
 * to SESSION_OPENING (waiting for both data channels to DATA_JOIN). Caller
 * (GET handling) then fills in requester/owner/filename/size/etc. Returns
 * -1 if MAX_SESSIONS are all in use. */
int session_alloc(session_table_t *st, long now_ms) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!st->sessions[i].in_use) {
            session_t *s = &st->sessions[i];
            memset(s, 0, sizeof *s);
            s->in_use = 1;
            s->state = SESSION_OPENING;
            s->transfer_id = st->next_transfer_id++;
            if (st->next_transfer_id == 0) st->next_transfer_id = 1; /* wrap guard */
            s->created_at_ms = now_ms;
            s->last_relay_ms = now_ms;
            for (int c = 0; c < MAX_STREAMS; c++) { s->data_a[c] = -1; s->data_b[c] = -1; }
            return i;
        }
    }
    return -1;
}

/* Looks up a session by the transfer_id a DATA_JOIN (or other session-
 * scoped frame) carries. tid 0 is reserved/invalid and always misses. */
int session_find(session_table_t *st, uint32_t tid) {
    if (tid == 0) return -1;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (st->sessions[i].in_use && st->sessions[i].transfer_id == tid) return i;
    }
    return -1;
}

/* Frees a session slot for reuse once a transfer completes, errors out, or
 * is aborted. Only resets the session_t itself; closing/detaching the
 * associated data/control conns is the caller's responsibility. */
void session_release(session_table_t *st, int idx) {
    memset(&st->sessions[idx], 0, sizeof st->sessions[idx]);
    for (int c = 0; c < MAX_STREAMS; c++) {
        st->sessions[idx].data_a[c] = -1;
        st->sessions[idx].data_b[c] = -1;
    }
}
