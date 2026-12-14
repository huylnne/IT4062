/* peer/upload.c — phiên gửi file (vai trò nguồn): pread tuần tự + SHA-256
 * tính dần, cửa sổ gửi riêng cho từng kênh, gửi lại khi lỗi (SPEC 7.5).
 */
#include "upload.h"
#include "link.h"
#include "shares.h"
#include "fault.h"
#include "crc32.h"
#include "cipher.h"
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

/* Số phiên upload đang dùng; main.c dùng để kiểm tra điều kiện
 * --exit-when-idle. */
int upload_count_active(peer_ctx_t *ctx) {
    int n = 0;
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) if (ctx->uploads[i].in_use) n++;
    return n;
}

/* Đúng nếu có phiên upload nào đang hoạt động mang đúng transfer id này;
 * nhờ vậy link.c định tuyến 1 sự kiện phiên trên kênh điều khiển tới
 * upload.c hay download.c mà không cần module nào biết cấu trúc bảng phiên
 * của module kia. */
int upload_owns_tid(peer_ctx_t *ctx, uint32_t tid) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++)
        if (ctx->uploads[i].in_use && ctx->uploads[i].tid == tid) return 1;
    return 0;
}

/* Tìm phiên upload đang dùng mang transfer id `tid`, trả về NULL nếu không có. */
static upload_session_t *find_by_tid(peer_ctx_t *ctx, uint32_t tid) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++)
        if (ctx->uploads[i].in_use && ctx->uploads[i].tid == tid) return &ctx->uploads[i];
    return NULL;
}

/* Mở 1 kết nối TCP non-blocking tới cổng data của Tracker (cùng host/port
 * với kênh điều khiển; Tracker tự phân biệt nhờ payload của MSG_DATA_JOIN).
 * Nhận cả địa chỉ IP dạng chấm lẫn hostname. Trả về fd (có thể vẫn đang kết
 * nối dở) hoặc -1 nếu thất bại. */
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

/* Đóng gói 1 frame giao thức (header + payload tuỳ chọn, CRC32 tính trên
 * payload) rồi nối byte của nó vào cuối hàng đợi gửi của kênh ch. */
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

/* Đóng hết socket kênh dữ liệu và file nguồn của 1 phiên upload đã xong/bị
 * huỷ, giải phóng các mảng theo dõi từng chunk, rồi xoá trắng slot để lần
 * sau upload_on_send_req có thể dùng lại. */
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

/* In dòng STATS tóm tắt các bộ đếm trong suốt đời 1 phiên upload, luôn in
 * ngay trước dòng kết thúc SENT_OK/SENT_ABORTED. */
static void print_stats(upload_session_t *s) {
    printf("STATS role=source tid=%u chunks=%u sent=%ld resent=%ld max_inflight=%ld\n",
           s->tid, s->total_chunks, s->sent_frames, s->resent_frames, s->max_inflight_seen);
}

/* Xử lý SEND_REQ từ Tracker: kiểm tra file/size/số chunk yêu cầu còn khớp
 * với những gì đang thực sự chia sẻ, mở file, rồi bắt đầu kết nối `streams`
 * kênh dữ liệu. Nếu kiểm tra/mở file thất bại thì trả ERR thẳng trên kênh
 * điều khiển (không tạo phiên trong trường hợp đó). Việc cấp 1 slot phiên
 * trống dựa trên giả định Tracker đã tự giới hạn K=SESSIONS_PER_SOURCE
 * rồi, nên hết slot ở đây không phải tình huống bình thường. */
void upload_on_send_req(peer_ctx_t *ctx, uint32_t tid, const char *requester, size_t requester_len,
                         const char *filename, size_t filename_len, uint64_t size,
                         uint32_t total_chunks, uint8_t streams, uint32_t token) {
    upload_session_t *s = NULL;
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) if (!ctx->uploads[i].in_use) { s = &ctx->uploads[i]; break; }
    if (!s) return; /* Tracker đã tự giới hạn SESSIONS_PER_SOURCE; không có gì hợp lý để làm thêm */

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

/* Tracker xác nhận bên nhận đã nhận và kiểm tra xong toàn bộ file: in dòng
 * stats/SENT_OK cuối cùng rồi giải phóng phiên. */
void upload_on_session_ok(peer_ctx_t *ctx, uint32_t tid) {
    upload_session_t *s = find_by_tid(ctx, tid);
    if (!s) return;
    print_stats(s);
    printf("SENT_OK tid=%u name=%.*s\n", tid, s->filename_len, s->filename);
    teardown(s);
}

/* Tracker báo phiên thất bại (lỗi phía bên nhận, vd sai hash hoặc bên nhận
 * tự phát hiện hết giờ): in stats/SENT_ABORTED kèm lý do rồi giải phóng
 * phiên. */
void upload_on_session_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code) {
    upload_session_t *s = find_by_tid(ctx, tid);
    if (!s) return;
    print_stats(s);
    printf("SENT_ABORTED tid=%u reason=%s\n", tid, err_code_name(code));
    teardown(s);
}

/* Tracker/requester chủ động huỷ phiên này (reason = 0 nghĩa là CANCELLED
 * đơn thuần, không phải mã lỗi nào); in stats/SENT_ABORTED rồi giải phóng
 * phiên. */
void upload_on_abort(peer_ctx_t *ctx, uint32_t tid, uint16_t reason) {
    upload_session_t *s = find_by_tid(ctx, tid);
    if (!s) return;
    print_stats(s);
    if (reason == 0) printf("SENT_ABORTED tid=%u reason=CANCELLED\n", tid);
    else printf("SENT_ABORTED tid=%u reason=%s\n", tid, err_code_name(reason));
    teardown(s);
}

/* Quyết định bỏ cuộc của chính phía nguồn (vd hết số lần gửi lại cho phép,
 * lỗi đọc file cục bộ, mất kênh dữ liệu): báo cho Tracker bằng MSG_ERR để
 * Tracker báo tiếp cho bên nhận, rồi tự dọn phiên cục bộ. Khác với
 * upload_on_session_err/_abort (do Tracker báo xuống), nhánh này tự phát
 * sinh ngay tại đây. */
static void abort_local(peer_ctx_t *ctx, upload_session_t *s, uint16_t code) {
    uint8_t buf[2]; put_u16(buf, code);
    link_send_frame(ctx, MSG_ERR, 0, s->tid, buf, 2);
    /* Cố gắng hết sức (không đảm bảo 100%): cho ERR cơ hội gửi đi trước khi
     * các kênh dữ liệu của chính mình bị đóng (EOF), xem comment của
     * link_flush_blocking. */
    link_flush_blocking(ctx, 200);
    print_stats(s);
    printf("SENT_ABORTED tid=%u reason=%s\n", s->tid, err_code_name(code));
    teardown(s);
}

/* Đọc lại chunk k từ đĩa rồi gửi lại trên đúng kênh của nó (kênh = k %
 * streams, cố định suốt vòng đời chunk), tăng bộ đếm số lần gửi lại. Huỷ
 * phiên với ERR_TIMEOUT nếu vượt quá MAX_RETRIES, vì lúc đó coi như gửi
 * lại thêm cũng vô ích. */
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
    /* crc32 phải tính trên bản rõ (đúng dữ liệu bên nhận sẽ giải mã ra),
     * không phải bản mã hoá, nên phải tính crc32 trước khi gọi cipher_xor
     * — theo đúng quy ước như try_send_pending bên dưới. Không dùng được
     * enqueue_ch_frame ở đây vì nó sẽ tính crc32 trên bất kỳ byte nào được
     * đưa vào, tức là bản đã mã hoá rồi. */
    uint32_t crc = crc32_compute(buf, len);
    if (ctx->data_key_len > 0) cipher_xor(ctx->data_key, ctx->data_key_len, s->tid, k, buf, len);
    upload_channel_t *ch = &s->ch[c];
    uint8_t hdrbuf[HEADER_LEN];
    frame_header_t h = {0};
    h.magic = MAGIC; h.version = PROTO_VERSION; h.type = MSG_CHUNK;
    h.transfer_id = s->tid; h.chunk_id = k; h.length = len; h.crc32 = crc;
    frame_header_encode(&h, hdrbuf);
    bq_append(&ch->sendq, hdrbuf, HEADER_LEN);
    bq_append(&ch->sendq, buf, len);
    s->chunk_sent_at[k] = now;
    s->sent_frames++; s->resent_frames++;
}

/* Đẩy hàng đợi "đọc trước" của kênh c ra đường truyền, tối đa bằng số nhỏ
 * hơn giữa phần chia đều của kênh (RWND_SLOTS/streams) và rwnd bên nhận
 * báo về (hoặc giá trị ép bằng --fault-fixed-window), và chỉ khi hàng đợi
 * gửi (sendq) còn dưới SOURCE_QUEUE_PAUSE. Cũng áp dụng mô phỏng lỗi (làm
 * hỏng/rớt ở lần gửi đầu) cho từng chunk tại đây. 1 mục DONE_MARKER nghĩa
 * là "gửi MSG_DONE cho kênh này"; nó luôn ở cuối hàng đợi và bị tiêu thụ
 * khi gặp tới. */
static void try_send_pending(peer_ctx_t *ctx, upload_session_t *s, int c, long now) {
    upload_channel_t *ch = &s->ch[c];
    if (!ch->joined) return;
    int quota = RWND_SLOTS / s->streams;
    uint32_t cap;
    if (ctx->fault.fixed_window > 0) {
        /* PEER_FIXED_WINDOW (SPEC 8.3): bỏ qua rwnd hoàn toàn. */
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
        /* crc32 được tính trên byte gốc trước (đúng SPEC 8.3: "sau khi tính
         * crc32, đảo một bit"), nên lần gửi đầu bị cố ý làm hỏng vẫn mang
         * đúng crc32 *gốc* — nhờ vậy bên nhận phát hiện được là dữ liệu đã
         * hỏng. */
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
            /* Mã hoá sau cùng, sau khi đã cố ý làm hỏng (nếu có) ở trên:
             * crc vẫn giữ nguyên giá trị của bản rõ (nên lần gửi đầu bị
             * làm hỏng vẫn phát hiện được sau khi bên nhận giải mã), còn
             * cái thực sự đi trên đường truyền là bản mã hoá của đúng nội
             * dung buf lúc này (dù có bị làm hỏng hay không). Không làm gì
             * (no-op) nếu không truyền --key (data_key_len == 0), nên hành
             * vi/test với bản rõ mặc định không bị ảnh hưởng. */
            if (ctx->data_key_len > 0) cipher_xor(ctx->data_key, ctx->data_key_len, s->tid, k, buf, len);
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

/* Đọc trước tuần tự, đi trước phần đã nằm trong hàng đợi của từng kênh,
 * đồng thời cập nhật dần SHA-256 của cả file ngay trong lúc đọc, nên không
 * bao giờ cần đọc lại file lần 2 chỉ để tính hash. Dừng (stall) *toàn bộ*
 * phiên (không chỉ 1 kênh) ngay khi hàng đợi pending_chunks của bất kỳ
 * kênh nào chạm UPLOAD_READAHEAD_MAX, để giới hạn bộ nhớ dùng mà vẫn đọc
 * đúng thứ tự chunk tăng dần (SPEC 7.5). Khi mọi chunk đã được xếp hàng
 * xong, chốt hash và thêm 1 DONE_MARKER vào hàng đợi mỗi kênh. read_done==2
 * là giá trị cờ riêng nghĩa là "huỷ vì lỗi đọc", khác với "đã đọc xong". */
static void read_ahead(upload_session_t *s) {
    if (s->read_done) return;
    while (s->next_read_chunk < s->total_chunks) {
        int c = (int)(s->next_read_chunk % (uint32_t)s->streams);
        if (s->ch[c].pending_count >= UPLOAD_READAHEAD_MAX) return; /* dừng cả phiên, SPEC 7.5 */
        uint32_t k = s->next_read_chunk;
        uint32_t len = (k == s->total_chunks - 1) ?
            (uint32_t)(s->size - (uint64_t)(s->total_chunks - 1) * CHUNK_SIZE) : CHUNK_SIZE;
        uint8_t buf[CHUNK_SIZE];
        ssize_t n = pread(s->fd_file, buf, len, (off_t)k * CHUNK_SIZE);
        if (n != (ssize_t)len) { s->read_done = 2; return; } /* 2 = cờ báo lỗi đọc */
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

/* Xử lý 1 frame nhận được trên kênh c của kết nối dữ liệu tới bên nhận:
 * MSG_OK đánh dấu kênh đã joined (để try_send_pending có thể bắt đầu dùng
 * nó); MSG_ERR nghĩa là bên nhận đã bỏ kênh này; MSG_ACK gỡ 1 chunk đang
 * bay khỏi trạng thái inflight (trừ khi chỉ là FLAG_WINDOW_UPDATE đơn
 * thuần); MSG_NACK và MSG_REQ_RANGE đều kích hoạt gửi lại ngay các chunk
 * còn đang inflight (REQ_RANGE báo cả 1 khoảng [first,last] theo bước nhảy
 * stride, dùng khi mất gói rải rác nhiều chunk). */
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

/* Lặp lại việc tách và xử lý từng frame đã có sẵn trong recv_buf của kênh c
 * (recvbuf_extract trả về 0 khi không còn frame nào). Lỗi định dạng/giao
 * thức (r < 0) huỷ cả phiên với lý do mất kênh, vì từ đây không còn đọc
 * hiểu được luồng byte nữa; thoát sớm nếu xử lý 1 frame đã lỡ huỷ phiên rồi
 * (s->in_use bị xoá). */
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

/* Xem cách tách drain_frames/service_readable ở tracker/main.c: phải tách
 * frame ra ngay sau MỖI lần read(), không phải chỉ 1 lần ở cuối đợt đọc,
 * vì 1 kênh dữ liệu có thể mang liền mấy frame CHUNK kích thước đầy, mà
 * RECV_BUF chỉ chứa được vài frame như vậy cùng lúc. */
static void service_channel_readable(peer_ctx_t *ctx, upload_session_t *s, int c, long now) {
    for (int i = 0; i < READ_BURST; i++) {
        upload_channel_t *ch = &s->ch[c];
        size_t cap_before = RECV_BUF - ch->rb.len;
        ssize_t n = recvbuf_read_fd(&ch->rb, ch->fd);
        if (n > 0) {
            /* đã nối thêm vào buffer tại chỗ */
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

/* Xử lý POLLOUT trên socket 1 kênh: nếu connect() vẫn đang chờ, kiểm tra
 * SO_ERROR xem đã thành công chưa (đóng fd nếu thất bại, khi đó nơi gọi sẽ
 * thấy fd == -1); nếu không thì đẩy ra socket càng nhiều dữ liệu trong
 * hàng đợi gửi càng tốt, tuỳ kernel chấp nhận được bao nhiêu ngay lúc này. */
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

/* Thêm fd của mọi kênh upload đang hoạt động vào mảng pfds của vòng lặp
 * poll() chính, luôn theo dõi khả năng đọc, cộng thêm khả năng ghi khi
 * đang kết nối dở hoặc còn byte chưa gửi hết. Dừng thêm khi chạm cap thay
 * vì ghi tràn ra ngoài pfds. */
void upload_collect_pollfds(peer_ctx_t *ctx, struct pollfd *pfds, int *n, int cap) {
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) {
        upload_session_t *s = &ctx->uploads[i];
        if (!s->in_use) continue;
        for (int c = 0; c < s->streams; c++) {
            upload_channel_t *ch = &s->ch[c];
            if (ch->fd < 0) continue;
            if (*n >= cap) return;
            short events = POLLIN;
            if (ch->connecting || bq_size(&ch->sendq) > 0) events |= POLLOUT;
            pfds[*n].fd = ch->fd;
            pfds[*n].events = events;
            (*n)++;
        }
    }
}

/* Điểm vào từ vòng lặp chính cho 1 fd đã sẵn sàng: tìm phiên/kênh upload
 * nào sở hữu fd đó rồi xử lý. 1 kênh vừa kết nối xong (cờ connecting vừa
 * tắt sau khi service_channel_writable kiểm tra SO_ERROR) lập tức gửi bắt
 * tay MSG_DATA_JOIN (số hiệu kênh + token phiên) để bên nhận biết socket
 * này thuộc về đúng phiên/kênh nào. */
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

/* Việc cần làm mỗi tick cho mọi phiên upload đang hoạt động: tiếp tục đọc
 * trước, đẩy đi những gì mỗi kênh có thể gửi lúc này, và gửi lại các chunk
 * đã bay quá lâu (quá CHUNK_ACK_TIMEOUT mà chưa ACK). Cũng là nơi hiện
 * thực --fault-close-channel để test (SPEC 8.3). */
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
                /* kênh đang tắc nghẽn: không tính hết giờ cho các chunk mà
                 * ta đơn giản là chưa kịp đẩy ra đường truyền (SPEC 7.5). */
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
        /* fault-close-channel: sau khi đã gửi đủ 10 frame CHUNK trên kênh
         * mục tiêu, đột ngột đóng socket của nó (SPEC 8.3). */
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

/* Hook không dùng tới, giữ lại chỉ để khớp giao diện với download.c; tiến
 * trình connect() của kênh upload được xử lý ngay trong upload_on_fd_event
 * qua service_channel_writable, không cần hàm riêng này. */
void upload_on_connect_progress(peer_ctx_t *ctx, long now) { (void)ctx; (void)now; }
