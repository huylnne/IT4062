/* peer/fault.c — see fault.h. */
#include "fault.h"
#include <stdlib.h>
#include <string.h>

void fault_init(fault_opts_t *f) {
    memset(f, 0, sizeof *f);
}

static int parse_prefixed_int(const char *arg, const char *prefix, int *out) {
    size_t plen = strlen(prefix);
    if (strncmp(arg, prefix, plen) != 0) return 0;
    *out = atoi(arg + plen);
    return 1;
}

int fault_parse_arg(fault_opts_t *f, const char *arg) {
    if (strncmp(arg, "--fault-drop=", 13) == 0) {
        const char *p = arg + 13;
        f->drop_count = 0;
        while (*p && f->drop_count < FAULT_DROP_MAX) {
            char *end;
            long v = strtol(p, &end, 10);
            if (end == p) break;
            f->drop_chunks[f->drop_count++] = (uint32_t)v;
            p = (*end == ',') ? end + 1 : end;
        }
        return 1;
    }
    int v;
    if (parse_prefixed_int(arg, "--fault-corrupt=", &v)) {
        f->has_corrupt = 1; f->corrupt_chunk = (uint32_t)v; return 1;
    }
    if (parse_prefixed_int(arg, "--fault-delay=", &v)) { f->fault_delay_ms = v; return 1; }
    if (parse_prefixed_int(arg, "--fault-disk-delay=", &v)) { f->fault_disk_delay_ms = v; return 1; }
    if (parse_prefixed_int(arg, "--fault-close-channel=", &v)) {
        f->has_close_channel = 1; f->close_channel = v; return 1;
    }
    return 0;
}

int fault_should_drop(const fault_opts_t *f, uint32_t chunk_id) {
    for (int i = 0; i < f->drop_count; i++) if (f->drop_chunks[i] == chunk_id) return 1;
    return 0;
}

int fault_should_corrupt(const fault_opts_t *f, uint32_t chunk_id) {
    return f->has_corrupt && f->corrupt_chunk == chunk_id;
}
