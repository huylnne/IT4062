/* tracker/session.h — transfer sessions: open (GET), DATA_JOIN pairing,
 * data relay, backpressure, cancel/abort/close (SPEC 7.2, 7.3).
 */
#ifndef TRACKER_SESSION_H
#define TRACKER_SESSION_H

#include <stdint.h>
#include "protocol.h"
#include "conn.h"
#include "catalog.h"

typedef enum { SESSION_FREE = 0, SESSION_OPENING, SESSION_ACTIVE } session_state_t;

typedef struct {
    int in_use;
    uint32_t transfer_id;
    session_state_t state;

    int conn_a;      /* CONTROL conn index of downloader */
    int conn_b;      /* CONTROL conn index of source */
    char requester[USER_MAX_LEN + 1];
    int requester_len;
    char owner[USER_MAX_LEN + 1];
    int owner_len;
    char filename[NAME_MAX_LEN + 1];
    int filename_len;
    uint64_t size;
    uint32_t total_chunks;
    int streams; /* N */
    uint32_t token_a, token_b;

    int data_a[MAX_STREAMS]; /* conn index, -1 if not yet joined */
    int data_b[MAX_STREAMS];
    int channels_matched;

    long created_at_ms;
    long last_relay_ms;

    /* Grace period after a data conn closes gracefully (SPEC 7.6 step 4
     * closes data channels right after sending the final OK/ERR on the
     * control channel -- that control message can race the data channels'
     * own EOF across separate TCP connections). Give the control message
     * a short window to arrive and close the session normally before
     * escalating to CHANNEL_LOST. */
    int data_closed_pending;
    long data_closed_grace_until_ms;
} session_t;

typedef struct {
    session_t sessions[MAX_SESSIONS];
    uint32_t next_transfer_id;
} session_table_t;

/* Zeroes the table, seeds next_transfer_id to 1 (0 is reserved as "no
 * session"), and marks every data_a/data_b slot as unjoined (-1). */
void session_table_init(session_table_t *st);

/* Counts ACTIVE+OPENING sessions where conn_b == source_conn (SESSIONS_PER_SOURCE). */
int session_count_for_source(session_table_t *st, int source_conn);

/* Returns 1 if conn_idx (as A) has any OPENING/ACTIVE session (BUSY_DOWNLOAD check). */
int session_downloader_busy(session_table_t *st, int conn_idx);

/* Allocates a new OPENING session. Returns its index, or -1 if full. */
int session_alloc(session_table_t *st, long now_ms);

/* Finds a session by transfer_id. Returns index, or -1. */
int session_find(session_table_t *st, uint32_t tid);

/* Releases the session slot (does not touch conns). */
void session_release(session_table_t *st, int idx);

#endif
