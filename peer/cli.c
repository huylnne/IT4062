/* peer/cli.c — xem cli.h. Đọc 1 dòng lệnh từ stdin theo SPEC 8.2, rồi:
 *  - lệnh thuần cục bộ (shares, status, help, quit) thì tự xử lý luôn ở đây;
 *  - lệnh cần nói chuyện với Tracker (share/unshare/list/search/get) thì
 *    chuyển cho link.c (gửi frame đi) và/hoặc download.c (quản lý phiên tải).
 */
#include "cli.h"
#include "link.h"
#include "shares.h"
#include "download.h"
#include "validate.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <sys/stat.h>

/* Đẩy *p qua hết khoảng trắng/tab phía trước, để bỏ qua dấu cách thừa
 * trước khi đọc từng từ của dòng lệnh. */
static void skip_ws(const char **p) { while (**p == ' ' || **p == '\t') (*p)++; }

/* Lấy ra từ đầu tiên (không tính khoảng trắng) trong chuỗi p, trả về con trỏ
 * tới chỗ bắt đầu và độ dài qua *len. Không copy, không thêm ký tự null —
 * chỉ "cắt" ra một đoạn trong buffer dòng lệnh gốc. Dùng để tách dòng lệnh
 * thành "tên lệnh" + "phần còn lại". */
static const char *first_word(const char *p, size_t *len) {
    skip_ws(&p);
    const char *start = p;
    while (*p && *p != ' ' && *p != '\t') p++;
    *len = (size_t)(p - start);
    return start;
}

/* Đúng khi kênh điều khiển tới Tracker đang sống và đã JOIN xong; các lệnh
 * cần Tracker (list/search/get/share lúc online) đều kiểm tra cái này trước. */
static int is_connected(peer_ctx_t *ctx) { return ctx->link.state == LINK_READY; }

/* Xử lý lệnh "share <đường dẫn>": kiểm tra file hợp lệ ở máy mình (là file
 * thường, đọc được, kích thước/tên file đúng giới hạn giao thức, chưa chia
 * sẻ trước đó), rồi:
 *  - nếu đang online: gửi SHARE lên Tracker (danh sách share cục bộ chỉ cập
 *    nhật khi Tracker trả lời OK, xem link.c, để tránh lưu nhầm 1 file bị
 *    Tracker từ chối);
 *  - nếu đang offline: thêm thẳng vào danh sách cục bộ và báo thành công
 *    luôn (sẽ gửi lại cho Tracker khi nối lại được, xem link.c reconnect). */
static void cmd_share(peer_ctx_t *ctx, const char *arg) {
    skip_ws(&arg);
    if (*arg == '\0') { printf("ERR BAD_COMMAND usage: share <path>\n"); return; }
    struct stat st;
    if (stat(arg, &st) != 0 || !S_ISREG(st.st_mode)) {
        printf("ERR BAD_COMMAND not a regular file\n"); return;
    }
    if (access(arg, R_OK) != 0) { printf("ERR BAD_COMMAND file not readable\n"); return; }
    uint64_t size = (uint64_t)st.st_size;
    if (!validate_filesize(size)) { printf("ERR BAD_COMMAND bad size\n"); return; }
    const char *slash = strrchr(arg, '/');
    const char *filename = slash ? slash + 1 : arg;
    size_t flen = strlen(filename);
    if (!validate_filename(filename, flen)) { printf("ERR BAD_COMMAND bad filename\n"); return; }
    if (shares_find(&ctx->shares, filename, flen)) {
        printf("ERR BAD_COMMAND already shared locally\n"); return;
    }
    if (is_connected(ctx)) {
        /* shares_add chỉ chạy khi Tracker trả OK (xem link.c), nên nếu
         * Tracker từ chối (vd ALREADY_SHARED) thì danh sách cục bộ không
         * bị lưu nhầm 1 file chưa thực sự được chấp nhận. */
        link_send_share(ctx, arg, filename, flen, size);
    } else {
        shares_add(&ctx->shares, arg, filename, flen, size);
        printf("SHARED %.*s %llu\n", (int)flen, filename, (unsigned long long)size);
    }
}

/* Xử lý lệnh "unshare <tên file>": kiểm tra tên file hợp lệ và đang thực sự
 * được chia sẻ, rồi gửi UNSHARE lên Tracker (xoá khỏi danh sách cục bộ khi
 * Tracker trả OK) hoặc tự xoá cục bộ luôn nếu đang offline. */
static void cmd_unshare(peer_ctx_t *ctx, const char *arg) {
    skip_ws(&arg);
    size_t len = strlen(arg);
    if (len == 0 || !validate_filename(arg, len)) { printf("ERR BAD_COMMAND bad filename\n"); return; }
    if (!shares_find(&ctx->shares, arg, len)) { printf("ERR NOT_FOUND not shared\n"); return; }
    if (is_connected(ctx)) {
        link_send_unshare(ctx, arg, len);
    } else {
        shares_remove(&ctx->shares, arg, len);
        printf("UNSHARED %.*s\n", (int)len, arg);
    }
}

/* Xử lý lệnh "shares": in ra mỗi file đang chia sẻ của chính mình 1 dòng
 * SHARE_ENTRY (chỉ đọc dữ liệu cục bộ, không cần hỏi Tracker). */
static void cmd_shares(peer_ctx_t *ctx) {
    int n = 0;
    for (int i = 0; i < SHARES_MAX; i++) {
        share_entry_t *e = &ctx->shares.entries[i];
        if (!e->in_use) continue;
        printf("SHARE_ENTRY %.*s %llu %s\n", e->filename_len, e->filename,
               (unsigned long long)e->size, e->path);
        n++;
    }
    printf("SHARES_END %d\n", n);
}

/* Xử lý lệnh "list": xin Tracker gửi toàn bộ catalog (danh sách file mọi
 * người đang chia sẻ); kết quả (FILE .../LIST_END) được link.c in ra sau,
 * không in ngay ở đây vì phải chờ Tracker trả lời. */
static void cmd_list(peer_ctx_t *ctx) {
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    link_send_list(ctx);
}

/* Xử lý lệnh "search <từ khoá>": kiểm tra từ khoá hợp lệ rồi hỏi Tracker
 * tìm file khớp tên (kết quả cũng được trả về và in sau, giống "list"). */
static void cmd_search(peer_ctx_t *ctx, const char *arg) {
    skip_ws(&arg);
    size_t len = strlen(arg);
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    if (len == 0 || !validate_keyword(arg, len)) { printf("ERR BAD_COMMAND bad keyword\n"); return; }
    link_send_search(ctx, arg, len);
}

/* Xử lý lệnh "get <chủ file> <tên file>": tách 2 từ (tên người chia sẻ +
 * tên file), chặn ngay nếu đang tải dở file khác (mỗi peer chỉ tải 1 file
 * một lúc, xem download.c), rồi gửi GET lên Tracker kèm số kênh muốn dùng
 * (ctx->requested_streams). Phiên tải thật sự chỉ được tạo sau, khi Tracker
 * trả GET_OK (xem download_on_get_ok). */
static void cmd_get(peer_ctx_t *ctx, const char *arg) {
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    size_t ownerlen; const char *owner = first_word(arg, &ownerlen);
    if (ownerlen == 0) { printf("ERR BAD_COMMAND usage: get <owner> <filename>\n"); return; }
    const char *rest = owner + ownerlen;
    skip_ws(&rest);
    size_t flen = strlen(rest);
    if (flen == 0 || !validate_filename(rest, flen)) { printf("ERR BAD_COMMAND bad filename\n"); return; }
    if (!download_can_start(ctx)) { printf("ERR BUSY_DOWNLOAD already downloading\n"); return; }
    link_send_get(ctx, owner, ownerlen, rest, flen, ctx->requested_streams);
}

/* Xử lý lệnh "cancel": huỷ phiên tải đang chạy, nếu có (báo lỗi nếu lúc đó
 * không có phiên tải nào). */
static void cmd_cancel(peer_ctx_t *ctx) {
    if (!download_is_active(ctx)) { printf("ERR BAD_COMMAND no active download\n"); return; }
    download_cancel(ctx);
}

/* Xử lý lệnh "status": in 1 dòng tóm tắt — trạng thái kết nối Tracker, tên
 * file đang tải (nếu có), và số phiên đang gửi file cho người khác. */
static void cmd_status(peer_ctx_t *ctx) {
    const char *trk = (ctx->link.state == LINK_READY) ? "READY" : "DISCONNECTED";
    char dlbuf[NAME_MAX_LEN + 1] = "none";
    if (download_is_active(ctx)) {
        snprintf(dlbuf, sizeof dlbuf, "%.*s", ctx->download.filename_len, ctx->download.filename);
    }
    int uploads = 0;
    for (int i = 0; i < SESSIONS_PER_SOURCE; i++) if (ctx->uploads[i].in_use) uploads++;
    printf("STATUS tracker=%s download=%s uploads=%d\n", trk, dlbuf, uploads);
}

/* Xử lý lệnh "help": in danh sách lệnh gọn trong 1 dòng. */
static void cmd_help(void) {
    printf("commands: share <path> | unshare <name> | shares | list | search <kw> | "
           "get <owner> <name> | cancel | status | quit | help\n");
}

/* Hàm điều phối chính (SPEC 8.2): tách từ đầu tiên làm tên lệnh, phần còn
 * lại của dòng là tham số, rồi gọi đúng cmd_* tương ứng. Riêng "quit" không
 * tách thành hàm cmd_* riêng vì cần chờ Tracker trả lời QUIT trước (tối đa
 * 1 giây) rồi mới thoát process, để có cơ hội đóng kết nối cho sạch. */
void cli_handle_line(peer_ctx_t *ctx, const char *line) {
    size_t wlen; const char *word = first_word(line, &wlen);
    const char *rest = word + wlen;

    if (wlen == 0) return; /* dòng trống (chỉ toàn khoảng trắng), bỏ qua */
    /* So độ dài trước rồi mới strncmp để tránh so trùng 1 phần tên lệnh dài
     * hơn (vd gõ "status123" không bị nhận nhầm thành "status"). */
    if (wlen == 5 && strncmp(word, "share", 5) == 0) cmd_share(ctx, rest);
    else if (wlen == 7 && strncmp(word, "unshare", 7) == 0) cmd_unshare(ctx, rest);
    else if (wlen == 6 && strncmp(word, "shares", 6) == 0) cmd_shares(ctx);
    else if (wlen == 4 && strncmp(word, "list", 4) == 0) cmd_list(ctx);
    else if (wlen == 6 && strncmp(word, "search", 6) == 0) cmd_search(ctx, rest);
    else if (wlen == 3 && strncmp(word, "get", 3) == 0) cmd_get(ctx, rest);
    else if (wlen == 6 && strncmp(word, "cancel", 6) == 0) cmd_cancel(ctx);
    else if (wlen == 6 && strncmp(word, "status", 6) == 0) cmd_status(ctx);
    else if (wlen == 4 && strncmp(word, "help", 4) == 0) cmd_help();
    else if (wlen == 4 && strncmp(word, "quit", 4) == 0) {
        if (is_connected(ctx)) {
            link_send_quit(ctx);
            /* Chờ tối đa 1 giây, vừa chờ vừa poll() đọc dữ liệu từ Tracker
             * (link_on_readable sẽ tự xử lý frame QUIT_OK/ERR và cập nhật
             * ctx->link.state). Vòng lặp dừng sớm nếu link không còn READY
             * nữa (coi như đã đóng xong), hoặc hết 1 giây thì thoát luôn dù
             * Tracker chưa kịp trả lời. */
            long deadline = now_ms() + 1000;
            while (now_ms() < deadline && ctx->link.state == LINK_READY) {
                struct pollfd pfd = { .fd = ctx->link.fd, .events = POLLIN };
                int pr = poll(&pfd, 1, 100);
                if (pr > 0) link_on_readable(ctx, now_ms());
            }
        }
        exit(0);
    } else {
        printf("ERR BAD_COMMAND unknown command\n");
    }
}
