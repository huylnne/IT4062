/* peer/cli.c — see cli.h. Reads one command line from stdin per SPEC 8.2,
 * then:
 *  - purely local commands (shares, status, help, quit) are handled right
 *    here;
 *  - commands that need to talk to the Tracker (share/unshare/list/search/
 *    get) are handed off to link.c (sends the frame) and/or download.c
 *    (manages the transfer session).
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

/* Advances *p past any leading spaces/tabs, to skip extra whitespace before
 * reading the next word of the command line. */
static void skip_ws(const char **p) { while (**p == ' ' || **p == '\t') (*p)++; }

/* Extracts the first word (whitespace excluded) from string p, returning a
 * pointer to its start and its length via *len. No copying, no null
 * terminator added — it just "slices" a span out of the original
 * command-line buffer. Used to split a line into "command name" + "rest". */
static const char *first_word(const char *p, size_t *len) {
    skip_ws(&p);
    const char *start = p;
    while (*p && *p != ' ' && *p != '\t') p++;
    *len = (size_t)(p - start);
    return start;
}

/* True when the control channel to the Tracker is alive and JOIN has
 * completed; commands that need the Tracker (list/search/get/share while
 * online) all check this first. */
static int is_connected(peer_ctx_t *ctx) { return ctx->link.state == LINK_READY; }

/* Handles "share <path>": checks the file is valid locally (a regular,
 * readable file, name/size within protocol limits, not already shared),
 * then:
 *  - if online: sends SHARE to the Tracker (the local share list is only
 *    updated once the Tracker replies OK, see link.c, so a file the
 *    Tracker rejects never gets recorded as shared by mistake);
 *  - if offline: adds it straight to the local list and reports success
 *    immediately (it's resent to the Tracker on reconnect, see link.c). */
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
        /* shares_add only runs once the Tracker replies OK (see link.c),
         * so if the Tracker rejects it (e.g. ALREADY_SHARED) the local
         * list is never left holding a file that wasn't actually accepted. */
        link_send_share(ctx, arg, filename, flen, size);
    } else {
        shares_add(&ctx->shares, arg, filename, flen, size);
        printf("SHARED %.*s %llu\n", (int)flen, filename, (unsigned long long)size);
    }
}

/* Handles "unshare <name>": checks the filename is valid and actually
 * shared, then sends UNSHARE to the Tracker (removed from the local list
 * once the Tracker replies OK) or removes it locally right away if
 * offline. */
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

/* Handles "shares": prints one SHARE_ENTRY line per file this peer is
 * currently sharing (reads purely local data, no Tracker round-trip
 * needed). */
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

/* Handles "list": asks the Tracker for the whole catalog (every file
 * anyone is sharing); the result (FILE .../LIST_END) is printed later by
 * link.c, not here, since it has to wait for the Tracker's reply. */
static void cmd_list(peer_ctx_t *ctx) {
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    link_send_list(ctx);
}

/* Handles "search <keyword>": validates the keyword then asks the Tracker
 * for name matches (the result also comes back and is printed later, same
 * as "list"). */
static void cmd_search(peer_ctx_t *ctx, const char *arg) {
    skip_ws(&arg);
    size_t len = strlen(arg);
    if (!is_connected(ctx)) { printf("ERR NOT_CONNECTED not connected\n"); return; }
    if (len == 0 || !validate_keyword(arg, len)) { printf("ERR BAD_COMMAND bad keyword\n"); return; }
    link_send_search(ctx, arg, len);
}

/* Handles "get <owner> <filename>": splits off the two words (owner name +
 * filename), rejects immediately if another download is already in
 * progress (each peer downloads at most one file at a time, see
 * download.c), then sends GET to the Tracker along with the requested
 * stream count (ctx->requested_streams). The actual download session is
 * only created later, once the Tracker replies GET_OK (see
 * download_on_get_ok). */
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

/* Handles "cancel": aborts the running download, if any (reports an error
 * if there isn't one). */
static void cmd_cancel(peer_ctx_t *ctx) {
    if (!download_is_active(ctx)) { printf("ERR BAD_COMMAND no active download\n"); return; }
    download_cancel(ctx);
}

/* Handles "status": prints one summary line — Tracker connection state,
 * the file currently being downloaded (if any), and how many sessions are
 * currently sending files to other peers. */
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

/* Handles "help": prints the command list in one compact line. */
static void cmd_help(void) {
    printf("commands: share <path> | unshare <name> | shares | list | search <kw> | "
           "get <owner> <name> | cancel | status | quit | help\n");
}

/* Main dispatcher (SPEC 8.2): splits off the first word as the command
 * name, the rest of the line as its argument, then calls the matching
 * cmd_*. "quit" is not split into its own cmd_* function because it needs
 * to wait for the Tracker's QUIT reply (up to 1 second) before exiting the
 * process, to get a chance at a clean connection close. */
void cli_handle_line(peer_ctx_t *ctx, const char *line) {
    size_t wlen; const char *word = first_word(line, &wlen);
    const char *rest = word + wlen;

    if (wlen == 0) return; /* empty line (whitespace only), ignore */
    /* Compare the length first, then strncmp, to avoid matching a prefix of
     * a longer command name (e.g. typing "status123" is not mistaken for
     * "status"). */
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
            /* Wait at most 1 second, polling for data from the Tracker
             * meanwhile (link_on_readable handles the QUIT_OK/ERR frame
             * itself and updates ctx->link.state). The loop stops early
             * once the link is no longer READY (the close is considered
             * done), or exits anyway after 1 second even if the Tracker
             * hasn't replied yet. */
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
