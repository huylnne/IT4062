/* peer/shares.c — see shares.h. */
#include "shares.h"
#include <stdio.h>
#include <string.h>

void shares_init(shares_list_t *sl) {
    memset(sl, 0, sizeof *sl);
}

share_entry_t *shares_find(shares_list_t *sl, const char *filename, size_t filename_len) {
    for (int i = 0; i < SHARES_MAX; i++) {
        if (sl->entries[i].in_use &&
            (size_t)sl->entries[i].filename_len == filename_len &&
            memcmp(sl->entries[i].filename, filename, filename_len) == 0) {
            return &sl->entries[i];
        }
    }
    return NULL;
}

int shares_add(shares_list_t *sl, const char *path, const char *filename,
               size_t filename_len, uint64_t size) {
    if (shares_find(sl, filename, filename_len)) return -1;
    if (sl->count >= SHARES_MAX) return -1;
    for (int i = 0; i < SHARES_MAX; i++) {
        if (!sl->entries[i].in_use) {
            share_entry_t *e = &sl->entries[i];
            e->in_use = 1;
            snprintf(e->path, sizeof e->path, "%s", path);
            memcpy(e->filename, filename, filename_len);
            e->filename_len = (int)filename_len;
            e->size = size;
            sl->count++;
            return 0;
        }
    }
    return -1;
}

int shares_remove(shares_list_t *sl, const char *filename, size_t filename_len) {
    share_entry_t *e = shares_find(sl, filename, filename_len);
    if (!e) return 0;
    e->in_use = 0;
    sl->count--;
    return 1;
}
