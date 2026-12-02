/* peer/cli.h — stdin command parsing and local-command handling (SPEC 8.2). */
#ifndef PEER_CLI_H
#define PEER_CLI_H
#include "peer_ctx.h"

/* Parses and executes one line of user input (no trailing newline). */
void cli_handle_line(peer_ctx_t *ctx, const char *line);

#endif
