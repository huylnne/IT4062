/* peer/cli.h — đọc lệnh từ stdin và xử lý lệnh cục bộ (SPEC 8.2). */
#ifndef PEER_CLI_H
#define PEER_CLI_H
#include "peer_ctx.h"

/* Phân tích và thực thi 1 dòng lệnh người dùng gõ vào (không có ký tự
 * xuống dòng ở cuối). */
void cli_handle_line(peer_ctx_t *ctx, const char *line);

#endif
