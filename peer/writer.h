/* peer/writer.h — the download session's disk-writer thread. This is the
 * only file in the whole program that uses pthread/mutex (SPEC "Mỗi phiên
 * tải có đúng một luồng ghi đĩa chỉ chạy pwrite()").
 */
#ifndef PEER_WRITER_H
#define PEER_WRITER_H
#include "peer_ctx.h"

/* Starts the writer thread for session s (already has fd_file, slots[]
 * allocated). Returns 0 on success, -1 on error. */
int writer_start(download_session_t *s, const fault_opts_t *fault);

/* Signals the writer thread to exit and joins it. Safe to call even if
 * writer_start failed partway (checks s->writer_started elsewhere). */
void writer_stop(download_session_t *s);

/* Main thread: hands slot `slot` (already filled with chunk data) to the
 * writer thread for pwrite(). */
void writer_submit(download_session_t *s, int slot);

/* Main thread, called after the wake pipe signals activity: drains all
 * available write results, updating chunk_state/used/received_count.
 * Sets *io_error to 1 if any pwrite failed (caller must abort the
 * session with FILE_IO); otherwise leaves it unchanged. */
void writer_drain_results(download_session_t *s);
int writer_had_io_error(download_session_t *s);

#endif
