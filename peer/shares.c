/* peer/shares.c — see shares.h. */
#include "shares.h"
#include <stdio.h>
#include <string.h>

/* Zeroes the table; all entries start as not-in-use. */
void shares_init(shares_list_t *sl) {
    memset(sl, 0, sizeof *sl);
}

/* Linear scan over the fixed-size table for an in-use entry whose filename
 * matches exactly (length + bytes, not NUL-terminated comparison). */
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

/* Rejects duplicate filenames outright (one shared file per name); otherwise
 * finds the first free slot (not necessarily sequential after removals) and
 * fills it in. */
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

/* Marks the matching entry free (does not touch the underlying file on
 * disk); the slot becomes available for reuse by a later shares_add. */
int shares_remove(shares_list_t *sl, const char *filename, size_t filename_len) {
    share_entry_t *e = shares_find(sl, filename, filename_len);
    if (!e) return 0;
    e->in_use = 0;
    sl->count--;
    return 1;
}
