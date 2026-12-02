/* tracker/handlers.c — control-channel command dispatch (SPEC 7.2.1),
 * GET / session open (SPEC 7.2.2), DATA_JOIN pairing + data relay
 * (SPEC 7.2.2), session cancel/abort/close (SPEC 7.2.3).
 */
#include "handlers.h"
#include "validate.h"
#include "util.h"
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>

void tracker_ctx_init(tracker_ctx_t *ctx, int max_conn) {
    conn_table_init(&ctx->conns, max_conn);
    catalog_init(&ctx->catalog);
    session_table_init(&ctx->sessions);
}

/* ---- small helpers ---- */

static void send_ok(conn_t *c, uint32_t tid) {
    conn_enqueue_frame(c, MSG_OK, 0, 0, tid, 0, NULL, 0);
}

static void send_err(conn_t *c, uint32_t tid, uint16_t code, const char *msg) {
    uint8_t buf[2 + 1 + 100];
    size_t off = 0;
    put_u16(buf, code);
    off = 2;
    size_t mlen = msg ? strlen(msg) : 0;
    if (mlen > 100) mlen = 100;
    put_str(buf, sizeof buf, &off, msg ? msg : "", mlen);
    conn_enqueue_frame(c, MSG_ERR, 0, 0, tid, 0, buf, off);
}

static void close_with_error(tracker_ctx_t *ctx, int idx, uint16_t code,
                              const char *msg, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    send_err(c, 0, code, msg);
    conn_mark_close(c, now);
}

/* ---- session teardown ---- */

typedef enum { NOTIFY_A_NONE, NOTIFY_A_ERR, NOTIFY_A_SOURCE_GONE } notify_a_t;
typedef enum { NOTIFY_B_NONE, NOTIFY_B_ABORT } notify_b_t;

static void close_session_data_conns(tracker_ctx_t *ctx, int idx, long now) {
    session_t *s = &ctx->sessions.sessions[idx];
    for (int c = 0; c < s->streams; c++) {
        if (s->data_a[c] >= 0) conn_mark_close(&ctx->conns.conns[s->data_a[c]], now);
        if (s->data_b[c] >= 0) conn_mark_close(&ctx->conns.conns[s->data_b[c]], now);
    }
}

static void session_teardown(tracker_ctx_t *ctx, int idx, notify_a_t na,
                              notify_b_t nb, uint16_t code, long now) {
    session_t *s = &ctx->sessions.sessions[idx];
    if (na == NOTIFY_A_ERR && s->conn_a >= 0 && ctx->conns.conns[s->conn_a].in_use) {
        send_err(&ctx->conns.conns[s->conn_a], s->transfer_id, code, err_code_name(code));
    } else if (na == NOTIFY_A_SOURCE_GONE && s->conn_a >= 0 && ctx->conns.conns[s->conn_a].in_use) {
        conn_enqueue_frame(&ctx->conns.conns[s->conn_a], MSG_SOURCE_GONE, 0, 0,
                            s->transfer_id, 0, NULL, 0);
    }
    if (nb == NOTIFY_B_ABORT && s->conn_b >= 0 && ctx->conns.conns[s->conn_b].in_use) {
        uint8_t reason[2];
        put_u16(reason, code);
        conn_enqueue_frame(&ctx->conns.conns[s->conn_b], MSG_ABORT, 0, 0,
                            s->transfer_id, 0, reason, 2);
    }
    /* Give the just-enqueued control message(s) a head start over the data
     * channels' imminent close (see conn_try_flush's doc comment). */
    if (s->conn_a >= 0) conn_try_flush(&ctx->conns.conns[s->conn_a]);
    if (s->conn_b >= 0) conn_try_flush(&ctx->conns.conns[s->conn_b]);
    close_session_data_conns(ctx, idx, now);
    session_release(&ctx->sessions, idx);
}

/* ---- JOIN / QUIT / PING ---- */

static void handle_join(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len) {
    conn_t *c = &ctx->conns.conns[idx];
    size_t off = 0; const uint8_t *name; size_t namelen;
    if (get_str(payload, len, &off, &name, &namelen) != 0 || off != len) {
        close_with_error(ctx, idx, ERR_BAD_FRAME, "bad JOIN payload", now_ms());
        return;
    }
    if (c->kind == CONN_CONTROL && c->joined) {
        send_err(c, 0, ERR_ALREADY_JOINED, "already joined");
        return;
    }
    if (!validate_username((const char *)name, namelen)) {
        send_err(c, 0, ERR_BAD_USERNAME, "bad username");
        return;
    }
    if (conn_find_by_username(&ctx->conns, (const char *)name, namelen) >= 0) {
        send_err(c, 0, ERR_NAME_TAKEN, "name taken");
        return;
    }
    c->kind = CONN_CONTROL;
    c->joined = 1;
    memcpy(c->username, name, namelen);
    c->username_len = (int)namelen;
    send_ok(c, 0);
}

static void handle_quit(tracker_ctx_t *ctx, int idx, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    send_ok(c, 0);
    conn_mark_close(c, now);
}

static void handle_ping(tracker_ctx_t *ctx, int idx) {
    conn_t *c = &ctx->conns.conns[idx];
    conn_enqueue_frame(c, MSG_PONG, 0, 0, 0, 0, NULL, 0);
}

/* ---- SHARE / UNSHARE / LIST / SEARCH ---- */

static void handle_share(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    size_t off = 0; const uint8_t *name; size_t namelen;
    if (get_str(payload, len, &off, &name, &namelen) != 0 || off + 8 != len) {
        close_with_error(ctx, idx, ERR_BAD_FRAME, "bad SHARE payload", now);
        return;
    }
    uint64_t size = get_u64(payload + off);
    if (!validate_filename((const char *)name, namelen)) {
        send_err(c, 0, ERR_BAD_FILENAME, "bad filename"); return;
    }
    if (!validate_filesize(size)) {
        send_err(c, 0, ERR_BAD_SIZE, "bad size"); return;
    }
    if (catalog_find(&ctx->catalog, c->username, (size_t)c->username_len,
                      (const char *)name, namelen)) {
        send_err(c, 0, ERR_ALREADY_SHARED, "already shared"); return;
    }
    if (catalog_add(&ctx->catalog, idx, c->username, (size_t)c->username_len,
                     (const char *)name, namelen, size) != 0) {
        send_err(c, 0, ERR_FULL, "catalog full"); return;
    }
    send_ok(c, 0);
}

/* Aborts/ends any session where owner_conn is the source and the filename
 * matches, sending SOURCE_GONE to the downloader (SPEC 7.2.1 UNSHARE). */
static void gone_sessions_for_file(tracker_ctx_t *ctx, int owner_conn,
                                    const char *filename, size_t flen, long now) {
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &ctx->sessions.sessions[i];
        if (!s->in_use) continue;
        if (s->conn_b != owner_conn) continue;
        if ((size_t)s->filename_len != flen || memcmp(s->filename, filename, flen) != 0) continue;
        session_teardown(ctx, i, NOTIFY_A_SOURCE_GONE, NOTIFY_B_NONE, 0, now);
    }
}

static void handle_unshare(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    size_t off = 0; const uint8_t *name; size_t namelen;
    if (get_str(payload, len, &off, &name, &namelen) != 0 || off != len) {
        close_with_error(ctx, idx, ERR_BAD_FRAME, "bad UNSHARE payload", now);
        return;
    }
    if (!catalog_remove(&ctx->catalog, c->username, (size_t)c->username_len,
                         (const char *)name, namelen)) {
        send_err(c, 0, ERR_NOT_FOUND, "not found");
        return;
    }
    gone_sessions_for_file(ctx, idx, (const char *)name, namelen, now);
    send_ok(c, 0);
}

static void send_list_resp(conn_t *c, tracker_ctx_t *ctx, int *idxs, int n) {
    int pos = 0;
    if (n == 0) {
        uint8_t buf[2];
        put_u16(buf, 0);
        conn_enqueue_frame(c, MSG_LIST_RESP, FLAG_LAST_FRAME, 0, 0, 0, buf, 2);
        return;
    }
    while (pos < n) {
        int batch = n - pos;
        if (batch > LIST_ENTRIES_PER_FRAME) batch = LIST_ENTRIES_PER_FRAME;
        uint8_t buf[MAX_PAYLOAD];
        size_t off = 2;
        for (int k = 0; k < batch; k++) {
            catalog_entry_t *e = &ctx->catalog.entries[idxs[pos + k]];
            put_str(buf, sizeof buf, &off, e->owner, (size_t)e->owner_len);
            put_str(buf, sizeof buf, &off, e->filename, (size_t)e->filename_len);
            if (off + 8 > sizeof buf) break; /* unreachable given LIST_ENTRIES_PER_FRAME sizing */
            put_u64(buf + off, e->size);
            off += 8;
        }
        put_u16(buf, (uint16_t)batch);
        pos += batch;
        uint8_t flags = (pos >= n) ? FLAG_LAST_FRAME : 0;
        conn_enqueue_frame(c, MSG_LIST_RESP, flags, 0, 0, 0, buf, off);
    }
}

static void handle_list(tracker_ctx_t *ctx, int idx) {
    conn_t *c = &ctx->conns.conns[idx];
    int idxs[MAX_CATALOG];
    int n = 0;
    for (int k = 0; k < ctx->catalog.count; k++) idxs[n++] = ctx->catalog.order[k];
    send_list_resp(c, ctx, idxs, n);
}

static void handle_search(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    size_t off = 0; const uint8_t *kw; size_t kwlen;
    if (get_str(payload, len, &off, &kw, &kwlen) != 0 || off != len) {
        close_with_error(ctx, idx, ERR_BAD_FRAME, "bad SEARCH payload", now);
        return;
    }
    if (!validate_keyword((const char *)kw, kwlen)) {
        close_with_error(ctx, idx, ERR_BAD_FRAME, "bad keyword", now);
        return;
    }
    int idxs[MAX_CATALOG];
    int n = 0;
    for (int k = 0; k < ctx->catalog.count; k++) {
        int i = ctx->catalog.order[k];
        catalog_entry_t *e = &ctx->catalog.entries[i];
        if (ascii_ci_substr(e->filename, (size_t)e->filename_len, (const char *)kw, kwlen)) {
            idxs[n++] = i;
        }
    }
    send_list_resp(c, ctx, idxs, n);
}

/* ---- GET / session open (SPEC 7.2.2) ---- */

static int pick_streams(uint64_t size, uint8_t requested) {
    if (size < MULTI_STREAM_MIN_SIZE) return 1;
    if (requested == 1 || requested == 2 || requested == 4 || requested == 8) return requested;
    return DEFAULT_STREAMS;
}

static int count_conns_in_use(tracker_ctx_t *ctx) {
    int n = 0;
    int limit = ctx->conns.max_conn < MAX_CONN ? ctx->conns.max_conn : MAX_CONN;
    for (int i = 0; i < limit; i++) if (ctx->conns.conns[i].in_use) n++;
    return n;
}

static void handle_get(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len, long now) {
    conn_t *a = &ctx->conns.conns[idx];
    size_t off = 0; const uint8_t *owner, *fname; size_t ownerlen, fnamelen;
    if (get_str(payload, len, &off, &owner, &ownerlen) != 0 ||
        get_str(payload, len, &off, &fname, &fnamelen) != 0 ||
        off + 1 != len) {
        close_with_error(ctx, idx, ERR_BAD_FRAME, "bad GET payload", now);
        return;
    }
    uint8_t streams_req = payload[off];

    if (a->username_len == (int)ownerlen && memcmp(a->username, owner, ownerlen) == 0) {
        send_err(a, 0, ERR_SELF_GET, "self get"); return;
    }
    int owner_conn = conn_find_by_username(&ctx->conns, (const char *)owner, ownerlen);
    if (owner_conn < 0) {
        send_err(a, 0, ERR_OWNER_OFFLINE, "owner offline"); return;
    }
    uint64_t size;
    if (!catalog_get_size(&ctx->catalog, (const char *)owner, ownerlen,
                           (const char *)fname, fnamelen, &size)) {
        send_err(a, 0, ERR_NOT_FOUND, "not found"); return;
    }
    if (session_count_for_source(&ctx->sessions, owner_conn) >= SESSIONS_PER_SOURCE) {
        conn_enqueue_frame(a, MSG_BUSY, 0, 0, 0, 0, NULL, 0); return;
    }
    int N = pick_streams(size, streams_req);
    if (count_conns_in_use(ctx) + 2 * N > ctx->conns.max_conn) {
        conn_enqueue_frame(a, MSG_BUSY, 0, 0, 0, 0, NULL, 0); return;
    }
    int sidx = session_alloc(&ctx->sessions, now);
    if (sidx < 0) {
        send_err(a, 0, ERR_FULL, "session table full"); return;
    }
    session_t *s = &ctx->sessions.sessions[sidx];
    s->conn_a = idx;
    s->conn_b = owner_conn;
    memcpy(s->requester, a->username, (size_t)a->username_len);
    s->requester_len = a->username_len;
    memcpy(s->owner, owner, ownerlen);
    s->owner_len = (int)ownerlen;
    memcpy(s->filename, fname, fnamelen);
    s->filename_len = (int)fnamelen;
    s->size = size;
    s->total_chunks = chunk_count_for_size(size);
    s->streams = N;
    s->token_a = random_token();
    do { s->token_b = random_token(); } while (s->token_b == s->token_a);

    uint8_t buf[8 + 4 + 1 + 4];
    size_t o = 0;
    put_u64(buf, size); o += 8;
    put_u32(buf + o, s->total_chunks); o += 4;
    buf[o++] = (uint8_t)N;
    put_u32(buf + o, s->token_a); o += 4;
    conn_enqueue_frame(a, MSG_GET_OK, 0, 0, s->transfer_id, 0, buf, o);

    uint8_t buf2[1 + USER_MAX_LEN + 1 + NAME_MAX_LEN + 8 + 4 + 1 + 4];
    size_t o2 = 0;
    put_str(buf2, sizeof buf2, &o2, a->username, (size_t)a->username_len);
    put_str(buf2, sizeof buf2, &o2, (const char *)fname, fnamelen);
    put_u64(buf2 + o2, size); o2 += 8;
    put_u32(buf2 + o2, s->total_chunks); o2 += 4;
    buf2[o2++] = (uint8_t)N;
    put_u32(buf2 + o2, s->token_b); o2 += 4;
    conn_enqueue_frame(&ctx->conns.conns[owner_conn], MSG_SEND_REQ, 0, 0,
                        s->transfer_id, 0, buf2, o2);
}

static void handle_cancel(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len,
                           const frame_header_t *hdr, long now) {
    (void)payload; (void)len;
    int sidx = session_find(&ctx->sessions, hdr->transfer_id);
    if (sidx < 0) return;
    if (ctx->sessions.sessions[sidx].conn_a != idx) return;
    session_teardown(ctx, sidx, NOTIFY_A_NONE, NOTIFY_B_ABORT, 0, now);
}

static void handle_session_ok_err(tracker_ctx_t *ctx, int idx, const frame_header_t *hdr,
                                   const uint8_t *payload, size_t len, long now) {
    int sidx = session_find(&ctx->sessions, hdr->transfer_id);
    if (sidx < 0) return;
    session_t *s = &ctx->sessions.sessions[sidx];
    if (idx == s->conn_a) {
        if (hdr->type == MSG_OK) {
            if (s->conn_b >= 0 && ctx->conns.conns[s->conn_b].in_use)
                send_ok(&ctx->conns.conns[s->conn_b], hdr->transfer_id);
        } else { /* ERR from A forwarded verbatim to B */
            if (s->conn_b >= 0 && ctx->conns.conns[s->conn_b].in_use)
                conn_enqueue_frame(&ctx->conns.conns[s->conn_b], MSG_ERR, 0, 0,
                                   hdr->transfer_id, 0, payload, len);
        }
        /* Give the just-enqueued forwarded message a head start over the
         * data channels' imminent close (see conn_try_flush's doc comment):
         * without this, the peer on the other end reliably sees its data
         * channels get EOF'd before the control message (which was only
         * just queued, not yet sent) arrives, and mistakes a clean finish
         * for CHANNEL_LOST. */
        if (s->conn_b >= 0) conn_try_flush(&ctx->conns.conns[s->conn_b]);
        close_session_data_conns(ctx, sidx, now);
        session_release(&ctx->sessions, sidx);
    } else if (idx == s->conn_b) {
        if (hdr->type == MSG_ERR) {
            uint16_t code = len >= 2 ? get_u16(payload) : 0;
            if (code == ERR_FILE_IO) {
                if (s->conn_a >= 0 && ctx->conns.conns[s->conn_a].in_use)
                    conn_enqueue_frame(&ctx->conns.conns[s->conn_a], MSG_SOURCE_GONE, 0, 0,
                                       hdr->transfer_id, 0, NULL, 0);
            } else {
                if (s->conn_a >= 0 && ctx->conns.conns[s->conn_a].in_use)
                    conn_enqueue_frame(&ctx->conns.conns[s->conn_a], MSG_ERR, 0, 0,
                                       hdr->transfer_id, 0, payload, len);
            }
            if (s->conn_a >= 0) conn_try_flush(&ctx->conns.conns[s->conn_a]);
            close_session_data_conns(ctx, sidx, now);
            session_release(&ctx->sessions, sidx);
        }
        /* OK from B is not part of the protocol (result travels A->T->B only);
         * ignore silently if it happens. */
    }
}

/* ---- control dispatch entry point ---- */

void handle_control_frame(tracker_ctx_t *ctx, int idx, const frame_header_t *hdr,
                           const uint8_t *payload, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    c->last_recv_ms = now;

    if (c->kind == CONN_NEW && hdr->type != MSG_JOIN) {
        send_err(c, 0, ERR_NOT_JOINED, "not joined");
        return;
    }
    if (c->kind == CONN_CONTROL && !c->joined && hdr->type != MSG_JOIN) {
        send_err(c, 0, ERR_NOT_JOINED, "not joined");
        return;
    }

    switch (hdr->type) {
    case MSG_JOIN: handle_join(ctx, idx, payload, hdr->length); break;
    case MSG_QUIT: handle_quit(ctx, idx, now); break;
    case MSG_SHARE: handle_share(ctx, idx, payload, hdr->length, now); break;
    case MSG_UNSHARE: handle_unshare(ctx, idx, payload, hdr->length, now); break;
    case MSG_LIST:
        if (hdr->length != 0) { close_with_error(ctx, idx, ERR_BAD_FRAME, "LIST has payload", now); break; }
        handle_list(ctx, idx);
        break;
    case MSG_SEARCH: handle_search(ctx, idx, payload, hdr->length, now); break;
    case MSG_GET: handle_get(ctx, idx, payload, hdr->length, now); break;
    case MSG_PING:
        if (hdr->length != 0) { close_with_error(ctx, idx, ERR_BAD_FRAME, "PING has payload", now); break; }
        handle_ping(ctx, idx);
        break;
    case MSG_CANCEL: handle_cancel(ctx, idx, payload, hdr->length, hdr, now); break;
    case MSG_OK:
    case MSG_ERR:
        if (hdr->transfer_id != 0) handle_session_ok_err(ctx, idx, hdr, payload, hdr->length, now);
        /* transfer_id==0 OK/ERR from a peer is not expected input; ignore. */
        break;
    default:
        close_with_error(ctx, idx, ERR_UNKNOWN_TYPE, "unexpected type", now);
        break;
    }
}

/* ---- DATA_JOIN and data relay (SPEC 7.2.2 data paragraphs) ---- */

static void data_join_fail(tracker_ctx_t *ctx, int idx, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    send_err(c, 0, ERR_BAD_TOKEN, "bad token");
    conn_mark_close(c, now);
}

static void handle_data_join(tracker_ctx_t *ctx, int idx, const frame_header_t *hdr,
                              const uint8_t *payload, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    if (c->kind != CONN_NEW) { data_join_fail(ctx, idx, now); return; }
    if (hdr->length != 1 + 4) { data_join_fail(ctx, idx, now); return; }
    uint8_t channel = payload[0];
    uint32_t token = get_u32(payload + 1);

    int sidx = session_find(&ctx->sessions, hdr->transfer_id);
    if (sidx < 0) { data_join_fail(ctx, idx, now); return; }
    session_t *s = &ctx->sessions.sessions[sidx];

    int role_is_a;
    if (token == s->token_a) role_is_a = 1;
    else if (token == s->token_b) role_is_a = 0;
    else { data_join_fail(ctx, idx, now); return; }

    if (channel >= s->streams) { data_join_fail(ctx, idx, now); return; }

    int *slot = role_is_a ? &s->data_a[channel] : &s->data_b[channel];
    if (*slot >= 0) { data_join_fail(ctx, idx, now); return; }

    c->kind = CONN_DATA;
    c->session_idx = sidx;
    c->role_is_a = role_is_a;
    c->channel = channel;
    c->matched = 0;
    *slot = idx;

    int other = role_is_a ? s->data_b[channel] : s->data_a[channel];
    if (other >= 0) {
        c->matched = 1;
        ctx->conns.conns[other].matched = 1;
        send_ok(&ctx->conns.conns[other], s->transfer_id);
        send_ok(c, s->transfer_id);
        s->channels_matched++;
        if (s->channels_matched == s->streams) {
            s->state = SESSION_ACTIVE;
            s->last_relay_ms = now;
        }
    }
}

void handle_data_frame(tracker_ctx_t *ctx, int idx, const frame_header_t *hdr,
                        const uint8_t *payload, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    if (hdr->type == MSG_DATA_JOIN) {
        handle_data_join(ctx, idx, hdr, payload, now);
        return;
    }
    if (c->kind != CONN_DATA || c->session_idx < 0) return; /* shouldn't happen */
    session_t *s = &ctx->sessions.sessions[c->session_idx];
    if (s->state != SESSION_ACTIVE) return;
    if (hdr->transfer_id != s->transfer_id) return;

    int from_b_to_a = (hdr->type == MSG_CHUNK || hdr->type == MSG_DONE);
    int from_a_to_b = (hdr->type == MSG_ACK || hdr->type == MSG_NACK || hdr->type == MSG_REQ_RANGE);
    if (from_b_to_a && c->role_is_a) return;   /* wrong direction, silently ignore */
    if (from_a_to_b && !c->role_is_a) return;
    if (!from_b_to_a && !from_a_to_b) return;

    int dest = c->role_is_a ? s->data_b[c->channel] : s->data_a[c->channel];
    if (dest < 0) return;
    conn_t *d = &ctx->conns.conns[dest];

    uint8_t hdrbuf[HEADER_LEN];
    frame_header_encode(hdr, hdrbuf);
    if (conn_enqueue_raw(d, hdrbuf, HEADER_LEN) != 0 ||
        (hdr->length > 0 && conn_enqueue_raw(d, payload, hdr->length) != 0)) {
        /* queue overflow on a data conn: treated by timer-based QUEUE_STALL/
         * SEND_QUEUE_MAX check in tracker_run_timers; nothing more to do here. */
    }
    s->last_relay_ms = now;
}

/* ---- close / cleanup (SPEC 7.1.1) ---- */

void tracker_begin_close(tracker_ctx_t *ctx, int idx, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    if (c->kind == CONN_CONTROL && c->joined) {
        catalog_remove_all_by_conn(&ctx->catalog, idx);
        for (int i = 0; i < MAX_SESSIONS; i++) {
            session_t *s = &ctx->sessions.sessions[i];
            if (!s->in_use) continue;
            if (s->conn_b == idx) {
                session_teardown(ctx, i, NOTIFY_A_SOURCE_GONE, NOTIFY_B_NONE, 0, now);
            } else if (s->conn_a == idx) {
                session_teardown(ctx, i, NOTIFY_A_NONE, NOTIFY_B_ABORT, 0, now);
            }
        }
    } else if (c->kind == CONN_DATA) {
        if (c->session_idx >= 0 && ctx->sessions.sessions[c->session_idx].in_use) {
            session_t *s = &ctx->sessions.sessions[c->session_idx];
            /* Don't escalate to CHANNEL_LOST immediately: SPEC 7.6 step 4
             * has the downloader close its data channels right after
             * sending the final OK/ERR on the (separate) control channel,
             * so a graceful data-conn close can race that control message.
             * Give it a short grace window; if the control message's own
             * handling closes the session first, this becomes a no-op
             * (session no longer in_use by the time the timer checks). */
            if (!s->data_closed_pending) {
                s->data_closed_pending = 1;
                s->data_closed_grace_until_ms = now + 300;
            }
        }
    }
    conn_mark_close(c, now);
}

void tracker_finalize_close(tracker_ctx_t *ctx, int idx, long now) {
    (void)now;
    conn_t *c = &ctx->conns.conns[idx];
    if (c->fd >= 0) close(c->fd);
    conn_release(&ctx->conns, idx);
}

/* ---- periodic timers (SPEC 7.1 step 4, 7.2.3, 7.3) ---- */

void tracker_run_timers(tracker_ctx_t *ctx, long now) {
    int limit = ctx->conns.max_conn < MAX_CONN ? ctx->conns.max_conn : MAX_CONN;

    /* partial frame timeout + control silence, for CONTROL conns */
    for (int i = 0; i < limit; i++) {
        conn_t *c = &ctx->conns.conns[i];
        if (!c->in_use || c->pending_close) continue;
        if (c->rb.partial_since_ms != 0 &&
            (now - c->rb.partial_since_ms) > PARTIAL_FRAME_TIMEOUT) {
            tracker_begin_close(ctx, i, now);
            send_err(c, 0, ERR_BAD_FRAME, "partial frame timeout");
            continue;
        }
        if (c->kind == CONN_CONTROL && c->joined &&
            (now - c->last_recv_ms) > CONTROL_SILENCE_TIMEOUT) {
            tracker_begin_close(ctx, i, now);
        }
    }

    /* session timeouts */
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &ctx->sessions.sessions[i];
        if (!s->in_use) continue;
        if (s->data_closed_pending && now >= s->data_closed_grace_until_ms) {
            session_teardown(ctx, i, NOTIFY_A_ERR, NOTIFY_B_ABORT, ERR_CHANNEL_LOST, now);
            continue;
        }
        if (s->state == SESSION_OPENING && (now - s->created_at_ms) > DATA_JOIN_TIMEOUT) {
            session_teardown(ctx, i, NOTIFY_A_ERR, NOTIFY_B_ABORT, ERR_DATA_JOIN_TIMEOUT, now);
            continue;
        }
        if (s->state == SESSION_ACTIVE) {
            int any_queue_nonempty = 0;
            for (int ch = 0; ch < s->streams; ch++) {
                if (s->data_a[ch] >= 0 && bq_size(&ctx->conns.conns[s->data_a[ch]].sendq) > 0) any_queue_nonempty = 1;
                if (s->data_b[ch] >= 0 && bq_size(&ctx->conns.conns[s->data_b[ch]].sendq) > 0) any_queue_nonempty = 1;
            }
            if (!any_queue_nonempty && (now - s->last_relay_ms) > SESSION_IDLE_TIMEOUT) {
                session_teardown(ctx, i, NOTIFY_A_ERR, NOTIFY_B_ABORT, ERR_NO_PROGRESS, now);
                continue;
            }
            for (int ch = 0; ch < s->streams; ch++) {
                int conns2[2] = { s->data_a[ch], s->data_b[ch] };
                for (int k = 0; k < 2; k++) {
                    int ci = conns2[k];
                    if (ci < 0) continue;
                    conn_t *cc = &ctx->conns.conns[ci];
                    size_t qs = bq_size(&cc->sendq);
                    if (qs >= SEND_QUEUE_MAX) {
                        session_teardown(ctx, i, NOTIFY_A_ERR, NOTIFY_B_ABORT, ERR_NO_PROGRESS, now);
                        goto next_session;
                    }
                    if (qs > QUEUE_HIGH) {
                        if (cc->own_queue_high_since_ms == 0) cc->own_queue_high_since_ms = now;
                        else if ((now - cc->own_queue_high_since_ms) > QUEUE_STALL_TIMEOUT) {
                            session_teardown(ctx, i, NOTIFY_A_ERR, NOTIFY_B_ABORT, ERR_NO_PROGRESS, now);
                            goto next_session;
                        }
                    } else {
                        cc->own_queue_high_since_ms = 0;
                    }
                }
            }
        }
        next_session: ;
    }

    /* backpressure: pair X/Y per data channel (SPEC 7.3) */
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &ctx->sessions.sessions[i];
        if (!s->in_use || s->state != SESSION_ACTIVE) continue;
        for (int ch = 0; ch < s->streams; ch++) {
            int x = s->data_b[ch]; /* B side */
            int y = s->data_a[ch]; /* A side */
            if (x < 0 || y < 0) continue;
            conn_t *cx = &ctx->conns.conns[x];
            conn_t *cy = &ctx->conns.conns[y];
            size_t qy = bq_size(&cy->sendq);
            if (qy > QUEUE_HIGH && !cx->paused) {
                cx->paused = 1; cx->queue_high_since_ms = now;
            } else if (qy < QUEUE_LOW && cx->paused) {
                cx->paused = 0; cx->queue_high_since_ms = 0;
            }
            size_t qx = bq_size(&cx->sendq);
            if (qx > QUEUE_HIGH && !cy->paused) {
                cy->paused = 1; cy->queue_high_since_ms = now;
            } else if (qx < QUEUE_LOW && cy->paused) {
                cy->paused = 0; cy->queue_high_since_ms = 0;
            }
        }
    }
}
