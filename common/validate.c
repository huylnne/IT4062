/* common/validate.c — implements filename/username/keyword/size validation
 * per SPEC v2 4.3. Written once, used by both Tracker and Peer.
 */
#include "validate.h"
#include "protocol.h"
#include <string.h>
#include <ctype.h>

static int is_control_byte(unsigned char c) {
    return c < 0x20 || c == 0x7F;
}

int validate_filename(const char *s, size_t len) {
    if (len < 1 || len > NAME_MAX_LEN) return 0;
    if (len == 1 && s[0] == '.') return 0;
    if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x00 || is_control_byte(c)) return 0;
        if (c == '/' || c == '\\') return 0;
    }
    return 1;
}

int validate_username(const char *s, size_t len) {
    if (len < USER_MIN_LEN || len > USER_MAX_LEN) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_';
        if (!ok) return 0;
    }
    return 1;
}

int validate_keyword(const char *s, size_t len) {
    if (len < 1 || len > NAME_MAX_LEN) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (is_control_byte(c)) return 0;
    }
    return 1;
}

int validate_filesize(uint64_t size) {
    return size > 0 && size <= MAX_FILE_SIZE;
}

static unsigned char ascii_lower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return (unsigned char)(c - 'A' + 'a');
    return c;
}

int ascii_ci_substr(const char *haystack, size_t hlen,
                     const char *needle, size_t nlen) {
    if (nlen == 0) return 1;
    if (nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        for (; j < nlen; j++) {
            if (ascii_lower((unsigned char)haystack[i+j]) !=
                ascii_lower((unsigned char)needle[j])) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}
