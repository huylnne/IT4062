/* peer/upload.h — source (upload) session: pread+SHA-256, N data
 * connections, chunk state machine, retransmission, cwnd (SPEC 7.5).
 */
#ifndef PEER_UPLOAD_H
#define PEER_UPLOAD_H
#include "peer_ctx.h"

void upload_init(peer_ctx_t *ctx);

/* Session-establishment / session-event hooks called by link.c when a
 * matching frame arrives on the control channel. */
void upload_on_send_req(peer_ctx_t *ctx, uint32_t tid, const char *requester, size_t requester_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token);
void upload_on_session_ok(peer_ctx_t *ctx, uint32_t tid);
void upload_on_session_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code);
void upload_on_abort(peer_ctx_t *ctx, uint32_t tid, uint16_t reason);
/* Called for any control-channel session event with this tid that doesn't
 * belong to an upload session, as a no-op fallthrough is fine too. */
int upload_owns_tid(peer_ctx_t *ctx, uint32_t tid);

/* Main-loop integration: populate pollfd wants, handle IO, run periodic
 * (retransmit timeout) checks, handle a data conn closing unexpectedly. */
int upload_count_active(peer_ctx_t *ctx);
void upload_collect_pollfds(peer_ctx_t *ctx, int (*add)(void *user, int fd, short events), void *user);
void upload_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now);
void upload_run_timers(peer_ctx_t *ctx, long now);
void upload_on_connect_progress(peer_ctx_t *ctx, long now);

#endif
