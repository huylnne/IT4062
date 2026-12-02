/* peer/upload.c — source (upload) session: sequential pread + incremental
 * SHA-256, per-channel send window, retransmission (SPEC 7.5).
 */
#include "upload.h"
#include "link.h"
#include "shares.h"
#include "fault.h"
#include "crc32.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>

#define DONE_MARKER 0xFFFFFFFFu

void upload_init(peer_ctx_t *ctx) {
    memset(ctx->uploads, 0, sizeof ctx->uploads);
}

int upload_count_active(peer_ctx_t *ctx) {
    int n = 0;
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) if (ctx->uploads[i].in_use) n++;
    return n;
}

int upload_owns_tid(peer_ctx_t *ctx, uint32_t tid) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++)
        if (ctx->uploads[i].in_use && ctx->uploads[i].tid == tid) return 1;
    return 0;
}

static upload_session_t *find_by_tid(peer_ctx_t *ctx, uint32_t tid) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++)
        if (ctx->uploads[i].in_use && ctx->uploads[i].tid == tid) return &ctx->uploads[i];
    return NULL;
}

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

static void enqueue_ch_frame(upload_channel_t *ch, uint8_t type, uint8_t flags,
                             uint32_t tid, uint32_t cid, const uint8_t *payload, size_t len) {
    uint8_t hdrbuf[HEADER_LEN];
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = type; h.flags = flags;
    h.transfer_id = tid; h.chunk_id = cid; h.length = (uint32_t)len;
    h.crc32 = len ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, hdrbuf);
    bq_append(&ch->sendq, hdrbuf, HEADER_LEN);
    if (len) bq_append(&ch->sendq, payload, len);
}

static void teardown(upload_session_t *s) {
    for (int c = 0; c < s->streams; c++) {
        if (s->ch[c].fd >= 0) close(s->ch[c].fd);
        bq_free(&s->ch[c].sendq);
    }
    if (s->fd_file >= 0) close(s->fd_file);
    free(s->chunk_state);
    free(s->chunk_sent_at);
    free(s->chunk_retries);
    memset(s, 0, sizeof *s);
}

static void print_stats(upload_session_t *s) {
    printf("STATS role=source tid=%u chunks=%u sent=%ld resent=%ld max_inflight=%ld\n",
           s->tid, s->total_chunks, s->sent_frames, s->resent_frames, s->max_inflight_seen);
}

void upload_on_send_req(peer_ctx_t *ctx, uint32_t tid, const char *requester, size_t requester_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token) {
    upload_session_t *s = NULL;
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) if (!ctx->uploads[i].in_use) { s = &ctx->uploads[i]; break; }
    if (!s) return; /* tracker enforces SESSIONS_PER_SOURCE; nothing sane to do */

    share_entry_t *e = shares_find(&ctx->shares, filename, filename_len);
    uint64_t expect_total = chunk_count_for_size(size);
    if (!e || e->size != size || expect_total != total_chunks ||
        !(streams == 1 || streams == 2 || streams == 4 || streams == 8)) {
        uint8_t buf[2]; put_u16(buf, ERR_FILE_IO);
        link_send_frame(ctx, MSG_ERR, 0, tid, buf, 2);
        return;
    }
    int fd = open(e->path, O_RDONLY);
    if (fd < 0) {
        uint8_t buf[2]; put_u16(buf, ERR_FILE_IO);
        link_send_frame(ctx, MSG_ERR, 0, tid, buf, 2);
        return;
    }

    memset(s, 0, sizeof *s);
    s->in_use = 1;
    s->tid = tid; s->fd_file = fd; s->size = size; s->total_chunks = total_chunks;
    s->streams = streams; s->token = token;
    memcpy(s->filename, filename, filename_len); s->filename_len = (int)filename_len;
    memcpy(s->requester, requester, requester_len); s->requester_len = (int)requester_len;
    s->chunk_state = calloc(total_chunks, 1);
    s->chunk_sent_at = calloc(total_chunks, sizeof(long));
    s->chunk_retries = calloc(total_chunks, 1);
    sha256_init(&s->hash_ctx);
    s->started_ms = now_ms();
    for (int c = 0; c < streams; c++) {
        s->ch[c].rwnd = (uint32_t)(INITIAL_WINDOW < (RWND_SLOTS / streams) ? INITIAL_WINDOW : (RWND_SLOTS / streams));
        bq_init(&s->ch[c].sendq);
        recvbuf_init(&s->ch[c].rb);
        s->ch[c].fd = connect_data(ctx->link.tracker_host, ctx->link.tracker_port);
        s->ch[c].connecting = (s->ch[c].fd >= 0);
    }
    printf("SEND_START tid=%u name=%.*s requester=%.*s streams=%u\n",
           tid, (int)filename_len, filename, (int)requester_len, requester, streams);
}

void upload_on_session_ok(peer_ctx_t *ctx, uint32_t tid) {
    upload_session_t *s = find_by_tid(ctx, tid);
    if (!s) return;
    print_stats(s);
    printf("SENT_OK tid=%u name=%.*s\n", tid, s->filename_len, s->filename);
    teardown(s);
}

void upload_on_session_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code) {
    upload_session_t *s = find_by_tid(ctx, tid);
    if (!s) return;
    print_stats(s);
    printf("SENT_ABORTED tid=%u reason=%s\n", tid, err_code_name(code));
    teardown(s);
}

void upload_on_abort(peer_ctx_t *ctx, uint32_t tid, uint16_t reason) {
    upload_session_t *s = find_by_tid(ctx, tid);
    if (!s) return;
    print_stats(s);
    if (reason == 0) printf("SENT_ABORTED tid=%u reason=CANCELLED\n", tid);
    else printf("SENT_ABORTED tid=%u reason=%s\n", tid, err_code_name(reason));
    teardown(s);
}

static void abort_local(peer_ctx_t *ctx, upload_session_t *s, uint16_t code) {
    uint8_t buf[2]; put_u16(buf, code);
    link_send_frame(ctx, MSG_ERR, 0, s->tid, buf, 2);
    /* Best-effort: give the ERR a head start over our own data channels'
     * EOF, see link_flush_blocking's doc comment. */
    link_flush_blocking(ctx, 200);
    print_stats(s);
    printf("SENT_ABORTED tid=%u reason=%s\n", s->tid, err_code_name(code));
    teardown(s);
}

static void resend_chunk(peer_ctx_t *ctx, upload_session_t *s, uint32_t k, long now) {
    int c = (int)(k % (uint32_t)s->streams);
    s->chunk_retries[k]++;
    if (s->chunk_retries[k] > MAX_RETRIES) {
        abort_local(ctx, s, ERR_TIMEOUT);
        return;
    }
    uint32_t len = (k == s->total_chunks - 1) ?
        (uint32_t)(s->size - (uint64_t)(s->total_chunks - 1) * CHUNK_SIZE) : CHUNK_SIZE;
    uint8_t buf[CHUNK_SIZE];
    ssize_t n = pread(s->fd_file, buf, len, (off_t)k * CHUNK_SIZE);
    if (n != (ssize_t)len) { abort_local(ctx, s, ERR_FILE_IO); return; }
    upload_channel_t *ch = &s->ch[c];
    enqueue_ch_frame(ch, MSG_CHUNK, 0, s->tid, k, buf, len);
    s->chunk_sent_at[k] = now;
    s->sent_frames++; s->resent_frames++;
}

static void try_send_pending(peer_ctx_t *ctx, upload_session_t *s, int c, long now) {
    upload_channel_t *ch = &s->ch[c];
    if (!ch->joined) return;
    int quota = RWND_SLOTS / s->streams;
    uint32_t cap;
    if (ctx->fault.fixed_window > 0) {
        /* PEER_FIXED_WINDOW (SPEC 8.3): ignore rwnd entirely. */
        cap = (uint32_t)ctx->fault.fixed_window;
        if (cap > (uint32_t)quota) cap = (uint32_t)quota;
    } else {
        cap = ch->rwnd < (uint32_t)quota ? ch->rwnd : (uint32_t)quota;
    }
    while (ch->pending_count > 0 &&
           (uint32_t)ch->inflight < cap &&
           bq_size(&ch->sendq) < SOURCE_QUEUE_PAUSE) {
        uint32_t k = ch->pending_chunks[0];
        memmove(ch->pending_chunks, ch->pending_chunks + 1, (size_t)(ch->pending_count - 1) * sizeof(uint32_t));
        ch->pending_count--;

        if (k == DONE_MARKER) {
            enqueue_ch_frame(ch, MSG_DONE, 0, s->tid, s->total_chunks, s->final_hash, 32);
            continue;
        }
        uint32_t len = (k == s->total_chunks - 1) ?
            (uint32_t)(s->size - (uint64_t)(s->total_chunks - 1) * CHUNK_SIZE) : CHUNK_SIZE;
        uint8_t buf[CHUNK_SIZE];
        ssize_t n = pread(s->fd_file, buf, len, (off_t)k * CHUNK_SIZE);
        if (n != (ssize_t)len) { abort_local(ctx, s, ERR_FILE_IO); return; }
        /* crc32 is computed on the original bytes first (SPEC 8.3: "sau khi
         * tính crc32, đảo một bit"), so a corrupted first send still carries
         * the *original* crc32 and is thus detectable as corrupt by the sink. */
        uint32_t crc = crc32_compute(buf, len);
        if (ctx->fault.has_corrupt && ctx->fault.corrupt_chunk == k && s->chunk_retries[k] == 0) {
            buf[0] ^= 0x01;
        }
        int dropped = fault_should_drop(&ctx->fault, k) && s->chunk_retries[k] == 0;
        s->chunk_state[k] = CHUNK_INFLIGHT;
        s->chunk_sent_at[k] = now;
        ch->inflight++;
        if (ch->inflight > s->max_inflight_seen) s->max_inflight_seen = ch->inflight;
        if (!dropped) {
            uint8_t hdrbuf[HEADER_LEN];
            frame_header_t h = {0};
            h.magic = MAGIC; h.version = PROTO_VERSION; h.type = MSG_CHUNK;
            h.transfer_id = s->tid; h.chunk_id = k; h.length = len; h.crc32 = crc;
            frame_header_encode(&h, hdrbuf);
            bq_append(&ch->sendq, hdrbuf, HEADER_LEN);
            bq_append(&ch->sendq, buf, len);
            s->sent_frames++;
        }
    }
}

static void read_ahead(upload_session_t *s) {
    if (s->read_done) return;
    while (s->next_read_chunk < s->total_chunks) {
        int c = (int)(s->next_read_chunk % (uint32_t)s->streams);
        if (s->ch[c].pending_count >= UPLOAD_READAHEAD_MAX) return; /* stall whole session, SPEC 7.5 */
        uint32_t k = s->next_read_chunk;
        uint32_t len = (k == s->total_chunks - 1) ?
            (uint32_t)(s->size - (uint64_t)(s->total_chunks - 1) * CHUNK_SIZE) : CHUNK_SIZE;
        uint8_t buf[CHUNK_SIZE];
        ssize_t n = pread(s->fd_file, buf, len, (off_t)k * CHUNK_SIZE);
        if (n != (ssize_t)len) { s->read_done = 2; return; } /* 2 = read error sentinel */
        sha256_update(&s->hash_ctx, buf, len);
        s->ch[c].pending_chunks[s->ch[c].pending_count++] = k;
        s->next_read_chunk++;
    }
    sha256_final(&s->hash_ctx, s->final_hash);
    s->read_done = 1;
    for (int c = 0; c < s->streams; c++) {
        s->ch[c].pending_chunks[s->ch[c].pending_count++] = DONE_MARKER;
    }
}

static void handle_channel_frame(peer_ctx_t *ctx, upload_session_t *s, int c,
                                  const frame_header_t *hdr, const uint8_t *payload, long now) {
    upload_channel_t *ch = &s->ch[c];
    if (hdr->type == MSG_OK) { ch->joined = 1; return; }
    if (hdr->type == MSG_ERR) { abort_local(ctx, s, ERR_CHANNEL_LOST); return; }

    ch->rwnd = hdr->rwnd;
    if (hdr->type == MSG_ACK) {
        if (!(hdr->flags & FLAG_WINDOW_UPDATE)) {
            uint32_t k = hdr->chunk_id;
            if (k < s->total_chunks && s->chunk_state[k] == CHUNK_INFLIGHT) {
                s->chunk_state[k] = CHUNK_ACKED;
                ch->inflight--;
            }
        }
        try_send_pending(ctx, s, c, now);
    } else if (hdr->type == MSG_NACK) {
        uint32_t k = hdr->chunk_id;
        if (k < s->total_chunks && s->chunk_state[k] == CHUNK_INFLIGHT) resend_chunk(ctx, s, k, now);
    } else if (hdr->type == MSG_REQ_RANGE) {
        if (hdr->length < 10) return;
        uint32_t first = get_u32(payload);
        uint32_t last = get_u32(payload + 4);
        uint16_t stride = get_u16(payload + 8);
        if (stride == 0) return;
        for (uint32_t k = first; k <= last && k < s->total_chunks; k += stride) {
            if (s->chunk_state[k] == CHUNK_INFLIGHT) resend_chunk(ctx, s, k, now);
            if (k > UINT32_MAX - stride) break;
        }
    }
}

static void drain_channel_frames(peer_ctx_t *ctx, upload_session_t *s, int c, long now) {
    upload_channel_t *ch = &s->ch[c];
    for (;;) {
        frame_header_t hdr; const uint8_t *payload; int err = 0;
        int r = recvbuf_extract(&ch->rb, &hdr, &payload, 0, now, &err);
        if (r == 0) break;
        if (r < 0) { abort_local(ctx, s, ERR_CHANNEL_LOST); return; }
        handle_channel_frame(ctx, s, c, &hdr, payload, now);
        if (!s->in_use) return;
    }
}

/* See tracker/main.c's drain_frames/service_readable split: frames must be
 * extracted after every individual read(), not only once at the end of
 * the burst, since a data channel can carry several full-size CHUNK
 * frames back to back and RECV_BUF only holds a handful of them. */
static void service_channel_readable(peer_ctx_t *ctx, upload_session_t *s, int c, long now) {
    for (int i = 0; i < READ_BURST; i++) {
        upload_channel_t *ch = &s->ch[c];
        size_t cap_before = RECV_BUF - ch->rb.len;
        ssize_t n = recvbuf_read_fd(&ch->rb, ch->fd);
        if (n > 0) {
            /* appended in place */
        } else if (n == 0 || n == -2) { abort_local(ctx, s, ERR_CHANNEL_LOST); return; }
        else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) { i--; continue; }
            abort_local(ctx, s, ERR_CHANNEL_LOST); return;
        }
        drain_channel_frames(ctx, s, c, now);
        if (!s->in_use) return;
        if ((size_t)n < cap_before) break;
    }
}

static void service_channel_writable(upload_channel_t *ch) {
    if (ch->connecting) {
        int err = 0; socklen_t elen = sizeof err;
        getsockopt(ch->fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        ch->connecting = 0;
        if (err != 0) { close(ch->fd); ch->fd = -1; }
        return;
    }
    const uint8_t *data = bq_data(&ch->sendq);
    if (!data) return;
    size_t sz = bq_size(&ch->sendq);
    ssize_t n = send(ch->fd, data, sz, MSG_NOSIGNAL);
    if (n > 0) bq_consume(&ch->sendq, (size_t)n);
}

void upload_collect_pollfds(peer_ctx_t *ctx, int (*add)(void *user, int fd, short events), void *user) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) {
        upload_session_t *s = &ctx->uploads[i];
        if (!s->in_use) continue;
        for (int c = 0; c < s->streams; c++) {
            upload_channel_t *ch = &s->ch[c];
            if (ch->fd < 0) continue;
            short events = POLLIN;
            if (ch->connecting || bq_size(&ch->sendq) > 0) events |= POLLOUT;
            add(user, ch->fd, events);
        }
    }
}

void upload_on_fd_event(peer_ctx_t *ctx, int fd, short revents, long now) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) {
        upload_session_t *s = &ctx->uploads[i];
        if (!s->in_use) continue;
        for (int c = 0; c < s->streams; c++) {
            upload_channel_t *ch = &s->ch[c];
            if (ch->fd != fd) continue;
            if (ch->connecting && (revents & POLLOUT)) {
                service_channel_writable(ch);
                if (ch->fd >= 0 && !ch->connecting) {
                    uint8_t buf[5]; buf[0] = (uint8_t)c; put_u32(buf + 1, s->token);
                    enqueue_ch_frame(ch, MSG_DATA_JOIN, 0, s->tid, 0, buf, 5);
                }
                return;
            }
            if (revents & POLLOUT) service_channel_writable(ch);
            if (!s->in_use) return;
            if (revents & POLLIN) service_channel_readable(ctx, s, c, now);
            return;
        }
    }
}

void upload_run_timers(peer_ctx_t *ctx, long now) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) {
        upload_session_t *s = &ctx->uploads[i];
        if (!s->in_use) continue;
        read_ahead(s);
        if (s->read_done == 2) { abort_local(ctx, s, ERR_FILE_IO); continue; }
        for (int c = 0; c < s->streams; c++) {
            try_send_pending(ctx, s, c, now);
            if (!s->in_use) break;
            upload_channel_t *ch = &s->ch[c];
            if (bq_size(&ch->sendq) > 0) {
                /* channel backed up: don't time out chunks we simply
                 * haven't managed to push onto the wire yet (SPEC 7.5). */
                for (uint32_t k = (uint32_t)c; k < s->total_chunks; k += (uint32_t)s->streams) {
                    if (s->chunk_state[k] == CHUNK_INFLIGHT) s->chunk_sent_at[k] = now;
                }
                continue;
            }
            for (uint32_t k = (uint32_t)c; k < s->total_chunks; k += (uint32_t)s->streams) {
                if (s->chunk_state[k] == CHUNK_INFLIGHT && (now - s->chunk_sent_at[k]) > CHUNK_ACK_TIMEOUT) {
                    resend_chunk(ctx, s, k, now);
                    if (!s->in_use) break;
                }
            }
        }
        /* fault-close-channel: after 10 CHUNK frames sent on the target
         * channel, abruptly close its socket (SPEC 8.3). */
        if (s->in_use && ctx->fault.has_close_channel) {
            int cc = ctx->fault.close_channel;
            if (cc >= 0 && cc < s->streams && s->ch[cc].fd >= 0 && s->sent_frames >= 10) {
                close(s->ch[cc].fd);
                s->ch[cc].fd = -1;
                abort_local(ctx, s, ERR_CHANNEL_LOST);
            }
        }
    }
}

void upload_on_connect_progress(peer_ctx_t *ctx, long now) { (void)ctx; (void)now; }
