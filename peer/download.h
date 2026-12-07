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

/* Tracker approved the GET: create and start the download session (data
 * connections, writer thread, chunk/slot bookkeeping). */
void download_on_get_ok(peer_ctx_t *ctx, uint32_t tid, const char *owner, size_t owner_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token);
void download_on_busy(peer_ctx_t *ctx, const char *owner, size_t owner_len);
/* Source peer disconnected mid-transfer (Tracker-reported); fails the
 * session matching tid. */
void download_on_source_gone(peer_ctx_t *ctx, uint32_t tid);
/* Control-channel ERR for tid; fails the session with the named error code. */
void download_on_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code);
int download_owns_tid(peer_ctx_t *ctx, uint32_t tid);

int download_is_active(peer_ctx_t *ctx);
void download_cancel(peer_ctx_t *ctx); /* user 'cancel' command */
/* Registers active data-channel fds (and the writer thread's wake pipe)
 * with the caller's poll set via add(). */
void download_collect_pollfds(peer_ctx_t *ctx, int (*add)(void *user, int fd, short events), void *user);
/* Dispatches a poll()-reported event (readable/writable) on fd to the
 * download module; no-op if fd doesn't belong to the active session. */
void download_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now);
/* Periodic tick: CHANNEL_LOST grace period, delayed-frame flush
 * (--fault-delay), throttled PROGRESS line. Call every PEER_TICK. */
void download_run_timers(peer_ctx_t *ctx, long now);
/* Control link to the Tracker died; fail any active download (can't be
 * completed without the Tracker). */
void download_on_tracker_lost(peer_ctx_t *ctx);
void download_print_status(peer_ctx_t *ctx);

#endif
