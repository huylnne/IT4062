/* peer/link.h — the Peer's Tracker control-channel link: JOIN, the
 * pending-command FIFO, PING/PONG, disconnect detection and reconnect
 * with backoff (SPEC 7.4, 7.10).
 */
#ifndef PEER_LINK_H
#define PEER_LINK_H
#include "peer_ctx.h"

/* Parses HOST:PORT into link fields. Returns 0 on success, -1 on bad format. */
int link_parse_tracker_addr(link_ctx_t *lk, const char *hostport);

void link_init(link_ctx_t *lk, const char *username);

/* Blocking-ish first connect attempt used only at startup (SPEC 7.10
 * "Khởi động lần đầu"): tries connect+JOIN within CONNECT_TIMEOUT, waiting
 * synchronously (the rest of the program has not started yet). Returns 0
 * on success (state becomes READY), -1 on failure (caller must print to
 * stderr and exit(1)). */
int link_initial_connect(peer_ctx_t *ctx);

/* Non-blocking variants used by the main loop once running. */
void link_begin_connect(peer_ctx_t *ctx, long now);
int link_want_pollout(const link_ctx_t *lk);

/* Call when poll() reports the link fd readable/writable/error. */
void link_on_readable(peer_ctx_t *ctx, long now);
void link_on_writable(peer_ctx_t *ctx, long now);
void link_on_error(peer_ctx_t *ctx, long now);

/* Runs periodic checks: PING interval, PEER_SILENCE_TIMEOUT, reconnect
 * backoff due. Call every PEER_TICK. */
void link_run_timers(peer_ctx_t *ctx, long now);

/* Tears the link down (TRACKER_LOST path, SPEC 7.10) and schedules a
 * reconnect attempt. */
void link_handle_disconnect(peer_ctx_t *ctx, long now);

/* ---- command senders: each enqueues the request frame and pushes a
 * pending_cmd_t so the reply can be matched to the right CLI output. ---- */
int link_send_join(peer_ctx_t *ctx);
int link_send_quit(peer_ctx_t *ctx);
int link_send_share(peer_ctx_t *ctx, const char *path, const char *filename,
                     size_t filename_len, uint64_t size);
int link_send_unshare(peer_ctx_t *ctx, const char *filename, size_t filename_len);
int link_send_list(peer_ctx_t *ctx);
int link_send_search(peer_ctx_t *ctx, const char *keyword, size_t keyword_len);
int link_send_get(peer_ctx_t *ctx, const char *owner, size_t owner_len,
                   const char *filename, size_t filename_len, uint8_t streams);
int link_send_cancel(peer_ctx_t *ctx, uint32_t tid);
/* Sends a raw control frame (used by download/upload for OK/ERR/CANCEL on
 * an active session, and by main.c for session-scoped frames). */
int link_send_frame(peer_ctx_t *ctx, uint8_t type, uint8_t flags,
                     uint32_t tid, const uint8_t *payload, size_t len);

/* Blocks (bounded by timeout_ms) until the control link's send queue has
 * fully drained to the socket, or the link dies. Used right before a
 * download/upload session closes its *data* channels, so a final OK/ERR
 * on the control channel has a much better chance of reaching the Tracker
 * before the data channels' EOF does (SPEC 7.6 step 4 / 7.8): the Tracker
 * would otherwise sometimes see the data-channel close first and mistake
 * a clean finish for CHANNEL_LOST. This is a best-effort mitigation, not
 * a protocol guarantee -- see NOTES.md. */
void link_flush_blocking(peer_ctx_t *ctx, int timeout_ms);

#endif
