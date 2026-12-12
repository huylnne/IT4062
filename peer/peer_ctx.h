/* peer/peer_ctx.h — struct context dùng chung của Peer, mọi module đều
 * dùng chung 1 struct này (cli, link, shares, upload, download, writer,
 * fault, main).
 *
 * GHI CHÚ (NOTES.md "peer_ctx.h"): bảng file ở SPEC 9.1 không liệt kê
 * header này; nó được thêm vào như cách đơn giản nhất để chia sẻ 1 struct
 * context giữa các module mà không cần biến toàn cục (bị SPEC 9.3 cấm).
 * Header này không định nghĩa định dạng frame nào và không thay đổi hành
 * vi giao thức.
 */
#ifndef PEER_PEER_CTX_H
#define PEER_PEER_CTX_H

#include <stdint.h>
#include <pthread.h>
#include "protocol.h"
#include "frame.h"
#include "util.h"
#include "sha256.h"
#include "cipher.h"

/* ---- kênh điều khiển (link) tới Tracker (SPEC 7.4, 7.10) ---- */

typedef enum {
    LINK_DISCONNECTED = 0,
    LINK_CONNECTING,
    LINK_JOINING,
    LINK_SYNCING,
    LINK_READY
} link_state_t;

typedef enum {
    PCMD_JOIN, PCMD_QUIT, PCMD_SHARE, PCMD_UNSHARE, PCMD_LIST, PCMD_SEARCH, PCMD_GET
} pending_cmd_kind_t;

#define PENDING_CMD_MAX 256

/* Một lệnh CLI đang chờ Tracker trả lời; link_ctx_t.pending là 1 vòng
 * (ring) các phần tử kiểu này, để nhiều lệnh (vd nhiều SHARE liên tiếp) có
 * thể cùng đang chờ phản hồi trên cùng 1 kết nối điều khiển duy nhất. */
typedef struct {
    pending_cmd_kind_t kind;
    char owner[USER_MAX_LEN + 1]; int owner_len;
    char filename[NAME_MAX_LEN + 1]; int filename_len;
    char path[4096]; /* SHARE: đường dẫn thật, nhớ lại cục bộ khi nhận được OK */
    uint64_t size;
    uint8_t streams_req;
    int list_collecting;     /* LIST/SEARCH: vẫn đang chờ FLAG_LAST_FRAME */
    int list_count;
    int is_search;
} pending_cmd_t;

/* Kết nối điều khiển tới Tracker: máy trạng thái của kết nối, vòng lệnh
 * đang chờ trả lời (mỗi phần tử ứng với 1 lệnh CLI chưa có phản hồi), và
 * các thông tin phục vụ reconnect/backoff. Mỗi tiến trình peer chỉ có đúng
 * 1 struct này. */
typedef struct {
    int fd; /* -1 khi đang mất kết nối */
    link_state_t state;
    char username[USER_MAX_LEN + 1]; int username_len;
    char tracker_host[256];
    int tracker_port;

    recv_buf_t rb;
    byte_queue_t sendq;

    long last_recv_ms;
    long last_send_ms;
    int backoff_idx;
    long reconnect_at_ms;
    int name_taken_retry; /* =1 khi đang chờ hết NAME_TAKEN_RETRY thay vì chờ backoff thường */

    pending_cmd_t pending[PENDING_CMD_MAX]; /* mảng vòng, head/count ở dưới */
    int pending_head, pending_count;

    int resync_idx; /* đang SYNCING: chỉ số phần tử shares[] tiếp theo cần (gửi lại) SHARE */
    int ever_joined; /* chuyển thành 1 sau lần JOIN thành công đầu tiên */
} link_ctx_t;

/* ---- danh sách file đang chia sẻ cục bộ (SPEC 7.4) ---- */

#define SHARES_MAX 4096

/* Một file đang chia sẻ cục bộ: đường dẫn thật trên đĩa, cộng metadata
 * (tên file, kích thước) đã công bố cho Tracker. `in_use` đánh dấu ô còn
 * trống để tái sử dụng. */
typedef struct {
    int in_use;
    char path[4096];
    char filename[NAME_MAX_LEN + 1]; int filename_len;
    uint64_t size;
} share_entry_t;

/* Bảng chứa các file đang chia sẻ của peer này, dung lượng cố định (chỉ ở
 * RAM, không lưu ra đĩa; được công bố lại cho Tracker khi reconnect, qua
 * resync_idx ở trên). */
typedef struct {
    share_entry_t entries[SHARES_MAX];
    int count;
} shares_list_t;

/* ---- tuỳ chọn mô phỏng lỗi (fault injection), SPEC 8.3 ---- */

#define FAULT_DROP_MAX 16

/* Các tuỳ chọn cấu hình qua dòng lệnh (--fault-*), chỉ dùng để test: mô
 * phỏng mất gói, dữ liệu hỏng, độ trễ, và kênh bị đóng đột ngột, để có thể
 * tạo ra lỗi theo ý muốn nhằm kiểm thử logic gửi lại/NACK/REQ_RANGE một
 * cách xác định (không phụ thuộc may rủi của mạng thật). */
typedef struct {
    uint32_t drop_chunks[FAULT_DROP_MAX]; int drop_count;
    int has_corrupt; uint32_t corrupt_chunk;
    int fault_delay_ms;       /* bên nhận: trễ lúc gửi ACK/NACK/REQ_RANGE */
    int fault_disk_delay_ms;  /* bên nhận: luồng ghi đĩa ngủ trước khi pwrite */
    int has_close_channel; int close_channel;
    int fixed_window; /* biến môi trường PEER_FIXED_WINDOW, 0 = không đặt */
} fault_opts_t;

/* ---- phiên upload (vai trò nguồn), SPEC 7.5 ---- */

#define UPLOAD_READAHEAD_MAX 16 /* SPEC 7.5: dừng đọc trước (read-ahead) khi đã xếp hàng đủ 16 chunk mỗi kênh */

typedef enum { CHUNK_UNSENT = 0, CHUNK_INFLIGHT, CHUNK_ACKED } src_chunk_state_t;

/* Một trong tối đa MAX_STREAMS kết nối dữ liệu song song mang 1 phần chunk
 * của phiên upload (chunk số k đi ra ở kênh k % streams). */
typedef struct {
    int fd;            /* fd kết nối dữ liệu, -1 khi chưa kết nối */
    int connecting;    /* đang trong quá trình connect() */
    int joined;        /* đã nhận OK cho kênh này */
    int inflight;
    uint32_t rwnd;     /* cửa sổ gần nhất bên nhận báo, tính bằng số slot */
    recv_buf_t rb;
    byte_queue_t sendq;
    /* Hàng đợi đọc trước (read-ahead, SPEC 7.5): tối đa UPLOAD_READAHEAD_MAX
     * id chunk thật, cộng thêm đúng 1 chỗ cho DONE_MARKER gắn vào cuối khi
     * đọc xong file -- kích thước +1 để trường hợp đó không bao giờ tràn,
     * kể cả khi số chunk của 1 kênh vừa khéo là bội số chẵn của giới hạn. */
    uint32_t pending_chunks[UPLOAD_READAHEAD_MAX + 1]; int pending_count;
} upload_channel_t;

/* Một phiên "nguồn" (người gửi) đang hoạt động: file đang đọc, N kênh dữ
 * liệu của nó, và trạng thái từng chunk dùng để gửi lại/theo dõi ACK. */
typedef struct {
    int in_use;
    uint32_t tid;
    int fd_file;
    uint64_t size;
    uint32_t total_chunks;
    int streams;
    uint32_t token;
    char filename[NAME_MAX_LEN + 1]; int filename_len;
    char requester[USER_MAX_LEN + 1]; int requester_len;

    upload_channel_t ch[MAX_STREAMS];
    uint8_t *chunk_state;     /* total_chunks phần tử, kiểu src_chunk_state_t */
    long *chunk_sent_at;      /* mili-giây */
    uint8_t *chunk_retries;

    uint32_t next_read_chunk;
    int read_done;
    sha256_ctx_t hash_ctx;
    uint8_t final_hash[32];
    int done_sent_for[MAX_STREAMS];

    /* số liệu thống kê */
    long sent_frames, resent_frames, max_inflight_seen;
    long started_ms;
} upload_session_t;

/* ---- phiên download (vai trò nhận), SPEC 7.6, 7.7, 7.8 ---- */

typedef enum { DL_MISSING = 0, DL_REQUESTED, DL_WRITING, DL_RECEIVED } sink_chunk_state_t;

/* Một trong tối đa MAX_STREAMS kết nối dữ liệu song song nhận 1 phần chunk
 * của phiên tải; `quota` giới hạn số slot/chunk kênh này được phép có dở
 * dang cùng lúc (chia đều từ RWND_SLOTS). */
typedef struct {
    int fd;
    int connecting;
    int joined;
    uint32_t next_expected;
    uint32_t last_advertised;
    int used;           /* số slot đang dùng bởi kênh này */
    int quota;          /* 32/N */
    int done_received;
    uint8_t done_hash[32];
    recv_buf_t rb;
    byte_queue_t sendq;
} download_channel_t;

/* Một phiên "nhận" (người tải) đang hoạt động: file .part đang ghi dở, N
 * kênh dữ liệu của nó, trạng thái từng chunk, và các vòng job/result dùng
 * để chuyển byte chunk nhận được cho luồng ghi đĩa (writer thread) xử lý.
 * Mỗi peer chỉ có tối đa 1 phiên tải đang chạy (xem peer_ctx_t.download
 * bên dưới). */
typedef struct {
    int in_use;
    uint32_t tid;
    int fd_file;
    char part_path[4200];
    uint64_t size;
    uint32_t total_chunks;
    int streams;
    uint32_t token;
    char filename[NAME_MAX_LEN + 1]; int filename_len;
    char owner[USER_MAX_LEN + 1]; int owner_len;

    download_channel_t ch[MAX_STREAMS];
    uint8_t *chunk_state;  /* kiểu sink_chunk_state_t */
    uint32_t received_count;

    /* phối hợp với luồng ghi đĩa (writer thread) */
    pthread_t writer_thread;
    int writer_started;
    pthread_mutex_t job_mu;
    pthread_cond_t job_cv;
    int job_quit;
    /* vòng (ring) cố định kích thước đơn giản cho job (yêu cầu ghi) và kết quả */
    struct { uint32_t chunk; uint32_t len; uint8_t buf[CHUNK_SIZE]; int used; } *slots;
    int slots_count; /* = RWND_SLOTS, cấp phát tĩnh */
    /* hàng đợi job: chỉ số vào slots[] đang chờ pwrite */
    int job_q[RWND_SLOTS]; int job_head, job_count;
    /* hàng đợi kết quả, cũng được bảo vệ bởi job_mu */
    struct { uint32_t chunk; int slot; int ok; } result_q[RWND_SLOTS];
    int result_head, result_count;
    int wake_pipe[2];

    int had_io_error;
    /* 1 kênh dữ liệu bị lỗi và kênh điều khiển bị mất đều có thể là hệ quả
     * của "Tracker đã chết", và có thể được phát hiện theo thứ tự bất kỳ;
     * cho 1 khoảng ân hạn ngắn để việc xử lý TRACKER_LOST của kênh điều
     * khiển có cơ hội thắng cuộc đua này trước khi báo lỗi của kênh dữ
     * liệu thành CHANNEL_LOST (xem peer/download.c). */
    int channel_lost_pending;
    long channel_lost_grace_until_ms;
    /* --fault-delay (SPEC 8.3): việc gửi ACK/NACK/REQ_RANGE bị hoãn lại ở
     * đây thay vì đưa thẳng vào sendq của kênh. */
    struct {
        int channel; uint8_t type, flags, rwnd; uint32_t cid;
        uint8_t payload[16]; size_t len; long release_at_ms;
    } delayed[256];
    int delayed_count;

    /* số liệu thống kê */
    long nack_count, req_range_count, dup_count;
    int rwnd_min; int max_used_slots_seen;
    long started_ms, last_progress_print_ms;
    long bytes_for_rate; long last_rate_ms; long last_rate_bytes;
} download_session_t;

/* ---- context tổng của peer ---- */

/* Trạng thái cấp cao nhất của 1 tiến trình peer đang chạy; có đúng 1 thực
 * thể static trong main.c, được truyền xuyên suốt mọi module dưới tên `ctx`. */
typedef struct {
    link_ctx_t link;
    shares_list_t shares;
    fault_opts_t fault;

    char dl_dir[4096];
    uint8_t requested_streams; /* --streams, 0 = mặc định */
    int exit_when_idle;
    int stdin_eof;

    /* --key (tuỳ chọn): khoá dùng chung trước (pre-shared key) để mã hoá
     * payload CHUNK trên kênh dữ liệu (xem common/cipher.h). data_key_len
     * == 0 nghĩa là không có khoá nào được truyền vào, nên upload.c/
     * download.c bỏ qua hoàn toàn việc mã hoá và hoạt động y hệt như
     * trước (plaintext, mặc định). Cả 2 bên gửi và nhận đều phải cùng
     * chạy với đúng 1 --key giống nhau, nếu không mọi chunk sẽ sai CRC32
     * và phiên truyền sẽ đứng/huỷ. */
    uint8_t data_key[DATA_KEY_MAX_LEN];
    size_t data_key_len;

    upload_session_t uploads[SESSIONS_PER_SOURCE];
    download_session_t download; /* tối đa 1 phiên đang chạy */
    int download_active;

    int internal_error; /* đặt =1 để xin thoát với exit(2) */
} peer_ctx_t;

#endif
