/* tracker/catalog.h — in-RAM shared-file catalog (SPEC 7.1, 7.2.1).
 * Key is (owner conn index's username, filename); insertion order preserved.
 */
#ifndef TRACKER_CATALOG_H
#define TRACKER_CATALOG_H

#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

typedef struct {
    int in_use;
    int owner_conn;              /* conn index of the owning CONTROL conn */
    char owner[USER_MAX_LEN + 1];
    int owner_len;
    char filename[NAME_MAX_LEN + 1];
    int filename_len;
    uint64_t size;
} catalog_entry_t;

typedef struct {
    catalog_entry_t entries[MAX_CATALOG];
    int order[MAX_CATALOG]; /* indices into entries[], in insertion order */
    int count;              /* number of live entries */
} catalog_t;

/* Zeroes the catalog (all entries free, count 0). Call once at startup. */
void catalog_init(catalog_t *cat);

/* Returns 1 if (owner,filename) already present. */
int catalog_find(catalog_t *cat, const char *owner, size_t owner_len,
                  const char *filename, size_t filename_len);

/* Adds an entry. Returns 0 on success, -1 if catalog is full (ERR_FULL). */
int catalog_add(catalog_t *cat, int owner_conn, const char *owner, size_t owner_len,
                 const char *filename, size_t filename_len, uint64_t size);

/* Removes the (owner,filename) entry if present. Returns 1 if removed, 0 if not found. */
int catalog_remove(catalog_t *cat, const char *owner, size_t owner_len,
                    const char *filename, size_t filename_len);

/* Removes every entry owned by owner_conn (peer disconnect cleanup). */
void catalog_remove_all_by_conn(catalog_t *cat, int owner_conn);

/* Looks up size of (owner,filename); returns 1 if found and sets *size_out. */
int catalog_get_size(catalog_t *cat, const char *owner, size_t owner_len,
                      const char *filename, size_t filename_len, uint64_t *size_out);

#endif
