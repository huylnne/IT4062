/* peer/download.c — phiên tải file (vai trò nhận): SPEC 7.6 (slot, nối với
 * luồng ghi đĩa, ACK/NACK/REQ_RANGE, hoàn tất), 7.7 (phát hiện chunk
 * thiếu), 7.8 (huỷ / các đường xử lý thất bại).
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

/* Tạo thư mục nếu chưa có; dùng để đảm bảo thư mục tải về tồn tại trước khi
 * tạo file .part. Bỏ qua mọi lỗi khác ngoài "đã tồn tại sẵn" — open() ngay
 * sau đó sẽ tự báo lỗi rõ ràng nếu vẫn còn vấn đề gì khác. */
static void mkdir_if_missing(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0) return;
    mkdir(dir, 0755);
}

/* Đặt lại trạng thái download lúc peer khởi động. */
void download_init(peer_ctx_t *ctx) {
    memset(&ctx->download, 0, sizeof ctx->download);
    ctx->download_active = 0;
}

int download_can_start(peer_ctx_t *ctx) {
    return !ctx->download_active;
}

int download_is_active(peer_ctx_t *ctx) { return ctx->download_active; }

/* Đúng nếu đang có 1 phiên download hoạt động và nó khớp tid; link.c dùng
 * hàm này để định tuyến 1 frame trên kênh điều khiển (OK/ERR/SOURCE_GONE)
 * tới module download thay vì module upload. */
int download_owns_tid(peer_ctx_t *ctx, uint32_t tid) {
    return ctx->download_active && ctx->download.tid == tid;
}

/* Mở 1 kết nối TCP non-blocking tới cổng data của Tracker cho 1 kênh/stream
 * tải. Nhận cả địa chỉ IPv4 dạng chấm lẫn hostname (phân giải qua
 * gethostbyname). Trả về fd socket (có thể vẫn đang kết nối dở, tức
 * connect() trả về EINPROGRESS) hoặc -1 nếu thất bại. */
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

/* Dựng header frame cho 1 kênh dữ liệu rồi nối header+payload vào hàng đợi
 * byte gửi đi (sendq); việc ghi socket thật sự diễn ra sau, trong
 * service_channel_writable. Tính CRC32 trên payload ngay tại đây để mọi nơi
 * gọi hàm không phải tự tính lại. */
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

/* ACK/NACK/REQ_RANGE đều đi qua hàm này để --fault-delay (SPEC 8.3) có thể
 * giữ chúng lại một lúc; DATA_JOIN không qua đây (phải gửi đi ngay lập tức). */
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

/* Thả ra những frame ACK/NACK/REQ_RANGE đang bị giữ mà đã hết thời gian giữ. */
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

/* Hạn mức cửa sổ nhận cho mỗi kênh: tổng ngân sách slot (RWND_SLOTS) được
 * chia đều cho số stream của phiên tải này. */
static int quota_for(download_session_t *s) { return RWND_SLOTS / s->streams; }

/* Đóng 1 phiên download đang hoạt động: xả nốt frame cuối trên kênh điều
 * khiển, dừng luồng ghi đĩa, đóng mọi socket kênh dữ liệu và file đích,
 * giải phóng các buffer của phiên, rồi xoá cờ download_active để lệnh
 * "get" mới có thể bắt đầu. Nếu delete_part được bật thì file .part dở
 * dang bị xoá (đường thất bại/huỷ); khi thành công, nơi gọi đã tự
 * đổi tên/hard-link nó sang tên cuối cùng trước khi gọi teardown. */
static void teardown(peer_ctx_t *ctx, int delete_part) {
    download_session_t *s = &ctx->download;
    /* Cố gắng hết sức: cho OK/ERR vừa đưa vào hàng đợi cơ hội gửi đi trước
     * khi các kênh dữ liệu bị đóng (EOF), xem comment của link_flush_blocking. */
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

/* In dòng STATS cuối cùng (số chunk, bộ đếm NACK/REQ_RANGE/dup, RWND nhỏ
 * nhất từng báo, số slot dùng nhiều nhất cùng lúc) để tiện debug; luôn in ở
 * mọi kết cục cuối (thành công, thất bại, huỷ). */
static void print_stats(download_session_t *s) {
    int max_used = s->max_used_slots_seen;
    printf("STATS role=sink tid=%u chunks=%u nack=%ld req_range=%ld dup=%ld rwnd_min=%d max_used_slots=%d\n",
           s->tid, s->total_chunks, s->nack_count, s->req_range_count, s->dup_count,
           s->rwnd_min, max_used);
}

/* Đường xử lý thất bại dùng chung: in stats + dòng FAILED kèm lý do, rồi
 * dọn phiên và xoá file dở dang. */
static void fail_download(peer_ctx_t *ctx, const char *reason) {
    download_session_t *s = &ctx->download;
    char namebuf[NAME_MAX_LEN + 1];
    snprintf(namebuf, sizeof namebuf, "%.*s", s->filename_len, s->filename);
    print_stats(s);
    printf("FAILED name=%s reason=%s\n", namebuf, reason);
    teardown(ctx, 1);
}

/* 1 kênh dữ liệu vừa gặp sự cố. Không vội báo CHANNEL_LOST ngay: cho kênh
 * điều khiển 1 khoảng ngắn để tự nhận ra "Tracker đã chết" và báo
 * TRACKER_LOST thay vào đó — vì cả 2 thực chất là cùng 1 sự kiện khi cả
 * tiến trình Tracker chết, và SPEC 10.3 yêu cầu TRACKER_LOST phải thắng
 * trong cuộc đua đó. Xem thêm comment ở peer_ctx.h. */
static void request_channel_lost(peer_ctx_t *ctx) {
    download_session_t *s = &ctx->download;
    if (s->channel_lost_pending) return;
    s->channel_lost_pending = 1;
    s->channel_lost_grace_until_ms = now_ms() + 200;
}

/* Gọi khi Tracker trả GET_OK cho lệnh "get" đang chờ: đây là nơi phiên
 * download thật sự được tạo ra. Kiểm tra lại size/total_chunks/streams có
 * khớp bất biến của giao thức không (phòng vệ nhiều lớp — lẽ ra Tracker đã
 * đảm bảo đúng rồi), tạo/cắt file .part về đúng kích thước cuối cùng (để
 * sau này mỗi lần ghi chunk chỉ là pwrite theo offset, không lo đua kích
 * thước file), cấp phát mảng trạng thái từng chunk và bể slot cửa sổ nhận,
 * mở 1 kết nối TCP dữ liệu cho mỗi stream (connect_data, có thể vẫn đang
 * kết nối dở), rồi khởi động luồng ghi đĩa bất đồng bộ (writer.c) để ghi
 * các chunk hoàn tất xuống đĩa mà không chặn vòng lặp poll() chính. */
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

    s->chunk_state = calloc(total_chunks, 1); /* calloc đã đặt mọi phần tử về DL_MISSING == 0 */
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

/* Tracker báo peer nguồn mất kết nối giữa chừng; huỷ phiên tải (chỉ khi
 * đúng là phiên ứng với tid này). */
void download_on_source_gone(peer_ctx_t *ctx, uint32_t tid) {
    if (!download_owns_tid(ctx, tid)) return;
    fail_download(ctx, "SOURCE_GONE");
}

/* Tracker (hoặc peer nguồn, được chuyển tiếp qua) gửi ERR trên kênh điều
 * khiển ứng với transfer id của phiên tải này; dịch mã lỗi ra tên rồi huỷ. */
void download_on_err(peer_ctx_t *ctx, uint32_t tid, uint16_t code) {
    if (!download_owns_tid(ctx, tid)) return;
    fail_download(ctx, err_code_name(code));
}

/* Lệnh "cancel" do người dùng gõ: báo cho Tracker/nguồn bằng 1 frame điều
 * khiển CANCEL, in stats + CANCELLED, rồi dọn phiên. */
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

/* link.c gọi hàm này khi kết nối điều khiển tới Tracker mất; mọi phiên tải
 * đang dở không thể hoàn tất được nữa (không còn cách nào nhận GET_OK/OK/
 * ERR hay xin phép mở phiên mới), nên phải huỷ. */
void download_on_tracker_lost(peer_ctx_t *ctx) {
    if (!ctx->download_active) return;
    fail_download(ctx, "TRACKER_LOST");
}

/* Quét chunk_state của kênh c tìm các đoạn chunk liên tục còn DL_MISSING,
 * nằm giữa vị trí next_expected cũ và chunk k vừa nhận được, rồi gửi 1
 * MSG_REQ_RANGE cho mỗi đoạn liên tục như vậy để nguồn chủ động gửi lại
 * (SPEC 7.7) thay vì phải đợi hết giờ (timeout). Đây chính là cơ chế khôi
 * phục mất gói ở phía peer: vì các chunk trên 1 kênh được đan xen theo
 * bước nhảy = streams, "thiếu" ở đây nghĩa là 1 chunk sớm hơn trên cùng
 * kênh chưa tới trước khi 1 chunk muộn hơn đã tới. Đánh dấu các chunk vừa
 * xin là DL_REQUESTED để lần gọi sau không xin lại, và đẩy next_expected
 * vượt qua k. */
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

/* Đã nhận đủ mọi chunk và mọi kênh đều đã báo MSG_DONE: kiểm tra tính toàn
 * vẹn file bằng cách đọc lại file .part đã hoàn tất và so SHA-256 của nó
 * với hash nguồn gửi kèm DONE (ch[0].done_hash; hash DONE của mọi kênh đã
 * được kiểm tra khớp nhau trong handle_channel_frame trước khi chạy tới
 * đây). Nếu sai lệch hoặc lỗi đọc file, báo ERR_HASH_MISMATCH ngược lại cho
 * nguồn và huỷ phiên. Nếu đúng, công bố file dưới 1 tên cuối cùng không ghi
 * đè file khác (hard link rồi unlink file .part, thử lại với hậu tố số nếu
 * trùng tên, SPEC 7.6), báo MSG_OK cho nguồn, và in dòng tóm tắt DOWNLOADED
 * kèm hash đã xác minh. */
static void finalize_success(peer_ctx_t *ctx) {
    download_session_t *s = &ctx->download;
    if (fsync(s->fd_file) != 0) { /* chỉ cố gắng tối đa, bỏ qua nếu lỗi */ }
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

    /* tên cuối cùng, không ghi đè file khác (SPEC 7.6) */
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

/* Kiểm tra phiên tải đã thực sự xong chưa — mọi chunk đã ghi xong và mọi
 * kênh đã thấy MSG_DONE — nếu đúng thì hoàn tất. Gọi sau mỗi lần gom kết
 * quả ghi đĩa và sau mỗi frame DONE, vì bất kỳ sự kiện nào trong 2 cái đó
 * cũng có thể là "mảnh ghép cuối cùng". */
static void check_completion(peer_ctx_t *ctx) {
    download_session_t *s = &ctx->download;
    if (s->received_count != s->total_chunks) return;
    for (int c = 0; c < s->streams; c++) if (!s->ch[c].done_received) return;
    finalize_success(ctx);
}

/* Khi mọi kênh đã gửi MSG_DONE (nghĩa là nguồn tin rằng đã gửi hết mọi
 * chunk trên kênh đó), quét lại 1 lượt cuối toàn bộ phạm vi chunk của từng
 * kênh để tìm chunk nào vẫn còn DL_MISSING rồi REQ_RANGE chúng. Việc này
 * bắt được những chunk mất mà logic "khoảng trống trước 1 lần tới muộn
 * hơn" của missing_detect không bao giờ kích hoạt (vd đúng mấy chunk cuối
 * cùng của 1 kênh bị rớt, nên không có lần tới muộn hơn nào để phát hiện
 * khoảng trống). */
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

/* Xử lý 1 frame đã giải mã nhận được trên kênh dữ liệu c:
 *  - MSG_OK: đánh dấu DATA_JOIN được chấp nhận (kênh có thể dùng để truyền
 *    chunk).
 *  - MSG_ERR: coi như kênh đã chết (xem request_channel_lost).
 *  - MSG_DONE: nguồn đã gửi xong trên kênh này; mang theo SHA-256 của cả
 *    file để đối chiếu các bản DONE của mọi kênh phải khớp nhau trước khi
 *    tin tưởng dùng trong finalize_success.
 *  - MSG_CHUNK: kiểm tra chunk id thuộc đúng kênh này (bước nhảy == số
 *    stream), đúng độ dài và CRC32 kỳ vọng, tuân thủ cửa sổ nhận (quota -
 *    used, tức điều khiển luồng/RWND theo SPEC 7.6), lưu payload vào 1
 *    slot trống và giao cho luồng ghi đĩa (writer_submit) thay vì tự ghi
 *    đồng bộ, ACK kèm RWND mới cập nhật, và gọi missing_detect để phát
 *    hiện khoảng trống. NACK (sai độ dài/CRC/hết slot) xin nguồn gửi lại;
 *    1 chunk trùng (đã ghi xong hoặc đang bay) chỉ đơn giản được ACK lại. */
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
    /* Giải mã vào 1 bản copy cục bộ trước khi làm bất cứ gì khác (kể cả
     * kiểm tra crc32): crc32 bên gửi luôn tính trên bản rõ (xem upload.c),
     * nên khi có --key thì byte trên đường truyền là bản mã hoá, phải đổi
     * ngược về bản rõ trước. Dùng 1 mảng uint8_t[] riêng thay vì giải mã
     * ngay trên `payload`, vì payload trỏ thẳng vào buffer đọc của kênh.
     * Không làm gì (data vẫn trỏ nguyên vào payload) khi không truyền --key. */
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
    if (slot < 0) { /* không nên xảy ra nếu used<quota luôn đúng */ return; }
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

/* Lấy hết mọi frame hoàn chỉnh đang có sẵn trong recvbuf của kênh c rồi xử
 * lý qua handle_channel_frame; dừng sớm nếu phiên tải kết thúc giữa vòng
 * lặp (vd 1 frame DONE gây ra lỗi HASH_MISMATCH). */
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

/* Xem cách tách drain_frames/service_readable ở tracker/main.c để hiểu vì
 * sao phải tách frame ra ngay sau MỖI lần read(), không phải chỉ 1 lần ở
 * cuối đợt đọc: 1 kênh dữ liệu có thể mang liền mấy frame CHUNK kích thước
 * đầy, mà RECV_BUF chỉ chứa được vài frame như vậy cùng lúc. */
static void service_channel_readable(peer_ctx_t *ctx, int c) {
    for (int i = 0; i < READ_BURST; i++) {
        download_session_t *s = &ctx->download;
        download_channel_t *ch = &s->ch[c];
        size_t cap_before = RECV_BUF - ch->rb.len;
        ssize_t n = recvbuf_read_fd(&ch->rb, ch->fd);
        if (n > 0) {
            /* đã nối thêm vào buffer tại chỗ */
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

/* Xử lý POLLOUT trên socket 1 kênh dữ liệu: hoặc hoàn tất 1 connect()
 * non-blocking đang dở (kiểm tra SO_ERROR; việc đưa DATA_JOIN vào hàng đợi
 * do nơi gọi trong download_on_fd_event làm sau khi connect thành công),
 * hoặc với 1 kênh đã kết nối xong rồi thì ghi ra socket càng nhiều dữ liệu
 * trong sendq càng tốt, tuỳ socket chấp nhận được bao nhiêu lúc này. */
static void service_channel_writable(download_channel_t *ch) {
    if (ch->connecting) {
        int err = 0; socklen_t elen = sizeof err;
        getsockopt(ch->fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        ch->connecting = 0;
        if (err != 0) { close(ch->fd); ch->fd = -1; return; }
        return; /* DATA_JOIN được nơi gọi đưa vào hàng đợi sau khi connect xong */
    }
    const uint8_t *data = bq_data(&ch->sendq);
    if (!data) return;
    ssize_t n = send(ch->fd, data, bq_size(&ch->sendq), MSG_NOSIGNAL);
    if (n > 0) bq_consume(&ch->sendq, (size_t)n);
}

/* Thêm fd của mọi kênh dữ liệu đang hoạt động (cộng wake pipe của luồng ghi
 * đĩa, dùng để báo "ghi xong 1 chunk") vào mảng pfds của vòng lặp poll()
 * chính. Chỉ xin POLLOUT khi đang kết nối dở hoặc còn dữ liệu chờ gửi, để
 * tránh bị đánh thức vô ích. Dừng thêm khi chạm cap thay vì ghi tràn ra
 * ngoài pfds. */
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

/* Điểm vào từ vòng lặp chính cho sự kiện trên 1 fd thuộc module download.
 * Có 2 loại fd:
 *  - wake pipe của luồng ghi đĩa: đọc hết rồi dùng làm tín hiệu để gom kết
 *    quả ghi (writer_drain_results), báo lỗi nếu có lỗi I/O, và báo lại
 *    RWND cho các kênh mà cửa sổ từng đóng hẳn (last_advertised == 0) và
 *    vừa có slot trống trở lại — đây là nửa "cập nhật cửa sổ" của điều
 *    khiển luồng, gửi riêng ngoài luồng ACK bình thường vì không nhất
 *    thiết có chunk mới nào để "đi ké".
 *  - socket 1 kênh dữ liệu: hoàn tất connect() và đưa DATA_JOIN vào hàng
 *    đợi nếu thành công, hoặc xử lý I/O đọc/ghi bình thường. */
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

/* Việc định kỳ cho phiên tải đang hoạt động (gọi từ vòng lặp chính mỗi
 * PEER_TICK): biến khoảng ân hạn CHANNEL_LOST đang chờ (xem comment của
 * request_channel_lost) thành thất bại thật sự khi hết hạn mà kênh điều
 * khiển không tự báo TRACKER_LOST riêng, thả các frame điều khiển đang bị
 * --fault-delay giữ mà đã hết giờ, và in 1 dòng PROGRESS có giới hạn tần
 * suất (tối đa mỗi 500ms) kèm phần trăm hoàn tất và tốc độ truyền trung
 * bình. */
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

/* Hook hiện chưa dùng tới (việc báo trạng thái đã được cli.c's cmd_status
 * làm ngay tại chỗ); giữ lại chỉ để khớp với các điểm vào print_status của
 * module khác. */
void download_print_status(peer_ctx_t *ctx) {
    (void)ctx;
}
