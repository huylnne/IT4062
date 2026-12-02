/* peer/shares.h — local shared-file list (SPEC 7.4). RAM only. */
#ifndef PEER_SHARES_H
#define PEER_SHARES_H
#include "peer_ctx.h"

void shares_init(shares_list_t *sl);
/* Adds (path, filename, size). Returns 0 on success, -1 if list is full
 * or filename already present. */
int shares_add(shares_list_t *sl, const char *path, const char *filename,
               size_t filename_len, uint64_t size);
/* Removes by filename. Returns 1 if removed, 0 if not found. */
int shares_remove(shares_list_t *sl, const char *filename, size_t filename_len);
/* Finds by filename. Returns pointer or NULL. */
share_entry_t *shares_find(shares_list_t *sl, const char *filename, size_t filename_len);

#endif
