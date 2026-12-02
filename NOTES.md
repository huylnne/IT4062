# NOTES.md

Per SPEC v2 rule 0.1.2: this file records every place the implementation
had to make a judgment call because the spec text was silent or
ambiguous, plus everything that is genuinely incomplete or unverified.
Nothing here should be read as "passed" unless a test run is quoted.

## Judgment calls (protocol-neutral, don't change the wire format)

1. **Binary output location (`bin/`).** SPEC 9.1's tree has a `tracker/`
   source directory and a `peer/` source directory, and SPEC 8 writes the
   CLI usage as `./tracker ...` / `./peer ...`. A regular file and a
   directory cannot share one name in the same parent directory, so the
   built executables are placed at `bin/tracker` and `bin/peer` instead
   of the repo root. All Makefile targets, test scripts and the README
   use `./bin/tracker` / `./bin/peer`.

2. **`peer/peer_ctx.h`.** SPEC 9.1's file table doesn't list this header.
   It holds one `peer_ctx_t` struct shared by every `peer/*.c` module, to
   avoid a mutable global (forbidden by SPEC 9.3) while still letting
   `cli.c`, `link.c`, `upload.c`, `download.c`, `writer.c`, `fault.c` and
   `main.c` all see the same state. It defines no wire format.

3. **Upload read-ahead stores chunk ids, not built frames.** SPEC 7.5's
   per-channel "hàng chờ gửi" (queue of up to 16 built CHUNK frames) is
   implemented as a queue of chunk *ids* only; the actual frame bytes are
   re-`pread()` from disk at the moment they're actually sent. The
   SHA-256 is still updated exactly once per chunk, in strictly
   increasing order, during the read-ahead pass itself (not at send
   time), so the hash-ordering requirement that motivates the read-ahead
   design in the first place is preserved. This trades one extra
   `pread()` per chunk for materially simpler code; the wire protocol is
   unaffected.

4. **`recv_buf_t` uses a read-cursor/write-cursor (`off`/`len`) scheme,
   not append-then-shift.** This isn't a style choice -- see "Bugs found
   and fixed" below; it's documented here because it changes the
   lifetime contract of the `payload` pointer `recvbuf_extract` returns
   (valid until the next `recvbuf_append`/`recvbuf_read_fd`, not just
   until the next `recvbuf_extract`).

5. **`--fault-delay`'s deferred-frame queue is bounded (256 entries).**
   If more than 256 ACK/NACK/REQ_RANGE frames are awaiting their delay
   at once (not reachable in any of this project's own tests, which use
   small files for this fault), additional ones bypass the delay rather
   than block or crash. Also, delayed frames are released from an
   unordered array (swap-with-last on removal), so two frames whose
   delay expires in the same tick are not guaranteed to be sent in the
   order they were originally queued. Neither affects correctness of the
   protocol itself, only the fault's fidelity under extreme load.

6. **A session's final OK/ERR racing its own data-channel closures.**
   SPEC 7.6 step 4 and SPEC 7.8 both have a peer send its final OK/ERR
   on the *control* channel and then close its *data* channels right
   after -- but these are different TCP connections with no ordering
   guarantee between them, and empirically the data channels' EOF
   regularly arrived (at the Tracker, and symmetrically at the other
   peer) before the control message did, which would otherwise be
   misreported as CHANNEL_LOST instead of SENT_OK/a clean finish. This
   was closed as a real bug (see below) with three cooperating
   mitigations: `conn_try_flush()` (Tracker attempts an immediate
   `send()` of a just-enqueued final control message before marking data
   conns for close), a short grace period before the Tracker escalates a
   data conn's closure to CHANNEL_LOST (`session_t.data_closed_pending`),
   and the mirror of that on the Peer side for its own uploads/downloads
   (`link_flush_blocking`, `download_session_t.channel_lost_pending`).
   This is a best-effort timing mitigation, not a protocol guarantee;
   it has proven reliable across many repeated test runs but is not
   mathematically race-free.

7. **"Session stalled" test accepts either NO_PROGRESS or SOURCE_GONE.**
   `tests/e2e_faults.sh`'s stall scenario freezes the *entire* source
   peer process (`kill -STOP`) for longer than `SESSION_IDLE_TIMEOUT`.
   That also starves its PING, so `CONTROL_SILENCE_TIMEOUT` (also
   30000ms) can legitimately win the race and the Tracker reports
   SOURCE_GONE instead of NO_PROGRESS -- both are correct Tracker
   reactions to "this peer went completely silent for 30s+". The test
   accepts either. Forcing NO_PROGRESS specifically would need freezing
   just the data flow while keeping PING alive, which the fault toolkit
   doesn't support and wasn't built given time constraints.

8. **`status` command's `tracker=` value.** SPEC 8.2 only documents
   `READY` and `DISCONNECTED`. The link's internal CONNECTING/JOINING/
   SYNCING states are all reported as `DISCONNECTED` for this line.

9. **netem.sh's four network profiles (LAN/Wi-Fi/4G/VPN) use generic
   reference RTT/bandwidth figures**, not the project report's own
   section 7 table (not available to this implementation; SPEC 10.3
   explicitly says that table is the source). Substitute the report's
   real numbers if they differ. See "Not run" below -- this script was
   never executed end-to-end in this environment.

## Bugs found and fixed during implementation (recorded since they
materially change behavior from an earlier commit; listed so a reviewer
knows what to look at, not as a judgment call)

- **`common/frame.c` `recvbuf_extract` memory corruption (critical).**
  The original implementation decoded a frame's header, handed back a
  `payload` pointer into the buffer, and *then* `memmove`d the buffer's
  remaining bytes down to offset 0 in the same call -- and that move's
  destination range very often overlapped the payload region it had
  just returned a pointer to (whenever more than 22 bytes of a
  subsequent frame were already buffered, which is the common case for
  back-to-back CHUNK frames). This silently corrupted every multi-frame
  transfer's data with bytes from a later frame. Rewritten to a
  read-cursor/write-cursor scheme (like `byte_queue_t`): extraction only
  advances a cursor, never moves memory; compaction happens lazily in
  `recvbuf_append`/`recvbuf_read_fd`, which only run after the caller is
  done with the previous payload.
- **`upload_channel_t.pending_chunks[16]` one-element overflow.** SPEC
  7.5's read-ahead cap is 16 chunks per channel, but the code also
  appends one DONE_MARKER past that cap once reading finishes, silently
  overflowing a 16-element array whenever a channel's own chunk count
  was an exact multiple of 16 (e.g. any file whose size made
  `total_chunks / streams` come out to exactly 16, such as a 1,048,576
  byte file with the default 4 streams). Fixed by sizing the array
  `UPLOAD_READAHEAD_MAX + 1`.
- **`tests/lib.sh` `start_peer` orphaned child processes.** Its
  backgrounded subshell didn't `exec` the peer binary as its last step,
  so `$!` was the wrapper subshell's PID; killing that PID could leave
  the actual peer process running, orphaned. This is why dozens of
  stray `tracker`/`peer` processes accumulated across manual test runs
  during development. Fixed with `exec "$PEER_BIN" ...` as the
  subshell's final command.

## Known remaining gaps (not done, said so rather than claimed)

- **fake_peer.c scenarios not implemented:** `data_join_timeout`,
  `relay_integrity`, `wrong_direction`, `channel_lost` (as a scripted
  raw-protocol scenario; the *behavior* itself is exercised via real
  peer binaries in `tests/e2e_channels.sh`'s `fault_close_channel` case
  and `tests/e2e_flow.sh`'s `slow_disk_rwnd` case), `busy_limit` (also
  covered instead via real peers in `tests/e2e_catalog.sh`).
- **fake_tracker.c scenarios not implemented:** `resync`,
  `retry_exhaust`.
- **A cosmetic duplicate print:** `TRACKER_LOST` is occasionally printed
  twice in a row by a peer on disconnect (observed in manual testing,
  not reliably reproduced in the automated suites, and does not affect
  correctness -- the link's internal state machine and reconnect logic
  behave correctly either way). Not root-caused given time constraints.
- **`tests/netem.sh` was written to match SPEC 10.3's description (4
  network profiles x 3 modes = 12 RESULT lines, fixed-window-8 via
  `PEER_FIXED_WINDOW=8`) but has NOT been run end-to-end in this
  environment.** This sandbox's user has `sudo` in its group list but
  `sudo` itself requires interactive authentication here
  (`sudo -n` fails with "interactive authentication is required"), so
  `tc qdisc` cannot be exercised. `bash tests/netem.sh` was run without
  root and correctly refuses with an error message, which is the one
  thing that could be verified. If run with real root access, treat its
  very first execution as a first real test of that code path.
- **M7 exhaustive coverage:** the full catalog of fake_peer/fake_tracker
  scenarios in SPEC 10.2 is not 100% implemented (see above); the core
  mechanisms are still exercised end-to-end -- RWND genuinely reaching 0
  and recovering (`e2e_flow.sh`), exact nack/req_range/resent counts for
  the spec's drop+corrupt scenario at N=1 and N=4 (`e2e_faults.sh`),
  multi-stream in {1,2,4,8} plus the 1 MiB threshold (`e2e_channels.sh`),
  a real Tracker restart and reconnect with resync (`e2e_reconnect.sh`)
  -- are all tested and passing.

## What was verified and how (see final report for exact command output)

`make clean && make` (no warnings), `tests/unit_test` (113/113),
`make test` (59/59 across 7 e2e scripts, ~32s), `SLOW=1 make test`
(63/63 across the same 7 scripts with their SLOW-only steps included,
~111s), `make asan && make test-asan` (same 59 e2e-script passes,
AddressSanitizer/UndefinedBehaviorSanitizer report nothing).
