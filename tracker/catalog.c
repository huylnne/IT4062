/* tracker/catalog.c — see catalog.h. Linear scan is fine: MAX_CATALOG=4096
 * and operations happen only on SHARE/UNSHARE/disconnect, not per-frame-hot-path.
 */
#include "catalog.h"
#include <string.h>

void catalog_init(catalog_t *cat) {
    memset(cat, 0, sizeof *cat);
}

/* Scans entries in insertion order (via cat->order) for an in-use entry
 * matching exactly (owner,filename). Shared lookup helper behind
 * catalog_find/catalog_remove/catalog_get_size. Returns the slot index into
 * cat->entries[], or -1 if no match. */
static int find_idx(catalog_t *cat, const char *owner, size_t owner_len,
                     const char *filename, size_t filename_len) {
    for (int k = 0; k < cat->count; k++) {
        int i = cat->order[k];
        catalog_entry_t *e = &cat->entries[i];
        if (!e->in_use) continue;
        if ((size_t)e->owner_len == owner_len &&
            memcmp(e->owner, owner, owner_len) == 0 &&
            (size_t)e->filename_len == filename_len &&
            memcmp(e->filename, filename, filename_len) == 0) {
            return i;
        }
    }
    return -1;
}

/* Public existence check: used by SHARE to reject duplicate (owner,filename)
 * announcements. */
int catalog_find(catalog_t *cat, const char *owner, size_t owner_len,
                  const char *filename, size_t filename_len) {
    return find_idx(cat, owner, owner_len, filename, filename_len) >= 0;
}

/* Inserts a new catalog entry for a file a CONTROL conn has just announced
 * via SHARE. Fails with -1 if the catalog is already at MAX_CATALOG (caller
 * reports ERR_FULL) or, defensively, if no free slot can be found even
 * though count < MAX_CATALOG (should not happen if count is kept in sync).
 * Does not check for duplicates; caller must catalog_find() first. */
int catalog_add(catalog_t *cat, int owner_conn, const char *owner, size_t owner_len,
                 const char *filename, size_t filename_len, uint64_t size) {
    if (cat->count >= MAX_CATALOG) return -1;
    /* find a free slot (entries array may have holes from removals) */
    int slot = -1;
    for (int i = 0; i < MAX_CATALOG; i++) {
        if (!cat->entries[i].in_use) { slot = i; break; }
    }
    if (slot < 0) return -1;
    catalog_entry_t *e = &cat->entries[slot];
    e->in_use = 1;
    e->owner_conn = owner_conn;
    memcpy(e->owner, owner, owner_len);
    e->owner_len = (int)owner_len;
    memcpy(e->filename, filename, filename_len);
    e->filename_len = (int)filename_len;
    e->size = size;
    cat->order[cat->count++] = slot;
    return 0;
}

/* Removes `slot` from the order[] insertion-order index (shifting later
 * entries down) and decrements count. Does not touch entries[slot] itself;
 * callers clear in_use before/after calling this. */
static void remove_from_order(catalog_t *cat, int slot) {
    for (int k = 0; k < cat->count; k++) {
        if (cat->order[k] == slot) {
            memmove(&cat->order[k], &cat->order[k+1],
                    (size_t)(cat->count - k - 1) * sizeof(int));
            cat->count--;
            return;
        }
    }
}

/* Removes a single (owner,filename) entry, used by the UNSHARE command. */
int catalog_remove(catalog_t *cat, const char *owner, size_t owner_len,
                    const char *filename, size_t filename_len) {
    int slot = find_idx(cat, owner, owner_len, filename, filename_len);
    if (slot < 0) return 0;
    cat->entries[slot].in_use = 0;
    remove_from_order(cat, slot);
    return 1;
}

/* Bulk cleanup when a CONTROL conn disconnects: removes every catalog entry
 * it owns so other peers no longer see files that are no longer being
 * served. Collects matching slots first, then removes them, to avoid
 * mutating cat->order while iterating over it. */
void catalog_remove_all_by_conn(catalog_t *cat, int owner_conn) {
    int slots[MAX_CATALOG];
    int n = 0;
    for (int k = 0; k < cat->count; k++) {
        int i = cat->order[k];
        if (cat->entries[i].in_use && cat->entries[i].owner_conn == owner_conn) {
            slots[n++] = i;
        }
    }
    for (int j = 0; j < n; j++) {
        cat->entries[slots[j]].in_use = 0;
        remove_from_order(cat, slots[j]);
    }
}

/* Used by GET handling to learn the file size (and total chunk count, derived
 * by the caller) before opening a transfer session. */
int catalog_get_size(catalog_t *cat, const char *owner, size_t owner_len,
                      const char *filename, size_t filename_len, uint64_t *size_out) {
    int slot = find_idx(cat, owner, owner_len, filename, filename_len);
    if (slot < 0) return 0;
    *size_out = cat->entries[slot].size;
    return 1;
}
