/* common/validate.h — input validation rules shared by Tracker and Peer
 * (SPEC v2 section 4.3). Never trust data from the network; call these
 * before using any string or size value.
 */
#ifndef BTL_VALIDATE_H
#define BTL_VALIDATE_H
#include <stddef.h>
#include <stdint.h>

/* Returns 1 if valid filename (len 1..255, no NUL/control bytes, no '/'
 * or '\\', not "." or ".."), else 0. */
int validate_filename(const char *s, size_t len);

/* Returns 1 if valid username (len 3..32, chars in [A-Za-z0-9_]). */
int validate_username(const char *s, size_t len);

/* Returns 1 if valid search keyword (len 1..255, no control bytes). */
int validate_keyword(const char *s, size_t len);

/* Returns 1 if 0 < size <= MAX_FILE_SIZE. */
int validate_filesize(uint64_t size);

/* Case-insensitive (ASCII letters only) substring search: returns 1 if
 * needle occurs somewhere in haystack. */
int ascii_ci_substr(const char *haystack, size_t hlen,
                     const char *needle, size_t nlen);

#endif
