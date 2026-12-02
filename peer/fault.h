/* peer/fault.h — test-only fault injection options (SPEC 8.3). */
#ifndef PEER_FAULT_H
#define PEER_FAULT_H
#include "peer_ctx.h"

void fault_init(fault_opts_t *f);
/* Parses one --fault-* or PEER_FIXED_WINDOW-style CLI argument. Returns 1 if
 * it recognized and consumed argv[i] (a single argument, "--x=y" form),
 * 0 if not a fault option. */
int fault_parse_arg(fault_opts_t *f, const char *arg);
/* True if chunk_id is in the first-send drop list. */
int fault_should_drop(const fault_opts_t *f, uint32_t chunk_id);
/* True if chunk_id is the one chunk to corrupt on first send. */
int fault_should_corrupt(const fault_opts_t *f, uint32_t chunk_id);

#endif
