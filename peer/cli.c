/* peer/cli.c — see cli.h. Parses one stdin line per SPEC 8.2 and either
 * runs it locally (shares, status, help, quit) or hands it to link.c /
 * download.c to talk to the Tracker.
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

/* Advances *p past any spaces/tabs; used to trim leading whitespace before
 * parsing each token of a command line. */
static void skip_ws(const char **p) { while (**p == ' ' || **p == '\t') (*p)++; }

/* Returns a pointer to the first whitespace-delimited token in p (after
 * skipping leading whitespace) and its length in *len. Does not copy or
 * null-terminate; caller slices the original line buffer. Used to split a
 * command line into "command word" + "rest of line". */
static const char *first_word(const char *p, size_t *len) {
    skip_ws(&p);
    const char *start = p;
    while (*p && *p != ' ' && *p != '\t') p++;
    *len = (size_t)(p - start);
    return start;
}

/* True iff the control link to the Tracker is up and joined; commands that
 * need the Tracker (list/search/get/share-while-online) gate on this. */
static int is_connected(peer_ctx_t *ctx) { return ctx->link.state == LINK_READY; }

/* Handles "share <path>": validates the path/file locally (regular file,
 * readable, size and filename pass protocol limits, not already shared),
 * then either sends SHARE to the Tracker (if connected -- the local shares
 * list is only updated once the Tracker replies OK, see link.c) or adds it
 * to the local list directly and reports success offline. */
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
        /* shares_add happens once Tracker replies OK (see link.c), so a
         * rejected SHARE (e.g. ALREADY_SHARED) doesn't pollute the local list. */
        link_send_share(ctx, arg, filename, flen, size);
    } else {
        shares_add(&ctx->shares, arg, filename, flen, size);
        printf("SHARED %.*s %llu\n", (int)flen, filename, (unsigned long long)size);
    }
}

/* Handles "unshare <name>": validates the filename and that it's currently
 * shared, then either sends UNSHARE to the Tracker (removal from the local
 * list happens on the Tracker's OK reply) or removes it locally if offline. */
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

/* Handles "shares": prints one SHARE_ENTRY line per locally shared file
 * (purely local state, no Tracker round-trip needed). */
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

/* Handles "list": requests the full shared-file catalog from the Tracker;
 * the asynchronous LIST_RESP/LIST_END reply is printed by link.c. */
static void cmd_list(peer_ctx_t *ctx) {
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    link_send_list(ctx);
}

/* Handles "search <keyword>": validates the keyword and asks the Tracker
 * for matching files (reply handled asynchronously, like "list"). */
static void cmd_search(peer_ctx_t *ctx, const char *arg) {
    skip_ws(&arg);
    size_t len = strlen(arg);
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    if (len == 0 || !validate_keyword(arg, len)) { printf("ERR BAD_COMMAND bad keyword\n"); return; }
    link_send_search(ctx, arg, len);
}

/* Handles "get <owner> <filename>": parses the two tokens, rejects the
 * request up front if a download is already active (only one concurrent
 * download per peer, see download.c), then sends GET to the Tracker with
 * this peer's preferred stream count (ctx->requested_streams); the actual
 * download session is created later from GET_OK (download_on_get_ok). */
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

/* Handles "cancel": aborts the current download, if any (no-op / error if
 * none is active). */
static void cmd_cancel(peer_ctx_t *ctx) {
    if (!download_is_active(ctx)) { printf("ERR BAD_COMMAND no active download\n"); return; }
    download_cancel(ctx);
}

/* Handles "status": prints a one-line snapshot of the Tracker link state,
 * the active download's filename (if any), and the number of concurrent
 * upload sessions currently serving other peers. */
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

/* Handles "help": prints the one-line command summary. */
static void cmd_help(void) {
    printf("commands: share <path> | unshare <name> | shares | list | search <kw> | "
           "get <owner> <name> | cancel | status | quit | help\n");
}

/* Top-level dispatcher (SPEC 8.2): splits off the first word as the command
 * name and routes to the matching cmd_* handler, passing the remainder of
 * the line as the argument string. "quit" is handled inline rather than via
 * a cmd_* helper because it needs to drain any pending QUIT reply from the
 * Tracker (bounded by a 1s deadline) before the process exits, so a clean
 * disconnect has a chance to happen first. */
void cli_handle_line(peer_ctx_t *ctx, const char *line) {
    size_t wlen; const char *word = first_word(line, &wlen);
    const char *rest = word + wlen;

    if (wlen == 0) return;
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
