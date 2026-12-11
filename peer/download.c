/* peer/download.c — sink (download) session: SPEC 7.6 (slots, writer
 * thread hookup, ACK/NACK/REQ_RANGE, finalization), 7.7 (missing-chunk
 * detection), 7.8 (cancel / failure paths).
 */
#include "download.h"
#include "writer.h"
#include "link.h"
#include "validate.h"
#include "crc32.h"
#include "sha256.h"
#include "cipher.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>

/* Creates dir if it doesn't already exist; used to ensure the download
 * directory exists before creating the .part file. Ignores errors other
 * than "already exists" -- the subsequent open() will fail loudly anyway. */
static void mkdir_if_missing(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0) return;
    mkdir(dir, 0755);
}

/* Resets download state at peer startup. */
void download_init(peer_ctx_t *ctx) {
    memset(&ctx->download, 0, sizeof ctx->download);
    ctx->download_active = 0;
}

int download_can_start(peer_ctx_t *ctx) {
    return !ctx->download_active;
}

int download_is_active(peer_ctx_t *ctx) { return ctx->download_active; }

/* True iff there is an active download session and it matches tid; used by
 * link.c to route an incoming control-channel frame (OK/ERR/SOURCE_GONE) to
 * the download module rather than the upload module. */
int download_owns_tid(peer_ctx_t *ctx, uint32_t tid) {
    return ctx->download_active && ctx->download.tid == tid;
}

/* Opens a non-blocking TCP connection to the Tracker's data port for one
 * download channel/stream. Accepts either a dotted IPv4 address or a
 * hostname (resolved via gethostbyname). Returns the socket fd (possibly
 * still completing asynchronously, i.e. connect() returned EINPROGRESS) or
 * -1 on failure. */
static int connect_data(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    set_nonblocking(fd);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct sockaddr_in addr; memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET; addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        struct hostent *he = gethostbyname(host);
        if (!he || he->h_length != 4) { close(fd); return -1; }
        memcpy(&addr.sin_addr, he->h_addr, 4);
    }
    int r = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (r == 0 || (r < 0 && errno == EINPROGRESS)) return fd;
    close(fd);
    return -1;
}

/* Builds a frame header for one data channel and appends header+payload to
 * its outgoing byte queue (sendq); the actual socket write happens later in
 * service_channel_writable. Computes the CRC32 over the payload here so
 * every call site doesn't have to. */
static void enqueue_ch_frame(download_channel_t *ch, uint8_t type, uint8_t flags,
                             uint8_t rwnd, uint32_t tid, uint32_t cid,
                             const uint8_t *payload, size_t len) {
    uint8_t hdrbuf[HEADER_LEN];
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = type; h.flags = flags;
    h.rwnd = rwnd; h.transfer_id = tid; h.chunk_id = cid; h.length = (uint32_t)len;
    h.crc32 = len ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, hdrbuf);
    bq_append(&ch->sendq, hdrbuf, HEADER_LEN);
    if (len) bq_append(&ch->sendq, payload, len);
}

/* ACK/NACK/REQ_RANGE go through here so --fault-delay (SPEC 8.3) can hold
 * them back; DATA_JOIN does not use this (it must go out immediately). */
static void send_ctrl_frame(peer_ctx_t *ctx, download_session_t *s, int c,
                             uint8_t type, uint8_t flags, uint8_t rwnd,
                             uint32_t cid, const uint8_t *payload, size_t len) {
    int cap = (int)(sizeof(s->delayed) / sizeof(s->delayed[0]));
    if (ctx->fault.fault_delay_ms > 0 && s->delayed_count < cap) {
        int i = s->delayed_count++;
        s->delayed[i].channel = c;
        s->delayed[i].type = type;
        s->delayed[i].flags = flags;
        s->delayed[i].rwnd = rwnd;
        s->delayed[i].cid = cid;
        size_t clamped = len > sizeof(s->delayed[i].payload) ? sizeof(s->delayed[i].payload) : len;
        s->delayed[i].len = clamped;
        if (clamped) memcpy(s->delayed[i].payload, payload, clamped);
        s->delayed[i].release_at_ms = now_ms() + ctx->fault.fault_delay_ms;
        return;
    }
    enqueue_ch_frame(&s->ch[c], type, flags, rwnd, s->tid, cid, payload, len);
}

/* Releases any delayed ACK/NACK/REQ_RANGE frames whose hold time is up. */
static void flush_delayed_frames(download_session_t *s, long now) {
    int i = 0;
    while (i < s->delayed_count) {
        if (now >= s->delayed[i].release_at_ms) {
            enqueue_ch_frame(&s->ch[s->delayed[i].channel], s->delayed[i].type,
                              s->delayed[i].flags, s->delayed[i].rwnd, s->tid,
                              s->delayed[i].cid,
                              s->delayed[i].len ? s->delayed[i].payload : NULL,
                              s->delayed[i].len);
            s->delayed[i] = s->delayed[s->delayed_count - 1];
            s->delayed_count--;
        } else {
            i++;
        }
    }
}

/* Per-channel receive-window quota: total slot budget (RWND_SLOTS) is
 * split evenly across the streams of this download. */
static int quota_for(download_session_t *s) { return RWND_SLOTS / s->streams; }

/* Shuts down an active download session: flushes any last control-channel
 * frame, stops the writer thread, closes all data-channel sockets and the
 * output file, frees per-session buffers, and clears download_active so a
 * new "get" can start. If delete_part is set the partial .part file is
 * removed (failure/cancel paths); on success the caller has already
 * renamed/linked it to its final name before calling teardown. */
static void teardown(peer_ctx_t *ctx, int delete_part) {
    download_session_t *s = &ctx->download;
    /* Best-effort: give a just-queued OK/ERR a head start over the data
     * channels' EOF, see link_flush_blocking's doc comment. */
    link_flush_blocking(ctx, 200);
    if (s->writer_started) {
        writer_stop(s);
        s->writer_started = 0;
    }
    for (int c = 0; c < s->streams; c++) {
        if (s->ch[c].fd >= 0) { close(s->ch[c].fd); s->ch[c].fd = -1; }
        bq_free(&s->ch[c].sendq);
    }
    if (s->fd_file >= 0) { close(s->fd_file); s->fd_file = -1; }
    if (delete_part && s->part_path[0]) unlink(s->part_path);
    free(s->chunk_state);
    free(s->slots);
    ctx->download_active = 0;
}

/* Prints the final STATS line (chunk counts, NACK/REQ_RANGE/dup counters,
 * min advertised RWND, peak slots in use) for diagnostics; emitted on every
 * terminal outcome (success, failure, cancel). */
static void print_stats(download_session_t *s) {
    int max_used = s->max_used_slots_seen;
    printf("STATS role=sink tid=%u chunks=%u nack=%ld req_range=%ld dup=%ld rwnd_min=%d max_used_slots=%d\n",
           s->tid, s->total_chunks, s->nack_count, s->req_range_count, s->dup_count,
           s->rwnd_min, max_used);
}

/* Common terminal-failure path: prints stats + a FAILED line with the given
 * reason string, then tears the session down and deletes the partial file. */
static void fail_download(peer_ctx_t *ctx, const char *reason) {
    download_session_t *s = &ctx->download;
    char namebuf[NAME_MAX_LEN + 1];
    snprintf(namebuf, sizeof namebuf, "%.*s", s->filename_len, s->filename);
    print_stats(s);
    printf("FAILED name=%s reason=%s\n", namebuf, reason);
    teardown(ctx, 1);
}

/* A data channel just failed. Don't report CHANNEL_LOST immediately: give
 * the control link a brief window to notice "the Tracker is gone" on its
 * own and report TRACKER_LOST instead, since both are the same underlying
 * event when the whole Tracker process dies, and SPEC 10.3 expects
 * TRACKER_LOST to win that race. See peer_ctx.h's doc comment. */
static void request_channel_lost(peer_ctx_t *ctx) {
    download_session_t *s = &ctx->download;
    if (s->channel_lost_pending) return;
    s->channel_lost_pending = 1;
    s->channel_lost_grace_until_ms = now_ms() + 200;
}

/* Called when the Tracker replies GET_OK to a pending "get" command: this
 * is where the actual download session is created. Re-validates size/
 * total_chunks/streams against protocol invariants (defense in depth -- the
 * Tracker should already guarantee these), creates/truncates the .part
 * file to the final size (so later chunk writes are pwrite-at-offset with
 * no file-size races), allocates per-chunk state and the receive-window
 * slot pool, opens one TCP data connection per stream (connect_data, may
 * still be in progress), and starts the async writer thread (writer.c)
 * that persists completed chunks to disk off the main poll loop. */
void download_on_get_ok(peer_ctx_t *ctx, uint32_t tid, const char *owner, size_t owner_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token) {
    if (!validate_filesize(size) || chunk_count_for_size(size) != total_chunks ||
        !(streams == 1 || streams == 2 || streams == 4 || streams == 8)) {
        uint8_t buf[2]; put_u16(buf, ERR_BAD_FRAME);
        link_send_frame(ctx, MSG_ERR, 0, tid, buf, 2);
        printf("FAILED name=%.*s reason=BAD_FRAME\n", (int)filename_len, filename);
        return;
    }

    download_session_t *s = &ctx->download;
    memset(s, 0, sizeof *s);
    s->tid = tid;
    memcpy(s->owner, owner, owner_len); s->owner_len = (int)owner_len;
    memcpy(s->filename, filename, filename_len); s->filename_len = (int)filename_len;
    s->size = size; s->total_chunks = total_chunks; s->streams = streams; s->token = token;

    mkdir_if_missing(ctx->dl_dir);
    snprintf(s->part_path, sizeof s->part_path, "%s/%.*s.part", ctx->dl_dir, (int)filename_len, filename);
    s->fd_file = open(s->part_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (s->fd_file < 0 || ftruncate(s->fd_file, (off_t)size) != 0) {
        uint8_t buf[2]; put_u16(buf, ERR_FILE_IO);
        link_send_frame(ctx, MSG_ERR, 0, tid, buf, 2);
        if (s->fd_file >= 0) close(s->fd_file);
        printf("FAILED name=%.*s reason=FILE_IO\n", (int)filename_len, filename);
        return;
    }

    s->chunk_state = calloc(total_chunks, 1); /* DL_MISSING == 0 */
    s->slots = calloc((size_t)RWND_SLOTS, sizeof *s->slots);
    if (!s->chunk_state || !s->slots) {
        close(s->fd_file); s->fd_file = -1;
        unlink(s->part_path);
        printf("FAILED name=%.*s reason=FILE_IO\n", (int)filename_len, filename);
        return;
    }
    s->rwnd_min = RWND_SLOTS;

    for (int c = 0; c < streams; c++) {
        s->ch[c].next_expected = (uint32_t)c;
        s->ch[c].quota = quota_for(s);
        bq_init(&s->ch[c].sendq);
        recvbuf_init(&s->ch[c].rb);
        s->ch[c].fd = connect_data(ctx->link.tracker_host, ctx->link.tracker_port);
        s->ch[c].connecting = (s->ch[c].fd >= 0);
    }

    if (writer_start(s, &ctx->fault) != 0) {
        teardown(ctx, 1);
        printf("FAILED name=%.*s reason=FILE_IO\n", (int)filename_len, filename);
        return;
    }

    ctx->download_active = 1;
    s->started_ms = now_ms();
    s->last_progress_print_ms = s->started_ms;
    printf("GET_STARTED tid=%u name=%.*s size=%llu chunks=%u streams=%u\n",
           tid, (int)filename_len, filename, (unsigned long long)size, total_chunks, streams);
}

/* Tracker reported the upload source peer disconnected mid-transfer; abort
 * the download (only if it's the session this tid refers to). */
void download_on_source_gone(peer_ctx_t *ctx, uint32_t tid) {
    if (!download_owns_tid(ctx, tid)) return;
    fail_download(ctx, "SOURCE_GONE");
}

/* Tracker (or source peer, relayed) sent a control-channel ERR for this
 * download's transfer id; map the error code to its name and fail. */
void download_on_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code) {
    if (!download_owns_tid(ctx, tid)) return;
    fail_download(ctx, err_code_name(code));
}

/* User-initiated "cancel": notifies the Tracker/source via a CANCEL control
 * frame, prints stats + CANCELLED, and tears the session down. */
void download_cancel(peer_ctx_t *ctx) {
    if (!ctx->download_active) return;
    download_session_t *s = &ctx->download;
    uint32_t tid = s->tid;
    char namebuf[NAME_MAX_LEN + 1];
    snprintf(namebuf, sizeof namebuf, "%.*s", s->filename_len, s->filename);
    link_send_frame(ctx, MSG_CANCEL, 0, tid, NULL, 0);
    print_stats(s);
    printf("CANCELLED name=%s\n", namebuf);
    teardown(ctx, 1);
}

/* Called by link.c when the control connection to the Tracker is lost;
 * any in-progress download cannot be completed (no way to get GET_OK/OK/
 * ERR acknowledged or new sessions authorized), so fail it. */
void download_on_tracker_lost(peer_ctx_t *ctx) {
    if (!ctx->download_active) return;
    fail_download(ctx, "TRACKER_LOST");
}

/* Scans channel c's chunk_state for runs of still-DL_MISSING chunks between
 * its previous next_expected cursor and the just-received chunk k, and
 * fires a MSG_REQ_RANGE for each contiguous run so the source retransmits
 * them proactively (SPEC 7.7) rather than waiting for a timeout. This is
 * the peer-side loss-recovery mechanism: because chunks on one channel are
 * interleaved with stride == streams, "missing" here means an earlier
 * chunk on this same channel never arrived before a later one did. Marks
 * requested chunks DL_REQUESTED so they aren't re-requested on the next
 * call, and advances next_expected past k. */
static void missing_detect(peer_ctx_t *ctx, download_session_t *s, int c, uint32_t k) {
    download_channel_t *ch = &s->ch[c];
    if (k < ch->next_expected) return;
    uint32_t m = ch->next_expected;
    int in_run = 0; uint32_t rf = 0, rl = 0;
    while (m < k) {
        if (s->chunk_state[m] == DL_MISSING) {
            if (!in_run) { in_run = 1; rf = m; rl = m; } else rl = m;
        } else if (in_run) {
            uint8_t buf[4+4+2];
            put_u32(buf, rf); put_u32(buf+4, rl); put_u16(buf+8, (uint16_t)s->streams);
            send_ctrl_frame(ctx, s, c, MSG_REQ_RANGE, 0, (uint8_t)(ch->quota - ch->used),
                             rf, buf, 10);
            s->req_range_count++;
            for (uint32_t x = rf; x <= rl; x += (uint32_t)s->streams) s->chunk_state[x] = DL_REQUESTED;
            in_run = 0;
        }
        m += (uint32_t)s->streams;
    }
    if (in_run) {
        uint8_t buf[4+4+2];
        put_u32(buf, rf); put_u32(buf+4, rl); put_u16(buf+8, (uint16_t)s->streams);
        send_ctrl_frame(ctx, s, c, MSG_REQ_RANGE, 0, (uint8_t)(ch->quota - ch->used),
                         rf, buf, 10);
        s->req_range_count++;
        for (uint32_t x = rf; x <= rl; x += (uint32_t)s->streams) s->chunk_state[x] = DL_REQUESTED;
    }
    ch->next_expected = k + (uint32_t)s->streams;
}

/* All chunks received and all channels reported MSG_DONE: verifies file
 * integrity by re-reading the completed .part file and comparing its
 * SHA-256 against the hash the source sent in DONE (ch[0].done_hash; all
 * channels' DONE hashes are checked equal to each other in
 * handle_channel_frame before this runs). On mismatch or I/O error, reports
 * ERR_HASH_MISMATCH back to the source and fails the download. On success,
 * atomically publishes the file under a non-overwriting final name (hard
 * link + unlink of the .part, retrying with a numeric suffix on collision,
 * SPEC 7.6), acks MSG_OK to the source, and prints the DOWNLOADED summary
 * line with the verified hash. */
static void finalize_success(peer_ctx_t *ctx) {
    download_session_t *s = &ctx->download;
    if (fsync(s->fd_file) != 0) { /* best effort */ }
    close(s->fd_file); s->fd_file = -1;

    uint8_t expect_hash[32];
    memcpy(expect_hash, s->ch[0].done_hash, 32);

    int rf = open(s->part_path, O_RDONLY);
    sha256_ctx_t hctx; sha256_init(&hctx);
    int io_ok = (rf >= 0);
    if (rf >= 0) {
        uint8_t buf[65536]; ssize_t n;
        while ((n = read(rf, buf, sizeof buf)) > 0) sha256_update(&hctx, buf, (size_t)n);
        if (n < 0) io_ok = 0;
        close(rf);
    }
    uint8_t digest[32]; sha256_final(&hctx, digest);

    char namebuf[NAME_MAX_LEN + 1];
    snprintf(namebuf, sizeof namebuf, "%.*s", s->filename_len, s->filename);

    if (!io_ok || memcmp(digest, expect_hash, 32) != 0) {
        uint8_t buf[2]; put_u16(buf, ERR_HASH_MISMATCH);
        link_send_frame(ctx, MSG_ERR, 0, s->tid, buf, 2);
        print_stats(s);
        printf("FAILED name=%s reason=HASH_MISMATCH\n", namebuf);
        teardown(ctx, 1);
        return;
    }

    /* non-overwriting final name (SPEC 7.6) */
    char finalname[NAME_MAX_LEN + 16];
    char finalpath[sizeof(ctx->dl_dir) + sizeof(finalname) + 2];
    int n = 0;
    for (;; n++) {
        if (make_candidate_name(namebuf, strlen(namebuf), n, finalname, sizeof finalname) != 0) break;
        snprintf(finalpath, sizeof finalpath, "%s/%s", ctx->dl_dir, finalname);
        if (link(s->part_path, finalpath) == 0) { unlink(s->part_path); break; }
        if (errno != EEXIST) { snprintf(finalpath, sizeof finalpath, "%s", s->part_path); break; }
    }

    char hex[65]; sha256_to_hex(digest, hex);
    link_send_frame(ctx, MSG_OK, 0, s->tid, NULL, 0);
    print_stats(s);
    printf("DOWNLOADED name=%s as=%s bytes=%llu sha256=%s\n",
           namebuf, finalname, (unsigned long long)s->size, hex);
    teardown(ctx, 0);
}

/* Checks whether the download is actually finished -- every chunk written
 * and a MSG_DONE seen on every channel -- and if so finalizes it. Called
 * after writer results are drained and after each DONE frame, since either
 * event alone can be the "last piece". */
static void check_completion(peer_ctx_t *ctx) {
    download_session_t *s = &ctx->download;
    if (s->received_count != s->total_chunks) return;
    for (int c = 0; c < s->streams; c++) if (!s->ch[c].done_received) return;
    finalize_success(ctx);
}

/* Once every channel has sent its MSG_DONE (meaning the source believes it
 * has sent all chunks on that channel), do one final sweep of the whole
 * chunk range per channel for any still-DL_MISSING chunks and REQ_RANGE
 * them. This catches chunks lost such that missing_detect's "gap before a
 * later arrival" logic never triggered (e.g. the very last chunks on a
 * channel were dropped, so there was no later arrival to detect the gap). */
static void on_all_done_scan_missing(peer_ctx_t *ctx, download_session_t *s) {
    for (int c = 0; c < s->streams; c++) {
        download_channel_t *ch = &s->ch[c];
        uint32_t m = (uint32_t)c;
        int in_run = 0; uint32_t rf = 0, rl = 0;
        while (m < s->total_chunks) {
            if (s->chunk_state[m] == DL_MISSING) {
                if (!in_run) { in_run = 1; rf = m; rl = m; } else rl = m;
            } else if (in_run) {
                uint8_t buf[10];
                put_u32(buf, rf); put_u32(buf+4, rl); put_u16(buf+8, (uint16_t)s->streams);
                send_ctrl_frame(ctx, s, c, MSG_REQ_RANGE, 0, (uint8_t)(ch->quota - ch->used), rf, buf, 10);
                s->req_range_count++;
                for (uint32_t x = rf; x <= rl; x += (uint32_t)s->streams) s->chunk_state[x] = DL_REQUESTED;
                in_run = 0;
            }
            m += (uint32_t)s->streams;
        }
        if (in_run) {
            uint8_t buf[10];
            put_u32(buf, rf); put_u32(buf+4, rl); put_u16(buf+8, (uint16_t)s->streams);
            send_ctrl_frame(ctx, s, c, MSG_REQ_RANGE, 0, (uint8_t)(ch->quota - ch->used), rf, buf, 10);
            s->req_range_count++;
            for (uint32_t x = rf; x <= rl; x += (uint32_t)s->streams) s->chunk_state[x] = DL_REQUESTED;
        }
    }
}

/* Dispatches one decoded frame received on data channel c:
 *  - MSG_OK: marks DATA_JOIN accepted (channel usable for chunk transfer).
 *  - MSG_ERR: treated as the channel dying (see request_channel_lost).
 *  - MSG_DONE: source finished sending on this channel; carries the whole
 *    file's SHA-256 so all channels' copies can be cross-checked equal
 *    before trusting it in finalize_success.
 *  - MSG_CHUNK: validates chunk id belongs to this channel (stride ==
 *    streams) and has the expected length and CRC32, enforces the receive
 *    window (quota - used, i.e. flow control/RWND per SPEC 7.6), stores the
 *    payload into a free slot and hands it to the writer thread
 *    (writer_submit) rather than writing synchronously, ACKs with the
 *    freshly updated RWND, and triggers missing_detect for gap recovery.
 *    NACKs (bad length/CRC/no free slot) ask the source to resend; a
 *    duplicate of an already-written/in-flight chunk is just re-ACKed. */
static void handle_channel_frame(peer_ctx_t *ctx, int c, const frame_header_t *hdr, const uint8_t *payload) {
    download_session_t *s = &ctx->download;
    download_channel_t *ch = &s->ch[c];

    if (hdr->type == MSG_OK) { ch->joined = 1; return; }
    if (hdr->type == MSG_ERR) { request_channel_lost(ctx); return; }

    if (hdr->type == MSG_DONE) {
        if (hdr->chunk_id != s->total_chunks || hdr->length != 32) return;
        if (ch->done_received && memcmp(ch->done_hash, payload, 32) != 0) {
            fail_download(ctx, "HASH_MISMATCH");
            return;
        }
        if (!ch->done_received) {
            memcpy(ch->done_hash, payload, 32);
            ch->done_received = 1;
            int all = 1;
            for (int i = 0; i < s->streams; i++) if (!s->ch[i].done_received) all = 0;
            if (all) on_all_done_scan_missing(ctx, s);
        }
        check_completion(ctx);
        return;
    }
    if (hdr->type != MSG_CHUNK) return;

    uint32_t k = hdr->chunk_id;
    if (k >= s->total_chunks || (k % (uint32_t)s->streams) != (uint32_t)c) return;
    uint32_t expect_len = (k == s->total_chunks - 1) ?
        (uint32_t)(s->size - (uint64_t)(s->total_chunks - 1) * CHUNK_SIZE) : CHUNK_SIZE;
    if (hdr->length != expect_len) {
        send_ctrl_frame(ctx, s, c, MSG_NACK, 0, (uint8_t)(ch->quota - ch->used), k,
                         (const uint8_t[]){NACK_BAD_LENGTH}, 1);
        s->nack_count++;
        return;
    }
    /* Decrypt into a local copy before anything else (crc32 check
     * included): the sender's crc32 always covers the plaintext (see
     * upload.c), so with --key set the wire bytes are ciphertext and must
     * be turned back into plaintext first. A plain uint8_t[] copy is used
     * instead of decrypting `payload` in place, since it points straight
     * into the channel's read buffer. No-op (data points at payload
     * unchanged) when no --key was given. */
    uint8_t plain[CHUNK_SIZE];
    const uint8_t *data = payload;
    if (ctx->data_key_len > 0) {
        memcpy(plain, payload, hdr->length);
        cipher_xor(ctx->data_key, ctx->data_key_len, hdr->transfer_id, k, plain, hdr->length);
        data = plain;
    }
    uint32_t actual_crc = crc32_compute(data, hdr->length);
    if (actual_crc != hdr->crc32) {
        send_ctrl_frame(ctx, s, c, MSG_NACK, 0, (uint8_t)(ch->quota - ch->used), k,
                         (const uint8_t[]){NACK_BAD_CRC}, 1);
        s->nack_count++;
        if (s->chunk_state[k] == DL_MISSING) s->chunk_state[k] = DL_REQUESTED;
        missing_detect(ctx, s, c, k);
        return;
    }
    if (s->chunk_state[k] == DL_WRITING || s->chunk_state[k] == DL_RECEIVED) {
        s->dup_count++;
        send_ctrl_frame(ctx, s, c, MSG_ACK, 0, (uint8_t)(ch->quota - ch->used), k, NULL, 0);
        return;
    }
    if (ch->used >= ch->quota) {
        send_ctrl_frame(ctx, s, c, MSG_NACK, 0, (uint8_t)(ch->quota - ch->used), k,
                         (const uint8_t[]){NACK_NO_SLOT}, 1);
        s->nack_count++;
        return;
    }
    int base = c * (RWND_SLOTS / s->streams);
    int slot = -1;
    for (int i = base; i < base + ch->quota; i++) if (!s->slots[i].used) { slot = i; break; }
    if (slot < 0) { /* shouldn't happen if used<quota */ return; }
    memcpy(s->slots[slot].buf, data, hdr->length);
    s->slots[slot].len = hdr->length;
    s->slots[slot].chunk = k;
    s->slots[slot].used = 1;
    s->chunk_state[k] = DL_WRITING;
    ch->used++;
    if (ch->used > s->max_used_slots_seen) s->max_used_slots_seen = ch->used;
    writer_submit(s, slot);
    uint8_t rwnd = (uint8_t)(ch->quota - ch->used);
    if (rwnd < s->rwnd_min) s->rwnd_min = rwnd;
    ch->last_advertised = rwnd;
    send_ctrl_frame(ctx, s, c, MSG_ACK, 0, rwnd, k, NULL, 0);
    missing_detect(ctx, s, c, k);
}

/* Pulls every complete frame currently buffered in channel c's recvbuf and
 * dispatches it via handle_channel_frame; stops early if the download ends
 * mid-loop (e.g. a HASH_MISMATCH failure triggered by a DONE frame). */
static void drain_channel_frames(peer_ctx_t *ctx, int c) {
    download_session_t *s = &ctx->download;
    download_channel_t *ch = &s->ch[c];
    for (;;) {
        frame_header_t hdr; const uint8_t *payload; int err = 0;
        int r = recvbuf_extract(&ch->rb, &hdr, &payload, 0, now_ms(), &err);
        if (r == 0) break;
        if (r < 0) { request_channel_lost(ctx); return; }
        handle_channel_frame(ctx, c, &hdr, payload);
        if (!ctx->download_active) return;
    }
}

/* See tracker/main.c's drain_frames/service_readable split for why frames
 * must be extracted after every individual read(), not only once at the
 * end of the burst: a data channel can carry several full-size CHUNK
 * frames back to back, and RECV_BUF only holds a handful of them. */
static void service_channel_readable(peer_ctx_t *ctx, int c) {
    for (int i = 0; i < READ_BURST; i++) {
        download_session_t *s = &ctx->download;
        download_channel_t *ch = &s->ch[c];
        size_t cap_before = RECV_BUF - ch->rb.len;
        ssize_t n = recvbuf_read_fd(&ch->rb, ch->fd);
        if (n > 0) {
            /* appended in place */
        } else if (n == 0 || n == -2) { request_channel_lost(ctx); return; }
        else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) { i--; continue; }
            request_channel_lost(ctx); return;
        }
        drain_channel_frames(ctx, c);
        if (!ctx->download_active) return;
        if ((size_t)n < cap_before) break;
    }
}

/* Handles POLLOUT on a data channel socket: either completes an in-progress
 * non-blocking connect() (checking SO_ERROR; actual DATA_JOIN enqueue is
 * done by the caller in download_on_fd_event once connect succeeds) or, for
 * an already-connected channel, writes as much of its pending sendq as the
 * socket will currently accept. */
static void service_channel_writable(download_channel_t *ch) {
    if (ch->connecting) {
        int err = 0; socklen_t elen = sizeof err;
        getsockopt(ch->fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        ch->connecting = 0;
        if (err != 0) { close(ch->fd); ch->fd = -1; return; }
        return; /* DATA_JOIN is queued by caller once connect completes */
    }
    const uint8_t *data = bq_data(&ch->sendq);
    if (!data) return;
    ssize_t n = send(ch->fd, data, bq_size(&ch->sendq), MSG_NOSIGNAL);
    if (n > 0) bq_consume(&ch->sendq, (size_t)n);
}

/* Appends every active data-channel fd (plus the writer thread's wake
 * pipe, used to signal "chunk write completed") to the main poll loop's
 * pfds array. POLLOUT is requested only while connecting or while there's
 * queued output, to avoid needless busy-wakeups. Stops appending once cap
 * is reached rather than overflowing pfds. */
void download_collect_pollfds(peer_ctx_t *ctx, struct pollfd *pfds, int *n, int cap) {
    if (!ctx->download_active) return;
    download_session_t *s = &ctx->download;
    for (int c = 0; c < s->streams; c++) {
        download_channel_t *ch = &s->ch[c];
        if (ch->fd < 0) continue;
        if (*n >= cap) return;
        short events = POLLIN;
        if (ch->connecting || bq_size(&ch->sendq) > 0) events |= POLLOUT;
        pfds[*n].fd = ch->fd;
        pfds[*n].events = events;
        (*n)++;
    }
    if (*n < cap) {
        pfds[*n].fd = s->wake_pipe[0];
        pfds[*n].events = POLLIN;
        (*n)++;
    }
}

/* Main-loop fd event handler for the download module. Two kinds of fd:
 *  - the writer thread's wake pipe: drained and used as the trigger to
 *    collect its completion results (writer_drain_results), surface any
 *    I/O error as a failure, and re-advertise RWND on channels whose window
 *    had been fully closed (last_advertised == 0) and just freed up a slot
 *    -- this is the window-update half of flow control, sent out-of-band of
 *    any ACK since no new chunk necessarily arrived to piggyback on.
 *  - a data-channel socket: completes connect() and enqueues DATA_JOIN on
 *    success, or otherwise services writable/readable I/O. */
void download_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now) {
    (void)now;
    if (!ctx->download_active) return;
    download_session_t *s = &ctx->download;
    if (fd == s->wake_pipe[0]) {
        if (revents & POLLIN) {
            uint8_t tmp[64];
            while (read(fd, tmp, sizeof tmp) > 0) { }
            writer_drain_results(s);
            if (writer_had_io_error(s)) {
                uint8_t buf[2]; put_u16(buf, ERR_FILE_IO);
                link_send_frame(ctx, MSG_ERR, 0, s->tid, buf, 2);
                fail_download(ctx, "FILE_IO");
                return;
            }
            for (int c = 0; c < s->streams; c++) {
                download_channel_t *ch = &s->ch[c];
                uint8_t rwnd = (uint8_t)(ch->quota - ch->used);
                if (ch->last_advertised == 0 && rwnd > 0) {
                    send_ctrl_frame(ctx, s, c, MSG_ACK, FLAG_WINDOW_UPDATE, rwnd, 0, NULL, 0);
                    ch->last_advertised = rwnd;
                }
            }
            if (ctx->download_active) check_completion(ctx);
        }
        return;
    }
    for (int c = 0; c < s->streams; c++) {
        download_channel_t *ch = &s->ch[c];
        if (ch->fd != fd) continue;
        if (ch->connecting && (revents & POLLOUT)) {
            service_channel_writable(ch);
            if (ch->fd >= 0 && !ch->connecting) {
                uint8_t buf[5];
                buf[0] = (uint8_t)c;
                put_u32(buf + 1, s->token);
                enqueue_ch_frame(ch, MSG_DATA_JOIN, 0, 0, s->tid, 0, buf, 5);
            }
            return;
        }
        if (revents & POLLOUT) service_channel_writable(ch);
        if (!ctx->download_active) return;
        if (revents & POLLIN) service_channel_readable(ctx, c);
        return;
    }
}

/* Periodic tick for the active download (called from the main loop every
 * PEER_TICK): resolves a pending CHANNEL_LOST grace period (see
 * request_channel_lost's doc comment) into an actual failure once it
 * expires without the control link separately reporting TRACKER_LOST,
 * releases any --fault-delay-held control frames whose hold time is up,
 * and prints a throttled PROGRESS line (at most once per 500ms) with
 * percent complete and a rolling average transfer rate. */
void download_run_timers(peer_ctx_t *ctx, long now) {
    if (!ctx->download_active) return;
    download_session_t *s = &ctx->download;
    if (s->channel_lost_pending && now >= s->channel_lost_grace_until_ms) {
        fail_download(ctx, "CHANNEL_LOST");
        return;
    }
    flush_delayed_frames(s, now);
    if (now - s->last_progress_print_ms >= 500) {
        s->last_progress_print_ms = now;
        int pct = s->total_chunks ? (int)((uint64_t)s->received_count * 100 / s->total_chunks) : 0;
        double elapsed_s = (double)(now - s->started_ms) / 1000.0;
        double mbs = elapsed_s > 0 ? ((double)s->received_count * CHUNK_SIZE / 1e6) / elapsed_s : 0.0;
        char namebuf[NAME_MAX_LEN + 1];
        snprintf(namebuf, sizeof namebuf, "%.*s", s->filename_len, s->filename);
        printf("PROGRESS name=%s pct=%d chunks=%u/%u rate_mbs=%.1f\n",
               namebuf, pct, s->received_count, s->total_chunks, mbs);
    }
}

/* Currently unused hook (status reporting is done inline by cli.c's
 * cmd_status); kept for symmetry with other modules' print_status entry
 * points. */
void download_print_status(peer_ctx_t *ctx) {
    (void)ctx;
}
