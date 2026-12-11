/* peer/peer_ctx.h — shared Peer context struct used by every peer module
 * (cli, link, shares, upload, download, writer, fault, main).
 *
 * NOTE (NOTES.md "peer_ctx.h"): SPEC 9.1's file table does not list this
 * header; it was added as the simplest way to share one context struct
 * across modules without a global variable (forbidden by SPEC 9.3). It
 * defines no wire format and changes no protocol behavior.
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

/* ---- Tracker link (SPEC 7.4, 7.10) ---- */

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

/* One CLI command awaiting the Tracker's reply; link_ctx_t.pending is a ring
 * of these so several commands (e.g. multiple SHAREs) can be in flight at
 * once over the single control connection. */
typedef struct {
    pending_cmd_kind_t kind;
    char owner[USER_MAX_LEN + 1]; int owner_len;
    char filename[NAME_MAX_LEN + 1]; int filename_len;
    char path[4096]; /* SHARE: real path to remember locally once OK arrives */
    uint64_t size;
    uint8_t streams_req;
    int list_collecting;     /* for LIST/SEARCH: still waiting for LAST_FRAME */
    int list_count;
    int is_search;
} pending_cmd_t;

/* Control connection to the Tracker: connection state machine, the pending
 * command ring (one entry per in-flight CLI command awaiting a reply), and
 * reconnect/backoff bookkeeping. Exactly one of these exists per peer process. */
typedef struct {
    int fd; /* -1 when disconnected */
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
    int name_taken_retry; /* 1 when waiting out NAME_TAKEN_RETRY instead of backoff */

    pending_cmd_t pending[PENDING_CMD_MAX]; /* ring buffer, head/count below */
    int pending_head, pending_count;

    int resync_idx; /* SYNCING: next shares[] entry to (re)SHARE */
    int ever_joined; /* becomes 1 after first successful JOIN */
} link_ctx_t;

/* ---- local shares list (SPEC 7.4) ---- */

#define SHARES_MAX 4096

/* One locally shared file: real on-disk path plus the metadata (filename,
 * size) advertised to the Tracker. `in_use` marks free slots for reuse. */
typedef struct {
    int in_use;
    char path[4096];
    char filename[NAME_MAX_LEN + 1]; int filename_len;
    uint64_t size;
} share_entry_t;

/* Fixed-capacity table of this peer's shared files (RAM only, not persisted;
 * re-advertised to the Tracker on reconnect via resync_idx above). */
typedef struct {
    share_entry_t entries[SHARES_MAX];
    int count;
} shares_list_t;

/* ---- fault injection options (SPEC 8.3) ---- */

#define FAULT_DROP_MAX 16

/* CLI-configurable knobs (--fault-*) used only for testing: simulate packet
 * loss, corruption, latency, and abrupt channel loss so the retransmission/
 * NACK/REQ_RANGE logic can be exercised deterministically. */
typedef struct {
    uint32_t drop_chunks[FAULT_DROP_MAX]; int drop_count;
    int has_corrupt; uint32_t corrupt_chunk;
    int fault_delay_ms;       /* sink: delay ACK/NACK/REQ_RANGE sends */
    int fault_disk_delay_ms;  /* sink: writer thread sleeps before pwrite */
    int has_close_channel; int close_channel;
    int fixed_window; /* PEER_FIXED_WINDOW env, 0 = unset */
} fault_opts_t;

/* ---- upload (source) session (SPEC 7.5) ---- */

#define UPLOAD_READAHEAD_MAX 16 /* SPEC 7.5: stall the read-ahead at 16 queued chunks per channel */

typedef enum { CHUNK_UNSENT = 0, CHUNK_INFLIGHT, CHUNK_ACKED } src_chunk_state_t;

/* One of up to MAX_STREAMS parallel data connections carrying a slice of
 * an upload's chunks (chunk k goes out on channel k % streams). */
typedef struct {
    int fd;            /* data connection fd, -1 until connected */
    int connecting;    /* connect() in progress */
    int joined;        /* OK received for this channel */
    int inflight;
    uint32_t rwnd;     /* most recent window from peer, slots */
    recv_buf_t rb;
    byte_queue_t sendq;
    /* Read-ahead queue (SPEC 7.5): up to UPLOAD_READAHEAD_MAX real chunk
     * ids, plus room for exactly one trailing DONE_MARKER appended once
     * reading finishes -- sized +1 so that case never overflows even when
     * a channel's chunk count is itself an exact multiple of the cap. */
    uint32_t pending_chunks[UPLOAD_READAHEAD_MAX + 1]; int pending_count;
} upload_channel_t;

/* One active "source" (sender) transfer: the file being read, its N data
 * channels, and per-chunk state used for retransmission/ACK tracking. */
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
    uint8_t *chunk_state;     /* total_chunks entries, src_chunk_state_t */
    long *chunk_sent_at;      /* ms */
    uint8_t *chunk_retries;

    uint32_t next_read_chunk;
    int read_done;
    sha256_ctx_t hash_ctx;
    uint8_t final_hash[32];
    int done_sent_for[MAX_STREAMS];

    /* stats */
    long sent_frames, resent_frames, max_inflight_seen;
    long started_ms;
} upload_session_t;

/* ---- download (sink) session (SPEC 7.6, 7.7, 7.8) ---- */

typedef enum { DL_MISSING = 0, DL_REQUESTED, DL_WRITING, DL_RECEIVED } sink_chunk_state_t;

/* One of up to MAX_STREAMS parallel data connections receiving a slice of a
 * download's chunks; `quota` caps how many slots/chunks this channel may
 * have outstanding at once (an equal share of RWND_SLOTS). */
typedef struct {
    int fd;
    int connecting;
    int joined;
    uint32_t next_expected;
    uint32_t last_advertised;
    int used;           /* slots in use by this channel */
    int quota;          /* 32/N */
    int done_received;
    uint8_t done_hash[32];
    recv_buf_t rb;
    byte_queue_t sendq;
} download_channel_t;

/* One active "sink" (receiver) transfer: the in-progress .part file, its N
 * data channels, per-chunk state, and the writer-thread job/result rings
 * used to hand received chunk bytes off to the disk-writer thread. At most
 * one of these is active per peer (see peer_ctx_t.download below). */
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
    uint8_t *chunk_state;  /* sink_chunk_state_t */
    uint32_t received_count;

    /* writer thread coordination */
    pthread_t writer_thread;
    int writer_started;
    pthread_mutex_t job_mu;
    pthread_cond_t job_cv;
    int job_quit;
    /* simple fixed-size ring for jobs (write requests) and results */
    struct { uint32_t chunk; uint32_t len; uint8_t buf[CHUNK_SIZE]; int used; } *slots;
    int slots_count; /* RWND_SLOTS, static allocation */
    /* job queue: indices into slots[] awaiting pwrite */
    int job_q[RWND_SLOTS]; int job_head, job_count;
    /* result queue, protected by job_mu too */
    struct { uint32_t chunk; int slot; int ok; } result_q[RWND_SLOTS];
    int result_head, result_count;
    int wake_pipe[2];

    int had_io_error;
    /* A data channel failing and the control link dying are both
     * consequences of "the Tracker died", and can be noticed in either
     * order; give a short grace window for the control link's own
     * TRACKER_LOST handling to win that race before reporting the data
     * channel's own failure as CHANNEL_LOST (see peer/download.c). */
    int channel_lost_pending;
    long channel_lost_grace_until_ms;
    /* --fault-delay (SPEC 8.3): ACK/NACK/REQ_RANGE sends are deferred here
     * instead of going straight to a channel's sendq. */
    struct {
        int channel; uint8_t type, flags, rwnd; uint32_t cid;
        uint8_t payload[16]; size_t len; long release_at_ms;
    } delayed[256];
    int delayed_count;

    /* stats */
    long nack_count, req_range_count, dup_count;
    int rwnd_min; int max_used_slots_seen;
    long started_ms, last_progress_print_ms;
    long bytes_for_rate; long last_rate_ms; long last_rate_bytes;
} download_session_t;

/* ---- overall peer context ---- */

/* Top-level state for one running peer process; a single static instance
 * lives in main.c and is threaded through every module as `ctx`. */
typedef struct {
    link_ctx_t link;
    shares_list_t shares;
    fault_opts_t fault;

    char dl_dir[4096];
    uint8_t requested_streams; /* --streams, 0 = default */
    int exit_when_idle;
    int stdin_eof;

    /* --key (optional): pre-shared key for DATA-channel CHUNK payload
     * confidentiality (see common/cipher.h). data_key_len == 0 means no
     * key was given, so upload.c/download.c skip encryption entirely and
     * behave exactly as before (plaintext, the default). Both the sending
     * and receiving peer must be started with the same --key or every
     * chunk will fail its CRC32 check and the transfer will stall/abort. */
    uint8_t data_key[DATA_KEY_MAX_LEN];
    size_t data_key_len;

    upload_session_t uploads[SESSIONS_PER_SOURCE];
    download_session_t download; /* at most 1 active */
    int download_active;

    int internal_error; /* set to request exit(2) */
} peer_ctx_t;

#endif
