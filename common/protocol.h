/* common/protocol.h
 * Nơi duy nhất định nghĩa mọi hằng số giao thức, mã loại message, mã lỗi và
 * enum dùng chung cho cả Tracker lẫn Peer. SPEC v2. File này không có hàm,
 * chỉ có định nghĩa.
 */
#ifndef BTL_PROTOCOL_H
#define BTL_PROTOCOL_H

#include <stdint.h>

/* ---- 2.1 kích thước và giới hạn ---- */
#define MAGIC            0xF5A1u
#define PROTO_VERSION    2u
#define HEADER_LEN       22
#define MAX_PAYLOAD      65536u
#define RECV_BUF         (HEADER_LEN + MAX_PAYLOAD) /* 65558 */
#define CHUNK_SIZE       16384u
#define MAX_FILE_SIZE    2147483648ull /* 2 GiB */
#define MAX_CHUNKS       131072u
#define NAME_MAX_LEN     255
#define USER_MIN_LEN     3
#define USER_MAX_LEN     32
#define MAX_CATALOG      4096
#define MAX_CONN         512
#define MAX_SESSIONS     128
#define SESSIONS_PER_SOURCE 10 /* số phiên tải tối đa mà 1 peer nguồn được phục vụ cùng lúc */
#define LIST_ENTRIES_PER_FRAME 200 /* số mục mỗi trang của MSG_LIST_RESP, để 1 lần liệt kê không bao giờ vượt MAX_PAYLOAD */
#define READ_BURST       16 /* số lần gọi read()/recvbuf_read_fd tối đa cho 1 fd mỗi vòng lặp sự kiện, để 1 peer gửi liên tục không chiếm hết lượt của peer khác */

/* ---- 2.2 cửa sổ và kênh ---- */
#define RWND_SLOTS            32 /* giá trị cao nhất mà cửa sổ nhận (byte rwnd) có thể báo */
#define INITIAL_WINDOW        8  /* rwnd bên nhận báo lúc đầu, trước khi có phản hồi ACK nào */
#define MAX_STREAMS           8
#define DEFAULT_STREAMS       4
#define MULTI_STREAM_MIN_SIZE 1048576u /* file nhỏ hơn mức này thì tách nhiều kênh DATA không đáng, vì tốn thêm chi phí bắt tay */
#define MAX_RETRIES           3

/* ---- 2.3 hàng đợi ---- */
#define SEND_QUEUE_MAX     1048576
#define QUEUE_HIGH         786432
#define QUEUE_LOW          262144
#define SOURCE_QUEUE_PAUSE 262144

/* ---- 2.4 thời gian (ms) ---- */
#define POLL_TIMEOUT             500
#define PEER_TICK                100
#define PARTIAL_FRAME_TIMEOUT    5000
#define DATA_JOIN_TIMEOUT        5000
#define CHUNK_ACK_TIMEOUT        10000
#define SESSION_IDLE_TIMEOUT     30000
#define QUEUE_STALL_TIMEOUT      30000
#define PING_INTERVAL            10000
#define PEER_SILENCE_TIMEOUT     30000
#define CONTROL_SILENCE_TIMEOUT  30000
#define CONNECT_TIMEOUT          5000
#define NAME_TAKEN_RETRY         3000

/* ---- byte cờ (flags, offset 4 trong header) ---- */
#define FLAG_LAST_FRAME     0x01u
#define FLAG_WINDOW_UPDATE  0x02u
#define FLAG_RESERVED_MASK  0xFCu /* bit 2..7 phải luôn bằng 0 */

/* ---- 5. mã loại message ---- */
enum {
    MSG_JOIN        = 0x01,
    MSG_QUIT        = 0x02,
    MSG_SHARE       = 0x03,
    MSG_UNSHARE     = 0x04,
    MSG_LIST        = 0x05,
    MSG_SEARCH      = 0x06,
    MSG_GET         = 0x07,
    MSG_PING        = 0x08,
    MSG_DATA_JOIN   = 0x09,

    MSG_OK          = 0x10,
    MSG_ERR         = 0x11,
    MSG_LIST_RESP   = 0x12,
    MSG_PONG        = 0x13,

    MSG_SEND_REQ    = 0x20,
    MSG_GET_OK      = 0x21,
    MSG_BUSY        = 0x22,
    MSG_CANCEL      = 0x40,
    MSG_ABORT       = 0x41,
    MSG_SOURCE_GONE = 0x42,

    MSG_CHUNK       = 0x30,
    MSG_ACK         = 0x31,
    MSG_NACK        = 0x32,
    MSG_REQ_RANGE   = 0x33,
    MSG_DONE        = 0x34
};

/* ---- 6. mã lỗi ---- */
enum {
    ERR_BAD_FRAME          = 1,
    ERR_NOT_JOINED         = 2,
    ERR_ALREADY_JOINED     = 3,
    ERR_NAME_TAKEN         = 4,
    ERR_BAD_USERNAME       = 5,
    ERR_BAD_FILENAME       = 6,
    ERR_BAD_SIZE           = 7,
    ERR_ALREADY_SHARED     = 8,
    ERR_NOT_FOUND          = 9,
    ERR_OWNER_OFFLINE      = 10,
    ERR_SELF_GET           = 11,
    ERR_TIMEOUT            = 12,
    ERR_NO_PROGRESS        = 13,
    ERR_FILE_IO            = 14,
    ERR_HASH_MISMATCH      = 15,
    ERR_UNKNOWN_TYPE       = 16,
    ERR_FULL               = 17,
    ERR_BAD_VERSION        = 18,
    ERR_BUSY_DOWNLOAD      = 19,
    ERR_DATA_JOIN_TIMEOUT  = 20,
    ERR_BAD_TOKEN          = 21,
    ERR_CHANNEL_LOST       = 22
};

/* Mã lý do của NACK (nằm trong payload của MSG_NACK) */
enum {
    NACK_BAD_CRC    = 1,
    NACK_BAD_LENGTH = 2,
    NACK_NO_SLOT    = 3
};

/* Trả về tên dạng ASCII cố định cho 1 mã lỗi, dùng để in "ERR <TÊN>" và
 * "FAILED reason=<TÊN>". Trả "UNKNOWN" nếu code nằm ngoài phạm vi đã biết.
 * Cài đặt ở common/util.c, để khỏi phải tạo riêng 1 file .c nhỏ chỉ cho
 * mỗi hàm này. */
const char *err_code_name(int code);

#endif /* BTL_PROTOCOL_H */
