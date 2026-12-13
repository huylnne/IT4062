/* tracker/handlers.c — xử lý lệnh trên kênh điều khiển (SPEC 7.2.1),
 * mở phiên GET (SPEC 7.2.2), ghép cặp DATA_JOIN + chuyển tiếp dữ liệu
 * (SPEC 7.2.2), huỷ/kết thúc/đóng phiên (SPEC 7.2.3).
 */
#include "handlers.h"
#include "validate.h"
#include "util.h"
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>

/* Khởi tạo toàn bộ trạng thái của Tracker: bảng kết nối, catalog (danh sách
 * file đang chia sẻ), bảng phiên truyền file. Gọi đúng 1 lần lúc chương
 * trình khởi động, trước khi vào vòng lặp poll() chính (tracker/main.c). */
void tracker_ctx_init(tracker_ctx_t *ctx, int max_conn) {
    conn_table_init(&ctx->conns, max_conn);
    catalog_init(&ctx->catalog);
    session_table_init(&ctx->sessions);
}

/* ---- hàm phụ nhỏ ---- */

/* Gửi 1 frame OK rỗng (không kèm dữ liệu) cho kết nối c, ứng với transfer_id
 * tid (tid=0 với lệnh không thuộc phiên nào, vd JOIN/SHARE). */
static void send_ok(conn_t *c, uint32_t tid) {
    conn_enqueue_frame(c, MSG_OK, 0, 0, tid, 0, NULL, 0);
}

/* Gửi 1 frame ERR cho kết nối c: payload gồm mã lỗi (2 byte) + thông điệp
 * text ngắn (tối đa 100 ký tự, cắt bớt nếu dài hơn) để dễ debug khi đọc log. */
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

/* Báo lỗi cho 1 kết nối rồi đóng luôn kết nối đó (dùng khi lỗi nghiêm trọng
 * tới mức không thể tiếp tục đọc frame tiếp theo trên kết nối này, vd frame
 * sai định dạng). conn_mark_close chỉ đánh dấu "cần đóng", việc đóng thật
 * sự diễn ra sau ở vòng lặp chính, để ERR vừa gửi có cơ hội bay đi trước. */
static void close_with_error(tracker_ctx_t *ctx, int idx, uint16_t code,
                              const char *msg, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    send_err(c, 0, code, msg);
    conn_mark_close(c, now);
}

/* ---- kết thúc phiên ---- */

/* A = người tải (requester, nhận file). B = nguồn (owner, gửi file). Mỗi
 * phiên có thể cần báo cho A và/hoặc B biết lý do phiên kết thúc trước khi
 * đóng hẳn; 2 enum dưới liệt kê các kiểu thông báo có thể gửi cho mỗi bên. */
typedef enum { NOTIFY_A_NONE, NOTIFY_A_ERR, NOTIFY_A_SOURCE_GONE } notify_a_t;
typedef enum { NOTIFY_B_NONE, NOTIFY_B_ABORT } notify_b_t;

/* Đóng toàn bộ kênh dữ liệu (data channel) của 1 phiên — mỗi phiên có
 * s->streams kênh, mỗi kênh gồm 1 kết nối phía A và 1 kết nối phía B. */
static void close_session_data_conns(tracker_ctx_t *ctx, int idx, long now) {
    session_t *s = &ctx->sessions.sessions[idx];
    for (int c = 0; c < s->streams; c++) {
        if (s->data_a[c] >= 0) conn_mark_close(&ctx->conns.conns[s->data_a[c]], now);
        if (s->data_b[c] >= 0) conn_mark_close(&ctx->conns.conns[s->data_b[c]], now);
    }
}

/* Kết thúc 1 phiên truyền file: tuỳ na/nb mà báo cho A và/hoặc B biết lý do
 * (code), rồi đóng hết kênh dữ liệu của phiên và giải phóng session. Đây là
 * hàm trung tâm dùng ở mọi nơi phiên cần kết thúc sớm (CANCEL, SOURCE_GONE,
 * timeout, lỗi...), nên các hàm xử lý lỗi ở dưới đều gọi lại hàm này thay vì
 * tự viết lại logic đóng phiên. */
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
    /* Cho (các) thông điệp điều khiển vừa đưa vào hàng đợi cơ hội gửi đi
     * trước khi kênh dữ liệu sắp bị đóng (xem comment của conn_try_flush). */
    if (s->conn_a >= 0) conn_try_flush(&ctx->conns.conns[s->conn_a]);
    if (s->conn_b >= 0) conn_try_flush(&ctx->conns.conns[s->conn_b]);
    close_session_data_conns(ctx, idx, now);
    session_release(&ctx->sessions, idx);
}

/* ---- JOIN / QUIT / PING ---- */

/* Xử lý JOIN: peer vừa kết nối gửi tên định danh (username) để đăng ký với
 * Tracker. Kiểm tra lần lượt: payload đúng định dạng, chưa JOIN lần nào,
 * username hợp lệ, username chưa ai dùng — rồi mới đánh dấu kết nối là
 * CONN_CONTROL đã joined và trả OK. Đây là điều kiện tiên quyết: mọi lệnh
 * khác (SHARE, GET, LIST...) đều bị từ chối nếu chưa JOIN thành công (xem
 * handle_control_frame). */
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

/* Xử lý QUIT: peer chủ động xin thoát. Trả OK rồi đóng kết nối luôn — việc
 * dọn catalog/phiên liên quan diễn ra sau, ở tracker_begin_close khi kết
 * nối thực sự đóng. */
static void handle_quit(tracker_ctx_t *ctx, int idx, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    send_ok(c, 0);
    conn_mark_close(c, now);
}

/* Xử lý PING: chỉ đơn giản trả PONG, dùng để peer biết kênh điều khiển vẫn
 * còn sống (xem peer/link.c, PING_INTERVAL/PEER_SILENCE_TIMEOUT). */
static void handle_ping(tracker_ctx_t *ctx, int idx) {
    conn_t *c = &ctx->conns.conns[idx];
    conn_enqueue_frame(c, MSG_PONG, 0, 0, 0, 0, NULL, 0);
}

/* ---- SHARE / UNSHARE / LIST / SEARCH ---- */

/* Xử lý SHARE: peer công bố 1 file. Kiểm tra payload hợp lệ, tên file và
 * kích thước đúng giới hạn giao thức, và file này (theo tên) chưa được
 * chính peer đó chia sẻ trước đó — rồi thêm vào catalog chung. */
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

/* Kết thúc mọi phiên mà owner_conn đang là nguồn (B) và đúng tên file
 * filename, báo SOURCE_GONE cho người tải (A) (SPEC 7.2.1, lệnh UNSHARE). */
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

/* Xử lý UNSHARE: gỡ 1 file khỏi catalog của chính peer đang gọi. Nếu đang
 * có phiên tải nào dở dang lấy đúng file này từ peer đó, phải báo
 * SOURCE_GONE cho người tải (gone_sessions_for_file) trước khi trả OK —
 * nếu không người tải sẽ treo chờ dữ liệu không bao giờ tới. */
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

/* Gửi danh sách n file (chỉ số trong idxs, trỏ vào ctx->catalog.entries)
 * dưới dạng 1 hoặc nhiều frame MSG_LIST_RESP — dùng chung cho cả "list"
 * (toàn bộ catalog) và "search" (danh sách đã lọc theo từ khoá). Một frame
 * chỉ chứa tối đa LIST_ENTRIES_PER_FRAME mục để không vượt MAX_PAYLOAD;
 * frame cuối cùng được đánh dấu FLAG_LAST_FRAME để bên nhận biết khi nào
 * dừng đợi thêm. Trường hợp n == 0 (không có file nào) vẫn phải gửi đúng 1
 * frame rỗng kèm cờ LAST để bên nhận không chờ mãi. */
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
            if (off + 8 > sizeof buf) break; /* không thể xảy ra, vì LIST_ENTRIES_PER_FRAME đã tính đủ chỗ */
            put_u64(buf + off, e->size);
            off += 8;
        }
        put_u16(buf, (uint16_t)batch);
        pos += batch;
        uint8_t flags = (pos >= n) ? FLAG_LAST_FRAME : 0;
        conn_enqueue_frame(c, MSG_LIST_RESP, flags, 0, 0, 0, buf, off);
    }
}

/* Xử lý LIST: gom toàn bộ chỉ số catalog (theo đúng thứ tự thêm vào,
 * ctx->catalog.order) rồi gửi về bằng send_list_resp. */
static void handle_list(tracker_ctx_t *ctx, int idx) {
    conn_t *c = &ctx->conns.conns[idx];
    int idxs[MAX_CATALOG];
    int n = 0;
    for (int k = 0; k < ctx->catalog.count; k++) idxs[n++] = ctx->catalog.order[k];
    send_list_resp(c, ctx, idxs, n);
}

/* Xử lý SEARCH: giống LIST nhưng chỉ lấy những file có tên chứa từ khoá
 * (so sánh không phân biệt hoa/thường, ascii_ci_substr), rồi gửi về bằng
 * cùng hàm send_list_resp như LIST. */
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

/* ---- GET / mở phiên (SPEC 7.2.2) ---- */

/* Chọn số kênh dữ liệu (stream) sẽ dùng cho phiên tải: file nhỏ hơn
 * MULTI_STREAM_MIN_SIZE thì luôn dùng 1 kênh (nhiều kênh không đáng, tốn
 * thêm bắt tay TCP); ngược lại dùng đúng số peer yêu cầu nếu hợp lệ
 * (1/2/4/8), hoặc DEFAULT_STREAMS nếu peer không yêu cầu cụ thể (0). */
static int pick_streams(uint64_t size, uint8_t requested) {
    if (size < MULTI_STREAM_MIN_SIZE) return 1;
    if (requested == 1 || requested == 2 || requested == 4 || requested == 8) return requested;
    return DEFAULT_STREAMS;
}

/* Đếm số kết nối đang dùng (mọi loại: control + data), để biết còn đủ chỗ
 * mở thêm 2×N kết nối data (N kênh × 2 phía A/B) cho 1 phiên GET mới hay
 * không, tránh vượt quá sức chứa ctx->conns.max_conn. */
static int count_conns_in_use(tracker_ctx_t *ctx) {
    int n = 0;
    int limit = ctx->conns.max_conn < MAX_CONN ? ctx->conns.max_conn : MAX_CONN;
    for (int i = 0; i < limit; i++) if (ctx->conns.conns[i].in_use) n++;
    return n;
}

/* Xử lý GET — hàm quan trọng nhất file này: a (requester) xin tải 1 file từ
 * owner. Các bước kiểm tra lần lượt: không tự tải file của chính mình, chủ
 * file (owner) phải đang online, file phải còn trong catalog, nguồn chưa
 * vượt quá K=2 phiên đồng thời (SESSIONS_PER_SOURCE) — vượt thì trả BUSY
 * thay vì ERR vì lỗi này chỉ tạm thời, nên thử lại sau. Sau đó chọn số kênh
 * N (pick_streams) và kiểm tra còn đủ chỗ kết nối cho 2N kênh data mới
 * (count_conns_in_use) — cũng trả BUSY nếu không đủ.
 * Nếu mọi điều kiện đạt, cấp 1 phiên mới (session_alloc) với 2 token ngẫu
 * nhiên khác nhau (token_a cho requester, token_b cho owner) — token này
 * dùng để mỗi bên tự xác thực lúc mở kênh dữ liệu (xem handle_data_join).
 * Cuối cùng gửi GET_OK cho a (kèm size/total_chunks/N/token_a) và SEND_REQ
 * cho owner (kèm tên requester/file/size/total_chunks/N/token_b) — từ đây 2
 * bên tự mở N kênh dữ liệu bằng DATA_JOIN kèm đúng token của mình. */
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
    if (session_downloader_busy(&ctx->sessions, idx)) {
        send_err(a, 0, ERR_BUSY_DOWNLOAD, "already downloading"); return;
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

/* Xử lý CANCEL: chỉ chính requester (conn_a) của phiên mới được huỷ phiên
 * đó (idx phải khớp conn_a, không thì bỏ qua lặng lẽ — tránh 1 peer khác
 * huỷ ké phiên không phải của mình). Huỷ xong thì báo ABORT cho nguồn (B),
 * không cần báo gì lại cho A vì chính A là người gửi CANCEL. */
static void handle_cancel(tracker_ctx_t *ctx, int idx, const uint8_t *payload, size_t len,
                           const frame_header_t *hdr, long now) {
    (void)payload; (void)len;
    int sidx = session_find(&ctx->sessions, hdr->transfer_id);
    if (sidx < 0) return;
    if (ctx->sessions.sessions[sidx].conn_a != idx) return;
    session_teardown(ctx, sidx, NOTIFY_A_NONE, NOTIFY_B_ABORT, 0, now);
}

/* Xử lý OK/ERR đi kèm transfer_id (tức là thông điệp "kết quả cuối" của 1
 * phiên, không phải JOIN/SHARE...): đây là lúc 1 bên báo cho Tracker biết
 * phiên đã xong (OK) hay gặp lỗi (ERR), Tracker chuyển tiếp kết quả đó cho
 * bên còn lại rồi đóng hẳn phiên — không ai gửi nhầm địa chỉ lại vì không
 * phải A thì phải B, hàm dưới xử lý riêng 2 trường hợp:
 *  - Nếu từ A (requester, người tải): OK nghĩa là tải xong, báo lại OK cho
 *    B (nguồn); ERR thì chuyển nguyên văn lỗi đó cho B biết.
 *  - Nếu từ B (nguồn): chỉ ERR mới có nghĩa (B không bao giờ tự gửi OK,
 *    kết quả cuối luôn đi theo chiều A->Tracker->B, xem comment cuối hàm).
 *    Lỗi đọc file (ERR_FILE_IO) được dịch thành SOURCE_GONE báo cho A, vì
 *    với A thì "nguồn đọc file lỗi" và "nguồn biến mất" là cùng một trải
 *    nghiệm (không nhận được file nữa); các lỗi khác thì chuyển nguyên văn.
 * Cả 2 nhánh đều đóng kênh dữ liệu và giải phóng phiên sau khi báo xong. */
static void handle_session_ok_err(tracker_ctx_t *ctx, int idx, const frame_header_t *hdr,
                                   const uint8_t *payload, size_t len, long now) {
    int sidx = session_find(&ctx->sessions, hdr->transfer_id);
    if (sidx < 0) return;
    session_t *s = &ctx->sessions.sessions[sidx];
    if (idx == s->conn_a) {
        if (hdr->type == MSG_OK) {
            if (s->conn_b >= 0 && ctx->conns.conns[s->conn_b].in_use)
                send_ok(&ctx->conns.conns[s->conn_b], hdr->transfer_id);
        } else { /* ERR từ A thì chuyển nguyên văn cho B */
            if (s->conn_b >= 0 && ctx->conns.conns[s->conn_b].in_use)
                conn_enqueue_frame(&ctx->conns.conns[s->conn_b], MSG_ERR, 0, 0,
                                   hdr->transfer_id, 0, payload, len);
        }
        /* Cho thông điệp vừa chuyển tiếp cơ hội gửi đi trước khi kênh dữ
         * liệu sắp đóng (xem comment của conn_try_flush): nếu không, phía
         * bên kia gần như chắc chắn thấy kênh dữ liệu bị đóng (EOF) trước
         * khi thông điệp điều khiển (vừa đưa vào hàng đợi, chưa kịp gửi)
         * tới nơi, rồi hiểu nhầm 1 lần kết thúc bình thường thành
         * CHANNEL_LOST. */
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
        /* OK từ B không có trong giao thức (kết quả luôn đi theo chiều
         * A->Tracker->B); nếu lỡ xảy ra thì bỏ qua lặng lẽ. */
    }
}

/* ---- điểm vào phân loại lệnh điều khiển ---- */

/* Điểm vào chính cho mọi frame đến trên kênh điều khiển: cập nhật thời điểm
 * nhận gần nhất (dùng cho CONTROL_SILENCE_TIMEOUT ở tracker_run_timers),
 * chặn mọi lệnh khác ngoài JOIN nếu kết nối chưa JOIN xong, rồi phân loại
 * theo hdr->type và gọi đúng handle_* tương ứng. Vài lệnh không mang
 * payload (LIST, PING) được kiểm tra length == 0 ngay tại đây thay vì
 * trong hàm con, vì đây là lỗi chung cho cả 2 lệnh. */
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
        /* OK/ERR với transfer_id==0 từ 1 peer là input không hợp lệ, bỏ qua. */
        break;
    default:
        close_with_error(ctx, idx, ERR_UNKNOWN_TYPE, "unexpected type", now);
        break;
    }
}

/* ---- DATA_JOIN và chuyển tiếp dữ liệu (SPEC 7.2.2, phần data) ---- */

/* Từ chối 1 kết nối data mới mở không hợp lệ (token sai, phiên không tồn
 * tại, kênh đã có người giữ...) bằng cách báo lỗi rồi đóng luôn — kết nối
 * data không có khái niệm "thử lại trên cùng kết nối" như control. */
static void data_join_fail(tracker_ctx_t *ctx, int idx, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    send_err(c, 0, ERR_BAD_TOKEN, "bad token");
    conn_mark_close(c, now);
}

/* Xử lý DATA_JOIN: 1 kết nối TCP mới (chưa JOIN, đang CONN_NEW) tự giới
 * thiệu "tôi là kênh dữ liệu số channel của phiên transfer_id, đây là
 * token của tôi". Token xác định kết nối này thuộc về bên nào (role_is_a:
 * token_a = requester, token_b = owner) — đây là cách Tracker biết chắc 2
 * kết nối data ghép cặp đúng người đúng phiên mà không cần xác thực lại
 * username (phiên GET đã random ra token rồi, chỉ ai thực sự nhận được
 * GET_OK/SEND_REQ mới biết token của mình).
 * Sau khi xác thực xong, lưu idx vào đúng ô (data_a/data_b[channel]). Nếu
 * phía bên kia của kênh này cũng đã join trước đó (other >= 0), nghĩa là
 * kênh đã ghép đủ cặp — báo OK cho cả 2 bên, và nếu đây là kênh cuối cùng
 * ghép xong (channels_matched == streams) thì chuyển phiên sang
 * SESSION_ACTIVE, bắt đầu cho phép chuyển tiếp dữ liệu thật (handle_data_frame). */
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

/* Điểm vào chính cho mọi frame đến trên 1 kết nối data: DATA_JOIN thì giao
 * cho handle_data_join; còn lại (CHUNK/ACK/NACK/REQ_RANGE/DONE) là dữ liệu
 * thật cần chuyển tiếp — đây chính là phần "Tracker chỉ relay, không đọc
 * hiểu nội dung" (chỉ copy nguyên header + payload sang kết nối bên kia).
 * Kiểm tra chiều đi đúng vai trò trước khi chuyển (vd CHUNK/DONE chỉ được
 * phép đi từ B->A, vì B là nguồn gửi dữ liệu, A là người tải gửi ACK/NACK
 * ngược lại) — sai chiều thì âm thầm bỏ qua, không báo lỗi (coi như dữ
 * liệu rác từ 1 bên lỗi, không đáng phải huỷ cả phiên). */
void handle_data_frame(tracker_ctx_t *ctx, int idx, const frame_header_t *hdr,
                        const uint8_t *payload, long now) {
    conn_t *c = &ctx->conns.conns[idx];
    if (hdr->type == MSG_DATA_JOIN) {
        handle_data_join(ctx, idx, hdr, payload, now);
        return;
    }
    if (c->kind != CONN_DATA || c->session_idx < 0) return; /* không nên xảy ra */
    session_t *s = &ctx->sessions.sessions[c->session_idx];
    if (s->state != SESSION_ACTIVE) return;
    if (hdr->transfer_id != s->transfer_id) return;

    int from_b_to_a = (hdr->type == MSG_CHUNK || hdr->type == MSG_DONE);
    int from_a_to_b = (hdr->type == MSG_ACK || hdr->type == MSG_NACK || hdr->type == MSG_REQ_RANGE);
    if (from_b_to_a && c->role_is_a) return;   /* sai chiều, âm thầm bỏ qua */
    if (from_a_to_b && !c->role_is_a) return;
    if (!from_b_to_a && !from_a_to_b) return;

    int dest = c->role_is_a ? s->data_b[c->channel] : s->data_a[c->channel];
    if (dest < 0) return;
    conn_t *d = &ctx->conns.conns[dest];

    uint8_t hdrbuf[HEADER_LEN];
    frame_header_encode(hdr, hdrbuf);
    if (conn_enqueue_raw(d, hdrbuf, HEADER_LEN) != 0 ||
        (hdr->length > 0 && conn_enqueue_raw(d, payload, hdr->length) != 0)) {
        /* hàng đợi gửi của kết nối data bị đầy: việc này được timer
         * QUEUE_STALL/SEND_QUEUE_MAX ở tracker_run_timers xử lý sau, ở đây
         * không cần làm gì thêm. */
    }
    s->last_relay_ms = now;
}

/* ---- đóng / dọn dẹp kết nối (SPEC 7.1.1) ---- */

/* Bắt đầu đóng 1 kết nối (đánh dấu pending_close, đóng thật sự diễn ra sau
 * ở tracker_finalize_close). Tuỳ loại kết nối mà phải dọn thêm:
 *  - kết nối control đã JOIN: xoá mọi file peer này đang chia sẻ khỏi
 *    catalog, và kết thúc mọi phiên liên quan — nếu peer này là nguồn (B)
 *    thì báo SOURCE_GONE cho người tải, nếu là requester (A) thì báo ABORT
 *    cho nguồn.
 *  - kết nối data: không huỷ phiên ngay (xem comment bên dưới, cần đợi 1
 *    khoảng ân hạn ngắn vì có thể đây chỉ là 1 phần của việc đóng kết nối
 *    data bình thường sau khi tải xong, không phải mất kết nối thật sự). */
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
            /* Không vội coi là CHANNEL_LOST ngay: theo SPEC 7.6 bước 4,
             * người tải đóng kênh dữ liệu ngay sau khi gửi OK/ERR cuối cùng
             * trên kênh điều khiển (kênh riêng) — nên việc đóng kết nối
             * data "đàng hoàng" này có thể đến trước hoặc sau thông điệp
             * điều khiển đó một chút. Cho 1 khoảng ân hạn ngắn; nếu thông
             * điệp điều khiển tự nó đã đóng phiên trước rồi thì đoạn này
             * coi như không làm gì (lúc timer kiểm tra, phiên đã not in_use). */
            if (!s->data_closed_pending) {
                s->data_closed_pending = 1;
                s->data_closed_grace_until_ms = now + 300;
            }
        }
    }
    conn_mark_close(c, now);
}

/* Đóng thật sự 1 kết nối đã được đánh dấu pending_close trước đó (từ
 * tracker_begin_close): đóng fd hệ điều hành rồi trả slot về bảng kết nối
 * để dùng lại. Tách riêng 2 bước (begin/finalize) để vòng lặp poll() chính
 * không xoá kết nối đang duyệt dở giữa chừng (xem comment ở peer/main.c
 * và tracker/main.c về việc dọn kết nối ở cuối mỗi vòng lặp). */
void tracker_finalize_close(tracker_ctx_t *ctx, int idx, long now) {
    (void)now;
    conn_t *c = &ctx->conns.conns[idx];
    if (c->fd >= 0) close(c->fd);
    conn_release(&ctx->conns, idx);
}

/* ---- các bộ đếm giờ định kỳ (SPEC 7.1 bước 4, 7.2.3, 7.3) ---- */

/* Gọi mỗi vòng lặp poll() của Tracker (tracker/main.c) để xử lý mọi thứ
 * "tự phát theo thời gian", không gắn với 1 frame cụ thể nào: kết nối im
 * lặng quá lâu, phiên không tiến triển, hàng đợi gửi bị nghẽn... Chia làm
 * 3 phần độc lập theo đúng thứ tự dưới đây. */
void tracker_run_timers(tracker_ctx_t *ctx, long now) {
    int limit = ctx->conns.max_conn < MAX_CONN ? ctx->conns.max_conn : MAX_CONN;

    /* Phần 1: với mọi kết nối control — huỷ nếu gửi dở 1 frame quá lâu
     * (partial frame timeout, nghi ngờ peer bị treo/mạng đứt giữa chừng
     * khi đang gửi), hoặc đã JOIN mà im lặng quá CONTROL_SILENCE_TIMEOUT
     * (không PING/PONG, không lệnh gì — coi như mất kết nối thật sự). */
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

    /* Phần 2: với mọi phiên đang tồn tại — kiểm tra các kiểu "hết giờ":
     *  - data_closed_pending: đã qua đủ 300ms ân hạn (xem tracker_begin_close)
     *    mà phiên vẫn chưa được dọn qua đường khác -> coi là CHANNEL_LOST.
     *  - SESSION_OPENING quá lâu mà chưa đủ DATA_JOIN (2 bên chưa mở hết
     *    kênh dữ liệu) -> DATA_JOIN_TIMEOUT.
     *  - SESSION_ACTIVE mà không còn hàng đợi nào dở và không có frame nào
     *    chuyển tiếp qua quá SESSION_IDLE_TIMEOUT -> NO_PROGRESS (nghi ngờ
     *    1 bên bị treo nhưng kết nối TCP chưa kịp báo đứt).
     *  - SESSION_ACTIVE mà hàng đợi gửi của 1 kênh dữ liệu đầy hẳn
     *    (SEND_QUEUE_MAX) -> huỷ ngay; hoặc chỉ cao (QUEUE_HIGH) nhưng kẹt
     *    ở mức đó quá QUEUE_STALL_TIMEOUT (bên nhận đọc quá chậm, dữ liệu
     *    ùn lại dai dẳng) -> cũng huỷ, đều báo NO_PROGRESS. */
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

    /* Phần 3: điều tiết ngược (backpressure) giữa 2 phía mỗi kênh dữ liệu
     * (SPEC 7.3) — khi hàng đợi gửi về phía này (x hoặc y) đầy cao
     * (QUEUE_HIGH), tạm dừng (paused=1) đọc dữ liệu từ phía bên kia tương
     * ứng, để không chất thêm dữ liệu vào hàng đợi đã đầy; khi vơi xuống
     * dưới QUEUE_LOW thì mở lại. Đây là cách Tracker tự bảo vệ bộ nhớ của
     * chính nó khi 1 bên (vd người tải) đọc chậm hơn nguồn gửi. */
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &ctx->sessions.sessions[i];
        if (!s->in_use || s->state != SESSION_ACTIVE) continue;
        for (int ch = 0; ch < s->streams; ch++) {
            int x = s->data_b[ch]; /* phía B (nguồn) */
            int y = s->data_a[ch]; /* phía A (người tải) */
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
