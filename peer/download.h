/* peer/download.h — sink (download) session: slots, writer-thread
 * handoff, ACK/NACK/REQ_RANGE, missing-chunk detection, finalization
 * (SPEC 7.6, 7.7, 7.8).
 */
#ifndef PEER_DOWNLOAD_H
#define PEER_DOWNLOAD_H
#include "peer_ctx.h"

void download_init(peer_ctx_t *ctx);

/* CLI entry point: validates locally, records pending GET command. Actual
 * GET send is done via link_send_get from cli.c; this just checks no
 * download is already active and the filename is syntactically valid. */
int download_can_start(peer_ctx_t *ctx);

void download_on_get_ok(peer_ctx_t *ctx, uint32_t tid, const char *owner, size_t owner_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token);
void download_on_busy(peer_ctx_t *ctx, const char *owner, size_t owner_len);
void download_on_source_gone(peer_ctx_t *ctx, uint32_t tid);
void download_on_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code);
int download_owns_tid(peer_ctx_t *ctx, uint32_t tid);

int download_is_active(peer_ctx_t *ctx);
void download_cancel(peer_ctx_t *ctx); /* user 'cancel' command */
void download_collect_pollfds(peer_ctx_t *ctx, int (*add)(void *user, int fd, short events), void *user);
void download_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now);
void download_run_timers(peer_ctx_t *ctx, long now);
void download_on_tracker_lost(peer_ctx_t *ctx);
void download_print_status(peer_ctx_t *ctx);

#endif
