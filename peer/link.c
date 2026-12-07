/* peer/link.c — see link.h. Owns the Tracker control-channel socket, the
 * pending-command FIFO, and reconnect/backoff (SPEC 7.4, 7.10).
 */
#include "link.h"
#include "upload.h"
#include "download.h"
#include "shares.h"
#include "validate.h"
#include "crc32.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

static const long BACKOFF_TABLE[] = { 1000, 2000, 4000, 8000, 16000, 30000 };
#define BACKOFF_TABLE_LEN (int)(sizeof(BACKOFF_TABLE)/sizeof(BACKOFF_TABLE[0]))

int link_parse_tracker_addr(link_ctx_t *lk, const char *hostport) {
    const char *colon = strrchr(hostport, ':');
    if (!colon) return -1;
    size_t hlen = (size_t)(colon - hostport);
    if (hlen == 0 || hlen >= sizeof lk->tracker_host) return -1;
    memcpy(lk->tracker_host, hostport, hlen);
    lk->tracker_host[hlen] = '\0';
    lk->tracker_port = atoi(colon + 1);
    if (lk->tracker_port <= 0 || lk->tracker_port > 65535) return -1;
    return 0;
}

/* Initializes link state before the first connect attempt: fd=-1 /
 * DISCONNECTED, send/recv buffers ready, username copied in for JOIN. */
void link_init(link_ctx_t *lk, const char *username) {
    memset(lk, 0, sizeof *lk);
    lk->fd = -1;
    lk->state = LINK_DISCONNECTED;
    snprintf(lk->username, sizeof lk->username, "%s", username);
    lk->username_len = (int)strlen(lk->username);
    bq_init(&lk->sendq);
    recvbuf_init(&lk->rb);
}

/* Opens a non-blocking TCP connection to the Tracker's control port
 * (hostname or dotted IPv4, like download.c's connect_data). On success
 * stores the fd in lk->fd (connect may still be completing
 * asynchronously); on failure returns -1 without touching lk->fd. */
static int do_connect(link_ctx_t *lk) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    set_nonblocking(fd);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    struct sockaddr_in addr; memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)lk->tracker_port);
    if (inet_pton(AF_INET, lk->tracker_host, &addr.sin_addr) != 1) {
        struct hostent *he = gethostbyname(lk->tracker_host);
        if (!he || he->h_length != 4) { close(fd); return -1; }
        memcpy(&addr.sin_addr, he->h_addr, 4);
    }
    int r = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (r == 0 || (r < 0 && errno == EINPROGRESS)) {
        lk->fd = fd;
        return 0;
    }
    close(fd);
    return -1;
}

/* Clears send/receive buffers and the pending-command FIFO before a fresh
 * (re)connect attempt, so stale queued bytes/commands from the old
 * connection don't leak into the new one. */
static void reset_link_io(link_ctx_t *lk) {
    bq_free(&lk->sendq);
    bq_init(&lk->sendq);
    recvbuf_init(&lk->rb);
    lk->pending_head = lk->pending_count = 0;
}

/* Encodes and enqueues a raw frame (header + payload, with CRC32 computed
 * here) onto the control link's send queue; the actual socket write
 * happens later via link_on_writable. Returns -1 if the link is down or
 * the queue append fails (e.g. OOM). */
int link_send_frame(peer_ctx_t *ctx, uint8_t type, uint8_t flags, uint32_t tid,
                     const uint8_t *payload, size_t len) {
    link_ctx_t *lk = &ctx->link;
    if (lk->fd < 0) return -1;
    uint8_t hdrbuf[HEADER_LEN];
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = type; h.flags = flags;
    h.transfer_id = tid; h.length = (uint32_t)len;
    h.crc32 = len ? crc32_compute(payload, len) : 0;
    frame_header_encode(&h, hdrbuf);
    if (bq_append(&lk->sendq, hdrbuf, HEADER_LEN) != 0) return -1;
    if (len > 0 && bq_append(&lk->sendq, payload, len) != 0) return -1;
    lk->last_send_ms = now_ms();
    return 0;
}

/* Pushes a pending_cmd_t onto the tail of the FIFO ring buffer (array-based
 * circular queue). The FIFO lets the peer match an asynchronous Tracker
 * reply back to the request that caused it (Tracker replies in order, one
 * per request), since the control channel is otherwise request-less. */
static void push_pending(link_ctx_t *lk, pending_cmd_t *pc) {
    if (lk->pending_count >= PENDING_CMD_MAX) return; /* drop silently: shouldn't happen in practice */
    int idx = (lk->pending_head + lk->pending_count) % PENDING_CMD_MAX;
    lk->pending[idx] = *pc;
    lk->pending_count++;
}

/* Returns the oldest still-unanswered pending command (the next reply is
 * assumed to answer this one), or NULL if none are outstanding. */
static pending_cmd_t *front_pending(link_ctx_t *lk) {
    if (lk->pending_count == 0) return NULL;
    return &lk->pending[lk->pending_head];
}

/* Removes the oldest pending command once its reply has been handled. */
static void pop_pending(link_ctx_t *lk) {
    if (lk->pending_count == 0) return;
    lk->pending_head = (lk->pending_head + 1) % PENDING_CMD_MAX;
    lk->pending_count--;
}

/* Sends MSG_JOIN with this peer's username and registers a PCMD_JOIN
 * pending command so the OK/ERR reply can drive the JOINING->SYNCING/
 * DISCONNECTED transition. */
int link_send_join(peer_ctx_t *ctx) {
    link_ctx_t *lk = &ctx->link;
    uint8_t buf[1 + USER_MAX_LEN];
    size_t off = 0;
    put_str(buf, sizeof buf, &off, lk->username, (size_t)lk->username_len);
    pending_cmd_t pc = {0}; pc.kind = PCMD_JOIN;
    push_pending(lk, &pc);
    return link_send_frame(ctx, MSG_JOIN, 0, 0, buf, off);
}

int link_send_quit(peer_ctx_t *ctx) {
    pending_cmd_t pc = {0}; pc.kind = PCMD_QUIT;
    push_pending(&ctx->link, &pc);
    return link_send_frame(ctx, MSG_QUIT, 0, 0, NULL, 0);
}

int link_send_share(peer_ctx_t *ctx, const char *path, const char *filename,
                     size_t filename_len, uint64_t size) {
    uint8_t buf[1 + NAME_MAX_LEN + 8];
    size_t off = 0;
    put_str(buf, sizeof buf, &off, filename, filename_len);
    put_u64(buf + off, size); off += 8;
    pending_cmd_t pc = {0}; pc.kind = PCMD_SHARE;
    snprintf(pc.filename, sizeof pc.filename, "%.*s", (int)filename_len, filename);
    pc.filename_len = (int)filename_len;
    pc.size = size;
    snprintf(pc.path, sizeof pc.path, "%s", path);
    push_pending(&ctx->link, &pc);
    return link_send_frame(ctx, MSG_SHARE, 0, 0, buf, off);
}

int link_send_unshare(peer_ctx_t *ctx, const char *filename, size_t filename_len) {
    uint8_t buf[1 + NAME_MAX_LEN];
    size_t off = 0;
    put_str(buf, sizeof buf, &off, filename, filename_len);
    pending_cmd_t pc = {0}; pc.kind = PCMD_UNSHARE;
    snprintf(pc.filename, sizeof pc.filename, "%.*s", (int)filename_len, filename);
    pc.filename_len = (int)filename_len;
    push_pending(&ctx->link, &pc);
    return link_send_frame(ctx, MSG_UNSHARE, 0, 0, buf, off);
}

int link_send_list(peer_ctx_t *ctx) {
    pending_cmd_t pc = {0}; pc.kind = PCMD_LIST; pc.list_collecting = 1;
    push_pending(&ctx->link, &pc);
    return link_send_frame(ctx, MSG_LIST, 0, 0, NULL, 0);
}

int link_send_search(peer_ctx_t *ctx, const char *keyword, size_t keyword_len) {
    uint8_t buf[1 + NAME_MAX_LEN];
    size_t off = 0;
    put_str(buf, sizeof buf, &off, keyword, keyword_len);
    pending_cmd_t pc = {0}; pc.kind = PCMD_SEARCH; pc.list_collecting = 1; pc.is_search = 1;
    push_pending(&ctx->link, &pc);
    return link_send_frame(ctx, MSG_SEARCH, 0, 0, buf, off);
}

int link_send_get(peer_ctx_t *ctx, const char *owner, size_t owner_len,
                   const char *filename, size_t filename_len, uint8_t streams) {
    uint8_t buf[1 + USER_MAX_LEN + 1 + NAME_MAX_LEN + 1];
    size_t off = 0;
    put_str(buf, sizeof buf, &off, owner, owner_len);
    put_str(buf, sizeof buf, &off, filename, filename_len);
    buf[off++] = streams;
    pending_cmd_t pc = {0}; pc.kind = PCMD_GET;
    snprintf(pc.owner, sizeof pc.owner, "%.*s", (int)owner_len, owner);
    pc.owner_len = (int)owner_len;
    snprintf(pc.filename, sizeof pc.filename, "%.*s", (int)filename_len, filename);
    pc.filename_len = (int)filename_len;
    pc.streams_req = streams;
    push_pending(&ctx->link, &pc);
    return link_send_frame(ctx, MSG_GET, 0, 0, buf, off);
}

int link_send_cancel(peer_ctx_t *ctx, uint32_t tid) {
    return link_send_frame(ctx, MSG_CANCEL, 0, tid, NULL, 0);
}

/* ---- reply / event dispatch ---- */

/* Prints a one-line ERR report to the user for a failed request. pc is
 * currently unused (kept for a future per-command-kind message) -- msg is
 * a short human-readable hint about which operation failed. */
static void print_err_line(const pending_cmd_t *pc, uint16_t code, const char *msg) {
    (void)pc;
    printf("ERR %s %s\n", err_code_name(code), msg ? msg : "");
}

/* Matches an incoming reply-type frame to the oldest pending command and
 * acts on it:
 *  - LIST/SEARCH: accumulates FILE_... lines from (possibly multiple)
 *    LIST_RESP frames and only pops the pending command once
 *    FLAG_LAST_FRAME is seen (the catalog can span more than one frame).
 *  - GET: GET_OK hands off to download_on_get_ok to actually start the
 *    session; BUSY reports the owner peer is already at its upload-session
 *    limit.
 *  - generic OK: pops and performs the kind-specific side effect (JOIN
 *    transitions link state to SYNCING to begin share resync; SHARE/
 *    UNSHARE commit the pending change to the local shares list only now,
 *    i.e. on Tracker confirmation, never speculatively).
 *  - generic ERR: pops and prints the error; a JOIN failing with
 *    ERR_NAME_TAKEN during reconnect is additionally handled by the caller
 *    (see link_drain_frames). */
static void handle_pending_reply(peer_ctx_t *ctx, const frame_header_t *hdr,
                                  const uint8_t *payload, size_t len) {
    link_ctx_t *lk = &ctx->link;
    pending_cmd_t *pc = front_pending(lk);
    if (!pc) return; /* unexpected reply; ignore */

    if (pc->kind == PCMD_LIST || pc->kind == PCMD_SEARCH) {
        if (hdr->type != MSG_LIST_RESP) { pop_pending(lk); return; }
        size_t off = 0;
        if (len < 2) { pop_pending(lk); return; }
        uint16_t count = get_u16(payload); off = 2;
        for (uint16_t i = 0; i < count; i++) {
            const uint8_t *owner, *fname; size_t ownerlen, fnamelen;
            if (get_str(payload, len, &off, &owner, &ownerlen) != 0) break;
            if (get_str(payload, len, &off, &fname, &fnamelen) != 0) break;
            if (off + 8 > len) break;
            uint64_t size = get_u64(payload + off); off += 8;
            printf("FILE %.*s %llu %.*s\n", (int)ownerlen, (const char *)owner,
                   (unsigned long long)size, (int)fnamelen, (const char *)fname);
            pc->list_count++;
        }
        if (hdr->flags & FLAG_LAST_FRAME) {
            printf("LIST_END %d\n", pc->list_count);
            pop_pending(lk);
        }
        return;
    }

    if (hdr->type == MSG_GET_OK && pc->kind == PCMD_GET) {
        size_t off = 0;
        if (len < 8 + 4 + 1 + 4) { pop_pending(lk); return; }
        uint64_t size = get_u64(payload); off = 8;
        uint32_t total_chunks = get_u32(payload + off); off += 4;
        uint8_t streams = payload[off]; off += 1;
        uint32_t token = get_u32(payload + off);
        pop_pending(lk);
        download_on_get_ok(ctx, hdr->transfer_id, pc->owner, (size_t)pc->owner_len,
                           pc->filename, (size_t)pc->filename_len, size, total_chunks, streams, token);
        return;
    }
    if (hdr->type == MSG_BUSY && pc->kind == PCMD_GET) {
        pop_pending(lk);
        printf("BUSY owner=%.*s\n", pc->owner_len, pc->owner);
        return;
    }

    if (hdr->type == MSG_OK) {
        pop_pending(lk);
        switch (pc->kind) {
        case PCMD_JOIN:
            lk->state = LINK_SYNCING;
            lk->ever_joined = 1;
            lk->resync_idx = 0;
            break;
        case PCMD_QUIT:
            printf("BYE\n");
            break;
        case PCMD_SHARE:
            shares_add(&ctx->shares, pc->path, pc->filename, (size_t)pc->filename_len, pc->size);
            printf("SHARED %.*s %llu\n", pc->filename_len, pc->filename, (unsigned long long)pc->size);
            break;
        case PCMD_UNSHARE:
            shares_remove(&ctx->shares, pc->filename, (size_t)pc->filename_len);
            printf("UNSHARED %.*s\n", pc->filename_len, pc->filename);
            break;
        default: break;
        }
        return;
    }
    if (hdr->type == MSG_ERR) {
        uint16_t code = len >= 2 ? get_u16(payload) : ERR_BAD_FRAME;
        pop_pending(lk);
        if (pc->kind == PCMD_JOIN && code == ERR_NAME_TAKEN && lk->state == LINK_JOINING) {
            /* handled specially during reconnect (SPEC 7.10 step 2) by caller */
        }
        print_err_line(pc, code, "tracker error");
        return;
    }
}

/* Handles control-channel frames that are NOT replies to one of our own
 * pending requests, but unsolicited session events the Tracker relays for
 * an upload/download transfer identified by hdr->transfer_id:
 *  - SEND_REQ: another peer wants to download a file we share; routed to
 *    upload.c to decide accept/reject and spin up an upload session.
 *  - ABORT: the Tracker or downloader aborted our upload session.
 *  - SOURCE_GONE: the peer we're downloading from disconnected.
 *  - OK/ERR with a nonzero transfer_id: session-scoped completion/error,
 *    routed to whichever of upload/download currently owns that tid. */
static void dispatch_session_event(peer_ctx_t *ctx, const frame_header_t *hdr,
                                    const uint8_t *payload, size_t len) {
    uint32_t tid = hdr->transfer_id;
    switch (hdr->type) {
    case MSG_SEND_REQ: {
        size_t off = 0;
        const uint8_t *requester, *fname; size_t rlen, flen;
        if (get_str(payload, len, &off, &requester, &rlen) != 0) return;
        if (get_str(payload, len, &off, &fname, &flen) != 0) return;
        if (off + 8 + 4 + 1 + 4 != len) return;
        uint64_t size = get_u64(payload + off); off += 8;
        uint32_t total_chunks = get_u32(payload + off); off += 4;
        uint8_t streams = payload[off]; off += 1;
        uint32_t token = get_u32(payload + off);
        upload_on_send_req(ctx, tid, (const char *)requester, rlen,
                            (const char *)fname, flen, size, total_chunks, streams, token);
        break;
    }
    case MSG_ABORT: {
        uint16_t reason = len >= 2 ? get_u16(payload) : 0;
        upload_on_abort(ctx, tid, reason);
        break;
    }
    case MSG_SOURCE_GONE:
        download_on_source_gone(ctx, tid);
        break;
    case MSG_OK:
        if (upload_owns_tid(ctx, tid)) upload_on_session_ok(ctx, tid);
        break;
    case MSG_ERR: {
        uint16_t code = len >= 2 ? get_u16(payload) : ERR_BAD_FRAME;
        if (upload_owns_tid(ctx, tid)) upload_on_session_err(ctx, tid, code);
        else if (download_owns_tid(ctx, tid)) download_on_err(ctx, tid, code);
        break;
    }
    default:
        break;
    }
}

/* Top-level routing for one decoded control-channel frame once the link is
 * past the JOINING handshake: PONG is just a liveness ack (nothing to do);
 * frames recognizable as "replies to our own pending request" go to
 * handle_pending_reply, everything else (session events pushed by the
 * Tracker) goes to dispatch_session_event. Also updates last_recv_ms for
 * the silence-timeout check in link_run_timers. */
static void process_tracker_frame(peer_ctx_t *ctx, const frame_header_t *hdr,
                                   const uint8_t *payload, long now) {
    link_ctx_t *lk = &ctx->link;
    lk->last_recv_ms = now;
    if (hdr->type == MSG_PONG) return;

    int is_reply_type = (hdr->type == MSG_LIST_RESP || hdr->type == MSG_GET_OK ||
                          hdr->type == MSG_BUSY ||
                          ((hdr->type == MSG_OK || hdr->type == MSG_ERR) && hdr->transfer_id == 0));
    if (is_reply_type) {
        handle_pending_reply(ctx, hdr, payload, hdr->length);
    } else {
        dispatch_session_event(ctx, hdr, payload, hdr->length);
    }
}

/* ---- connection lifecycle ---- */

int link_initial_connect(peer_ctx_t *ctx) {
    link_ctx_t *lk = &ctx->link;
    if (do_connect(lk) != 0) return -1;
    lk->state = LINK_CONNECTING;
    long deadline = now_ms() + CONNECT_TIMEOUT;
    /* wait for connect() to complete */
    for (;;) {
        long remain = deadline - now_ms();
        if (remain <= 0) { close(lk->fd); lk->fd = -1; return -1; }
        struct pollfd pfd = { .fd = lk->fd, .events = POLLOUT };
        int pr = poll(&pfd, 1, (int)remain);
        if (pr < 0) { if (errno == EINTR) continue; close(lk->fd); lk->fd = -1; return -1; }
        if (pr == 0) continue;
        int err = 0; socklen_t elen = sizeof err;
        getsockopt(lk->fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        if (err != 0) { close(lk->fd); lk->fd = -1; return -1; }
        break;
    }
    lk->state = LINK_JOINING;
    link_send_join(ctx);
    /* wait for OK/ERR, synchronously, since the rest of the program has
     * not started yet (SPEC 7.10 "Khởi động lần đầu"). */
    deadline = now_ms() + CONNECT_TIMEOUT;
    while (lk->state == LINK_JOINING) {
        long remain = deadline - now_ms();
        if (remain <= 0) { close(lk->fd); lk->fd = -1; return -1; }
        struct pollfd pfds[2];
        pfds[0].fd = lk->fd; pfds[0].events = POLLIN | (bq_size(&lk->sendq) ? POLLOUT : 0);
        int pr = poll(pfds, 1, (int)remain);
        if (pr < 0) { if (errno == EINTR) continue; close(lk->fd); lk->fd = -1; return -1; }
        if (pr == 0) continue;
        if (pfds[0].revents & POLLOUT) link_on_writable(ctx, now_ms());
        if (pfds[0].revents & POLLIN) {
            uint8_t buf[MAX_PAYLOAD];
            ssize_t n = read(lk->fd, buf, sizeof buf);
            if (n <= 0) { close(lk->fd); lk->fd = -1; return -1; }
            recvbuf_append(&lk->rb, buf, (size_t)n);
            for (;;) {
                frame_header_t hdr; const uint8_t *payload; int err2 = 0;
                int r = recvbuf_extract(&lk->rb, &hdr, &payload, 0, now_ms(), &err2);
                if (r == 0) break;
                if (r < 0) { close(lk->fd); lk->fd = -1; return -1; }
                if (hdr.type == MSG_OK && hdr.transfer_id == 0) {
                    pop_pending(lk);
                    lk->state = LINK_SYNCING;
                    lk->ever_joined = 1;
                } else if (hdr.type == MSG_ERR) {
                    close(lk->fd); lk->fd = -1; return -1;
                }
            }
        }
    }
    lk->state = LINK_READY; /* no shares to resync yet at startup */
    lk->last_recv_ms = lk->last_send_ms = now_ms();
    return 0;
}

/* Starts (or retries) a non-blocking reconnect attempt: resets stale I/O
 * state, attempts connect(), and on immediate failure schedules the next
 * attempt using exponential backoff (BACKOFF_TABLE, capped). On success the
 * state becomes CONNECTING and the handshake continues once POLLOUT fires
 * (link_on_writable). */
void link_begin_connect(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    reset_link_io(lk);
    if (do_connect(lk) != 0) {
        lk->state = LINK_DISCONNECTED;
        lk->backoff_idx++;
        int bi = lk->backoff_idx - 1;
        if (bi >= BACKOFF_TABLE_LEN) bi = BACKOFF_TABLE_LEN - 1;
        lk->reconnect_at_ms = now + BACKOFF_TABLE[bi];
        return;
    }
    lk->state = LINK_CONNECTING;
}

/* Whether the main loop should poll the link fd for POLLOUT: true while a
 * non-blocking connect() is still completing, or whenever there's queued
 * outgoing data. */
int link_want_pollout(const link_ctx_t *lk) {
    return lk->state == LINK_CONNECTING || bq_size(&lk->sendq) > 0;
}

/* Handles POLLOUT on the control link: while CONNECTING, checks SO_ERROR
 * to see if connect() succeeded and if so immediately sends JOIN and moves
 * to JOINING; otherwise flushes as much of the pending sendq as the socket
 * currently accepts. */
void link_on_writable(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    if (lk->state == LINK_CONNECTING) {
        int err = 0; socklen_t elen = sizeof err;
        getsockopt(lk->fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        if (err != 0) { link_handle_disconnect(ctx, now); return; }
        lk->state = LINK_JOINING;
        link_send_join(ctx);
        return;
    }
    const uint8_t *data = bq_data(&lk->sendq);
    if (!data) return;
    size_t len = bq_size(&lk->sendq);
    ssize_t n = send(lk->fd, data, len, MSG_NOSIGNAL);
    if (n > 0) { bq_consume(&lk->sendq, (size_t)n); lk->last_send_ms = now; }
    else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        link_handle_disconnect(ctx, now);
    }
}

/* Extracts and dispatches every complete frame currently buffered; see
 * tracker/main.c's drain_frames for why this must run after every
 * individual read() rather than only once at the end of a read burst. */
static void link_drain_frames(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    for (;;) {
        frame_header_t hdr; const uint8_t *payload; int err = 0;
        int r = recvbuf_extract(&lk->rb, &hdr, &payload, 0, now, &err);
        if (r == 0) break;
        if (r < 0) { link_handle_disconnect(ctx, now); return; }
        uint32_t actual = hdr.length ? crc32_compute(payload, hdr.length) : 0;
        if (actual != hdr.crc32) { link_handle_disconnect(ctx, now); return; }

        if (lk->state == LINK_JOINING) {
            if (hdr.type == MSG_OK && hdr.transfer_id == 0) {
                pop_pending(lk);
                lk->ever_joined = 1;
                lk->state = LINK_SYNCING;
                lk->resync_idx = 0;
                /* last_recv_ms/last_send_ms must be re-based to "now" on
                 * every (re)connect, not just the very first one: otherwise
                 * a reconnect after more than PEER_SILENCE_TIMEOUT of
                 * downtime inherits a stale last_recv_ms from the old
                 * connection, and the very next link_run_timers() tick
                 * immediately treats the fresh connection as silent and
                 * disconnects it again -- an infinite RECONNECTED/
                 * TRACKER_LOST loop. */
                lk->last_recv_ms = lk->last_send_ms = now;
            } else if (hdr.type == MSG_ERR) {
                uint16_t code = hdr.length >= 2 ? get_u16(payload) : 0;
                pop_pending(lk);
                if (code == ERR_NAME_TAKEN) {
                    close(lk->fd); lk->fd = -1;
                    lk->state = LINK_DISCONNECTED;
                    lk->name_taken_retry = 1;
                    lk->reconnect_at_ms = now + NAME_TAKEN_RETRY;
                } else {
                    print_err_line(NULL, code, "join failed");
                    link_handle_disconnect(ctx, now);
                }
            }
            continue;
        }
        process_tracker_frame(ctx, &hdr, payload, now);
    }

    if (lk->state == LINK_SYNCING) {
        /* send next SHARE to resync, one at a time, waiting for its reply
         * via the pending queue before moving to the next (simplification:
         * we just fire them all since Tracker processes in order and we
         * don't need the per-file reply to proceed -- see NOTES.md). */
        while (lk->resync_idx < SHARES_MAX) {
            share_entry_t *e = &ctx->shares.entries[lk->resync_idx];
            lk->resync_idx++;
            if (!e->in_use) continue;
            link_send_share(ctx, e->path, e->filename, (size_t)e->filename_len, e->size);
        }
        lk->state = LINK_READY;
        printf("RECONNECTED\n");
    }
}

/* Handles POLLIN on the control link: reads in a bounded burst (READ_BURST
 * iterations, like download.c's service_channel_readable) to avoid
 * starving other fds on a very chatty connection, extracting and
 * dispatching frames after every individual read() rather than only once
 * at the end (see link_drain_frames's doc comment for why). Any read
 * error/EOF triggers disconnect handling. */
void link_on_readable(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    for (int i = 0; i < READ_BURST; i++) {
        size_t cap_before = RECV_BUF - lk->rb.len;
        ssize_t n = recvbuf_read_fd(&lk->rb, lk->fd);
        if (n > 0) {
            /* appended in place */
        } else if (n == 0 || n == -2) {
            link_handle_disconnect(ctx, now); return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) { i--; continue; }
            link_handle_disconnect(ctx, now); return;
        }
        link_drain_frames(ctx, now);
        if (lk->fd < 0) return;
        if ((size_t)n < cap_before) break;
    }
}

/* Called when poll() reports POLLERR/POLLHUP on the link fd. */
void link_on_error(peer_ctx_t *ctx, long now) {
    link_handle_disconnect(ctx, now);
}

/* Tears down the control link in response to any failure or clean loss
 * (socket error, EOF, CRC mismatch, PEER_SILENCE_TIMEOUT, failed JOIN):
 * closes the fd, fails every outstanding pending command with
 * NOT_CONNECTED, prints TRACKER_LOST if we were ever actually joined,
 * fails any active download (it can't be completed without the Tracker)
 * and aborts every active upload session (done here rather than relying on
 * upload_run_timers to notice, since that would add a detection-latency
 * window), and schedules the next reconnect attempt via backoff. */
void link_handle_disconnect(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    if (lk->fd >= 0) { close(lk->fd); lk->fd = -1; }
    int was_ready = (lk->state != LINK_DISCONNECTED);
    lk->state = LINK_DISCONNECTED;

    while (lk->pending_count > 0) {
        printf("ERR NOT_CONNECTED command cancelled\n");
        pop_pending(lk);
    }
    if (was_ready && lk->ever_joined) {
        printf("TRACKER_LOST\n");
    }
    download_on_tracker_lost(ctx);
    /* upload sessions: handled by upload_run_timers noticing the link is
     * gone would be fragile; instead abort any active uploads here. */
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) {
        if (ctx->uploads[i].in_use) {
            printf("SENT_ABORTED tid=%u reason=TRACKER_LOST\n", ctx->uploads[i].tid);
            ctx->uploads[i].in_use = 0;
        }
    }
    lk->backoff_idx++;
    int bi = lk->backoff_idx - 1;
    if (bi >= BACKOFF_TABLE_LEN) bi = BACKOFF_TABLE_LEN - 1;
    if (bi < 0) bi = 0;
    lk->reconnect_at_ms = now + BACKOFF_TABLE[bi];
}

void link_flush_blocking(peer_ctx_t *ctx, int timeout_ms) {
    link_ctx_t *lk = &ctx->link;
    if (lk->fd < 0) return;
    long deadline = now_ms() + timeout_ms;
    while (bq_size(&lk->sendq) > 0 && now_ms() < deadline) {
        struct pollfd pfd = { .fd = lk->fd, .events = POLLOUT };
        int pr = poll(&pfd, 1, 50);
        if (pr > 0 && (pfd.revents & POLLOUT)) link_on_writable(ctx, now_ms());
        if (lk->fd < 0) return;
    }
}

/* Periodic tick for the control link (called every PEER_TICK): while READY,
 * sends a keepalive PING if neither direction has had activity for
 * PING_INTERVAL, and disconnects if the Tracker has been silent for
 * PEER_SILENCE_TIMEOUT (no PONG/other traffic -- the Tracker is presumed
 * dead or unreachable); while DISCONNECTED, fires the next reconnect
 * attempt once its scheduled backoff time has passed (name_taken_retry is
 * just a flag cleared here, both branches currently do the same
 * link_begin_connect call). */
void link_run_timers(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    if (lk->state == LINK_READY) {
        long since_activity = now - (lk->last_recv_ms > lk->last_send_ms ? lk->last_recv_ms : lk->last_send_ms);
        if (since_activity >= PING_INTERVAL) {
            link_send_frame(ctx, MSG_PING, 0, 0, NULL, 0);
        }
        if (now - lk->last_recv_ms >= PEER_SILENCE_TIMEOUT) {
            link_handle_disconnect(ctx, now);
            return;
        }
    }
    if (lk->state == LINK_DISCONNECTED && lk->ever_joined && now >= lk->reconnect_at_ms) {
        if (lk->name_taken_retry) {
            lk->name_taken_retry = 0;
            link_begin_connect(ctx, now);
        } else {
            link_begin_connect(ctx, now);
        }
    }
}
