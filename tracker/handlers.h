/* tracker/handlers.h — Tracker context and control-channel command
 * dispatch (SPEC 7.2.1, 7.2.2), DATA_JOIN pairing and data relay
 * (SPEC 7.2.2 data-join / relay paragraphs), session cancel/abort/close
 * and backpressure (SPEC 7.2.3, 7.3).
 */
#ifndef TRACKER_HANDLERS_H
#define TRACKER_HANDLERS_H

#include "conn.h"
#include "catalog.h"
#include "session.h"

typedef struct {
    conn_table_t conns;
    catalog_t catalog;
    session_table_t sessions;
} tracker_ctx_t;

void tracker_ctx_init(tracker_ctx_t *ctx, int max_conn);

/* Dispatches one fully-received frame on a CONTROL (or NEW) connection.
 * conn_idx identifies the connection in ctx->conns. now is now_ms(). */
void handle_control_frame(tracker_ctx_t *ctx, int conn_idx,
                           const frame_header_t *hdr, const uint8_t *payload,
                           long now);

/* Dispatches one fully-received frame on a DATA connection (may still be
 * CONN_NEW if this is its first frame, which must be DATA_JOIN). */
void handle_data_frame(tracker_ctx_t *ctx, int conn_idx,
                        const frame_header_t *hdr, const uint8_t *payload,
                        long now);

/* Runs all periodic timeout checks (SPEC 7.1 step 4): partial frame,
 * control silence, DATA_JOIN_TIMEOUT, SESSION_IDLE_TIMEOUT, queue stall.
 * Also applies backpressure pause/unpause (SPEC 7.3). */
void tracker_run_timers(tracker_ctx_t *ctx, long now);

/* Cleans up a connection that has been marked pending_close and whose
 * send queue has drained (or grace period elapsed) -- SPEC 7.1.1. Closes
 * the fd and releases the slot. Caller iterates and calls this instead of
 * freeing directly during the main read/write pass. */
void tracker_finalize_close(tracker_ctx_t *ctx, int conn_idx, long now);

/* Begins closing conn_idx (SPEC 7.1.1): runs the "a conn was marked closed"
 * side effects (catalog cleanup, session SOURCE_GONE/ABORT/CHANNEL_LOST)
 * and marks it pending_close. Safe to call multiple times. */
void tracker_begin_close(tracker_ctx_t *ctx, int conn_idx, long now);

#endif
