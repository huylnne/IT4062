/* peer/link.c — xem link.h. Quản lý socket kênh điều khiển tới Tracker,
 * hàng đợi (FIFO) lệnh đang chờ trả lời, và reconnect/backoff (SPEC 7.4,
 * 7.10).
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

/* Phân tích chuỗi HOST:PORT thành các trường của link. */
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

/* Khởi tạo trạng thái link trước lần thử connect đầu tiên: fd=-1 /
 * DISCONNECTED, buffer gửi/nhận sẵn sàng, username được copy vào để dùng
 * khi gửi JOIN. */
void link_init(link_ctx_t *lk, const char *username) {
    memset(lk, 0, sizeof *lk);
    lk->fd = -1;
    lk->state = LINK_DISCONNECTED;
    snprintf(lk->username, sizeof lk->username, "%s", username);
    lk->username_len = (int)strlen(lk->username);
    bq_init(&lk->sendq);
    recvbuf_init(&lk->rb);
}

/* Mở 1 kết nối TCP non-blocking tới cổng điều khiển của Tracker (hostname
 * hoặc IPv4 dạng chấm, giống connect_data của download.c). Thành công thì
 * lưu fd vào lk->fd (connect có thể vẫn đang hoàn tất bất đồng bộ); thất
 * bại thì trả về -1 và không đụng tới lk->fd. */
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

/* Xoá sạch buffer gửi/nhận và hàng đợi lệnh đang chờ (FIFO) trước 1 lần
 * (re)connect mới, để byte/lệnh còn sót lại từ kết nối cũ không bị lẫn
 * sang kết nối mới. */
static void reset_link_io(link_ctx_t *lk) {
    bq_free(&lk->sendq);
    bq_init(&lk->sendq);
    recvbuf_init(&lk->rb);
    lk->pending_head = lk->pending_count = 0;
}

/* Đóng gói và đưa 1 frame thô (header + payload, CRC32 được tính ngay ở
 * đây) vào hàng đợi gửi của kênh điều khiển; việc ghi xuống socket thật sự
 * diễn ra sau, qua link_on_writable. Trả về -1 nếu link đang đứt hoặc đưa
 * vào hàng đợi thất bại (vd hết bộ nhớ). */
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

/* Thêm 1 pending_cmd_t vào cuối hàng đợi vòng (mảng dùng như circular
 * queue). Hàng đợi này giúp peer khớp đúng 1 trả lời bất đồng bộ của
 * Tracker với đúng yêu cầu đã gây ra nó (Tracker trả lời theo đúng thứ tự,
 * 1 trả lời cho 1 yêu cầu), vì kênh điều khiển không có cách nào khác để
 * biết trả lời này ứng với yêu cầu nào. */
static void push_pending(link_ctx_t *lk, pending_cmd_t *pc) {
    if (lk->pending_count >= PENDING_CMD_MAX) return; /* âm thầm bỏ qua: thực tế không nên xảy ra */
    int idx = (lk->pending_head + lk->pending_count) % PENDING_CMD_MAX;
    lk->pending[idx] = *pc;
    lk->pending_count++;
}

/* Trả về lệnh đang chờ cũ nhất, chưa có trả lời (trả lời tiếp theo nhận
 * được mặc định coi là trả lời cho lệnh này), hoặc NULL nếu không còn lệnh
 * nào đang chờ. */
static pending_cmd_t *front_pending(link_ctx_t *lk) {
    if (lk->pending_count == 0) return NULL;
    return &lk->pending[lk->pending_head];
}

/* Bỏ lệnh đang chờ cũ nhất ra khỏi hàng đợi, sau khi trả lời của nó đã được xử lý. */
static void pop_pending(link_ctx_t *lk) {
    if (lk->pending_count == 0) return;
    lk->pending_head = (lk->pending_head + 1) % PENDING_CMD_MAX;
    lk->pending_count--;
}

/* Gửi MSG_JOIN kèm username của peer này và đăng ký 1 lệnh PCMD_JOIN đang
 * chờ, để khi có trả lời OK/ERR thì biết đường chuyển trạng thái
 * JOINING->SYNCING/DISCONNECTED. */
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

/* ---- xử lý trả lời / sự kiện ---- */

/* In 1 dòng ERR cho người dùng khi 1 yêu cầu thất bại. pc hiện chưa dùng
 * tới (để dành cho sau này nếu cần thông điệp riêng theo từng loại lệnh)
 * -- msg là gợi ý ngắn, dễ đọc, cho biết thao tác nào vừa thất bại. */
static void print_err_line(const pending_cmd_t *pc, uint16_t code, const char *msg) {
    (void)pc;
    printf("ERR %s %s\n", err_code_name(code), msg ? msg : "");
}

/* Khớp 1 frame trả lời đến với lệnh đang chờ cũ nhất rồi xử lý tương ứng:
 *  - LIST/SEARCH: gom các dòng FILE_... từ (có thể nhiều) frame LIST_RESP,
 *    chỉ bỏ lệnh đang chờ ra khỏi hàng đợi khi thấy FLAG_LAST_FRAME (catalog
 *    có thể trải dài trên nhiều frame).
 *  - GET: GET_OK thì giao cho download_on_get_ok để thực sự bắt đầu phiên
 *    tải; BUSY thì báo chủ file đã đạt giới hạn số phiên upload đồng thời.
 *  - OK chung chung: bỏ khỏi hàng đợi rồi thực hiện hiệu ứng riêng theo
 *    loại lệnh (JOIN chuyển trạng thái link sang SYNCING để bắt đầu đồng
 *    bộ lại danh sách share; SHARE/UNSHARE chỉ thực sự áp dụng thay đổi
 *    vào danh sách share cục bộ tới giờ này, tức là khi Tracker xác nhận,
 *    không bao giờ áp dụng trước khi chắc chắn).
 *  - ERR chung chung: bỏ khỏi hàng đợi rồi in lỗi; riêng JOIN thất bại với
 *    ERR_NAME_TAKEN trong lúc reconnect còn được nơi gọi xử lý thêm (xem
 *    link_drain_frames). */
static void handle_pending_reply(peer_ctx_t *ctx, const frame_header_t *hdr,
                                  const uint8_t *payload, size_t len) {
    link_ctx_t *lk = &ctx->link;
    pending_cmd_t *pc = front_pending(lk);
    if (!pc) return; /* trả lời bất ngờ, không khớp lệnh nào đang chờ; bỏ qua */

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
            /* được nơi gọi xử lý đặc biệt trong lúc reconnect (SPEC 7.10 bước 2) */
        }
        print_err_line(pc, code, "tracker error");
        return;
    }
}

/* Xử lý các frame trên kênh điều khiển KHÔNG phải trả lời cho 1 yêu cầu
 * của chính mình, mà là sự kiện phiên không mời mà tới, do Tracker chuyển
 * tiếp cho 1 phiên upload/download, xác định bằng hdr->transfer_id:
 *  - SEND_REQ: 1 peer khác muốn tải 1 file mình đang chia sẻ; chuyển cho
 *    upload.c quyết định nhận/từ chối và dựng phiên upload.
 *  - ABORT: Tracker hoặc người tải huỷ phiên upload của mình.
 *  - SOURCE_GONE: peer mình đang tải từ đó vừa mất kết nối.
 *  - OK/ERR kèm transfer_id khác 0: kết quả/lỗi gắn với 1 phiên cụ thể,
 *    chuyển cho đúng module (upload hay download) đang giữ tid đó. */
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

/* Điểm phân loại chính cho 1 frame đã giải mã trên kênh điều khiển, khi
 * link đã qua khỏi bước bắt tay JOINING: PONG chỉ là xác nhận còn sống
 * (không cần làm gì thêm); frame nhận ra là "trả lời cho 1 yêu cầu của
 * chính mình" thì đi vào handle_pending_reply, còn lại (sự kiện phiên do
 * Tracker chủ động đẩy tới) thì đi vào dispatch_session_event. Đồng thời
 * cập nhật last_recv_ms để phục vụ kiểm tra im lặng (silence timeout) ở
 * link_run_timers. */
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

/* ---- vòng đời kết nối ---- */

int link_initial_connect(peer_ctx_t *ctx) {
    link_ctx_t *lk = &ctx->link;
    if (do_connect(lk) != 0) return -1;
    lk->state = LINK_CONNECTING;
    long deadline = now_ms() + CONNECT_TIMEOUT;
    /* chờ connect() hoàn tất */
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
    /* chờ OK/ERR 1 cách đồng bộ, vì phần còn lại của chương trình chưa
     * chạy (SPEC 7.10 "Khởi động lần đầu"). */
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
    lk->state = LINK_READY; /* lúc khởi động chưa có share nào cần đồng bộ lại */
    lk->last_recv_ms = lk->last_send_ms = now_ms();
    return 0;
}

/* Bắt đầu (hoặc thử lại) 1 lần reconnect non-blocking: xoá sạch trạng
 * thái I/O cũ, thử connect(), và nếu thất bại ngay thì lên lịch lần thử
 * tiếp theo theo kiểu backoff tăng dần (BACKOFF_TABLE, có giới hạn trên).
 * Nếu thành công thì chuyển sang CONNECTING, phần bắt tay còn lại tiếp
 * tục khi POLLOUT xảy ra (link_on_writable). */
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

/* Vòng lặp chính có cần poll() fd của link để chờ POLLOUT hay không: đúng
 * trong lúc connect() non-blocking còn đang hoàn tất, hoặc bất cứ khi nào
 * còn dữ liệu chờ gửi đi. */
int link_want_pollout(const link_ctx_t *lk) {
    return lk->state == LINK_CONNECTING || bq_size(&lk->sendq) > 0;
}

/* Xử lý POLLOUT trên link điều khiển: lúc đang CONNECTING thì kiểm tra
 * SO_ERROR xem connect() có thành công không, thành công thì gửi JOIN
 * ngay và chuyển sang JOINING; ngược lại thì đẩy xuống socket càng nhiều
 * dữ liệu trong sendq càng tốt, tuỳ socket chấp nhận được bao nhiêu. */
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

/* Tách và xử lý mọi frame hoàn chỉnh đang có trong buffer; xem comment của
 * drain_frames ở tracker/main.c để hiểu vì sao bắt buộc phải chạy sau MỖI
 * lần read() riêng lẻ, chứ không chỉ 1 lần duy nhất ở cuối cả đợt đọc. */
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
                /* last_recv_ms/last_send_ms phải được đặt lại về "now" ở
                 * MỌI lần (re)connect, không chỉ lần đầu tiên: nếu không,
                 * 1 lần reconnect sau khi Tracker đã chết lâu hơn
                 * PEER_SILENCE_TIMEOUT sẽ thừa hưởng last_recv_ms cũ (của
                 * kết nối trước), khiến ngay lượt link_run_timers() tiếp
                 * theo lập tức coi kết nối vừa mới này là im lặng và ngắt
                 * nó lần nữa -- gây ra vòng lặp vô hạn RECONNECTED/
                 * TRACKER_LOST. */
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
        /* gửi lần lượt từng SHARE để đồng bộ lại, không chờ trả lời của
         * từng cái trước khi gửi cái kế tiếp (đơn giản hoá: cứ bắn hết đi
         * vì Tracker xử lý tuần tự và mình không cần trả lời riêng từng
         * file mới đi tiếp được -- xem NOTES.md). */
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

/* Xử lý POLLIN trên link điều khiển: đọc theo từng đợt có giới hạn
 * (READ_BURST lần, giống service_channel_readable của download.c) để
 * tránh 1 kết nối quá "nhiều chuyện" chiếm hết thời gian của các fd khác,
 * tách và xử lý frame sau MỖI lần read() riêng lẻ thay vì chỉ 1 lần ở
 * cuối (xem comment của link_drain_frames để hiểu lý do). Mọi lỗi đọc/EOF
 * đều kích hoạt xử lý mất kết nối. */
void link_on_readable(peer_ctx_t *ctx, long now) {
    link_ctx_t *lk = &ctx->link;
    for (int i = 0; i < READ_BURST; i++) {
        size_t cap_before = RECV_BUF - lk->rb.len;
        ssize_t n = recvbuf_read_fd(&lk->rb, lk->fd);
        if (n > 0) {
            /* đã được nối thêm vào buffer */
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

/* Gọi khi poll() báo POLLERR/POLLHUP trên fd của link. */
void link_on_error(peer_ctx_t *ctx, long now) {
    link_handle_disconnect(ctx, now);
}

/* Dỡ bỏ kênh điều khiển khi gặp bất kỳ lỗi hay mất kết nối nào (lỗi
 * socket, EOF, CRC sai, PEER_SILENCE_TIMEOUT, JOIN thất bại): đóng fd,
 * báo lỗi NOT_CONNECTED cho mọi lệnh còn đang chờ trong hàng đợi, in
 * TRACKER_LOST nếu trước đó đã từng JOIN thành công, báo lỗi phiên tải
 * đang chạy (nếu có, vì không thể hoàn tất khi thiếu Tracker) và huỷ mọi
 * phiên upload đang chạy (làm luôn ở đây thay vì đợi upload_run_timers tự
 * phát hiện, vì chờ như vậy sẽ tạo ra 1 khoảng trễ phát hiện không cần
 * thiết), rồi lên lịch lần thử reconnect tiếp theo theo backoff. */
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
    /* các phiên upload: dựa vào upload_run_timers tự nhận ra link đã mất
     * sẽ không chắc chắn (có độ trễ); thay vào đó huỷ thẳng mọi upload
     * đang chạy ngay tại đây. */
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

/* Nhịp định kỳ của kênh điều khiển (gọi mỗi PEER_TICK): lúc READY, gửi 1
 * PING giữ kết nối nếu cả 2 chiều đều im lặng quá PING_INTERVAL, và ngắt
 * kết nối nếu Tracker im lặng quá PEER_SILENCE_TIMEOUT (không có
 * PONG/dữ liệu gì khác -- coi như Tracker đã chết hoặc không với tới
 * được); lúc DISCONNECTED, bắn lần thử reconnect tiếp theo khi đã tới giờ
 * hẹn theo backoff (name_taken_retry chỉ là 1 cờ được xoá ở đây, cả 2
 * nhánh hiện tại đều gọi cùng 1 hàm link_begin_connect). */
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
