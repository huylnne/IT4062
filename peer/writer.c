/* peer/writer.c — see writer.h. One writer thread per download session;
 * it only ever calls pwrite(). All cross-thread state is the job/result
 * rings below, guarded by job_mu, plus a self-pipe to wake poll().
 */
#include "writer.h"
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <time.h>

typedef struct {
    download_session_t *s;
    int disk_delay_ms;
} writer_arg_t;

/* Writer thread body: waits on job_cv for jobs, pwrite()s each one's slot
 * data to the right file offset (chunk * CHUNK_SIZE), optionally sleeping
 * first to simulate slow disk I/O (--fault-disk-delay, SPEC 8.3), then
 * posts the outcome to result_q and pings wake_pipe so the main thread's
 * poll() notices without busy-waiting. Exits once job_quit is set and the
 * job queue has drained. */
static void *writer_main(void *argp) {
    writer_arg_t *arg = (writer_arg_t *)argp;
    download_session_t *s = arg->s;
    int disk_delay_ms = arg->disk_delay_ms;
    free(arg);

    for (;;) {
        pthread_mutex_lock(&s->job_mu);
        while (s->job_count == 0 && !s->job_quit) {
            pthread_cond_wait(&s->job_cv, &s->job_mu);
        }
        if (s->job_count == 0 && s->job_quit) {
            pthread_mutex_unlock(&s->job_mu);
            break;
        }
        int slot = s->job_q[s->job_head];
        s->job_head = (s->job_head + 1) % RWND_SLOTS;
        s->job_count--;
        pthread_mutex_unlock(&s->job_mu);

        if (disk_delay_ms > 0) {
            struct timespec ts = { disk_delay_ms / 1000, (disk_delay_ms % 1000) * 1000000L };
            nanosleep(&ts, NULL);
        }

        uint32_t chunk = s->slots[slot].chunk;
        uint32_t len = s->slots[slot].len;
        off_t offset = (off_t)chunk * CHUNK_SIZE;
        ssize_t n = pwrite(s->fd_file, s->slots[slot].buf, len, offset);
        int ok = (n == (ssize_t)len);

        pthread_mutex_lock(&s->job_mu);
        int ridx = (s->result_head + s->result_count) % RWND_SLOTS;
        s->result_q[ridx].chunk = chunk;
        s->result_q[ridx].slot = slot;
        s->result_q[ridx].ok = ok;
        s->result_count++;
        pthread_mutex_unlock(&s->job_mu);

        uint8_t b = 1;
        ssize_t wn = write(s->wake_pipe[1], &b, 1);
        (void)wn;
    }
    return NULL;
}

int writer_start(download_session_t *s, const fault_opts_t *fault) {
    if (pipe(s->wake_pipe) != 0) return -1;
    set_nonblocking(s->wake_pipe[0]);
    set_nonblocking(s->wake_pipe[1]);
    if (pthread_mutex_init(&s->job_mu, NULL) != 0) return -1;
    if (pthread_cond_init(&s->job_cv, NULL) != 0) { pthread_mutex_destroy(&s->job_mu); return -1; }
    s->job_quit = 0;
    s->job_head = s->job_count = 0;
    s->result_head = s->result_count = 0;
    s->slots_count = RWND_SLOTS;

    writer_arg_t *arg = malloc(sizeof *arg);
    if (!arg) { pthread_cond_destroy(&s->job_cv); pthread_mutex_destroy(&s->job_mu); return -1; }
    arg->s = s;
    arg->disk_delay_ms = fault ? fault->fault_disk_delay_ms : 0;
    if (pthread_create(&s->writer_thread, NULL, writer_main, arg) != 0) {
        free(arg);
        pthread_cond_destroy(&s->job_cv);
        pthread_mutex_destroy(&s->job_mu);
        return -1;
    }
    s->writer_started = 1;
    return 0;
}

void writer_stop(download_session_t *s) {
    if (!s->writer_started) return;
    pthread_mutex_lock(&s->job_mu);
    s->job_quit = 1;
    pthread_cond_broadcast(&s->job_cv);
    pthread_mutex_unlock(&s->job_mu);
    pthread_join(s->writer_thread, NULL);
    pthread_cond_destroy(&s->job_cv);
    pthread_mutex_destroy(&s->job_mu);
    if (s->wake_pipe[0] >= 0) close(s->wake_pipe[0]);
    if (s->wake_pipe[1] >= 0) close(s->wake_pipe[1]);
    s->writer_started = 0;
}

/* Pushes slot onto the job ring (tail = job_head + job_count, mod
 * RWND_SLOTS) and wakes the writer thread. Caller (main thread) guarantees
 * the ring never overflows since slots_count == RWND_SLOTS caps how many
 * chunks can be in flight at once. */
void writer_submit(download_session_t *s, int slot) {
    pthread_mutex_lock(&s->job_mu);
    int idx = (s->job_head + s->job_count) % RWND_SLOTS;
    s->job_q[idx] = slot;
    s->job_count++;
    pthread_cond_signal(&s->job_cv);
    pthread_mutex_unlock(&s->job_mu);
}

/* Main thread: pops every pending write result off result_q (non-blocking,
 * returns once empty), frees each slot and decrements the owning channel's
 * `used` count, and updates chunk_state to DL_RECEIVED on success or sets
 * had_io_error on a failed pwrite. */
void writer_drain_results(download_session_t *s) {
    for (;;) {
        pthread_mutex_lock(&s->job_mu);
        if (s->result_count == 0) { pthread_mutex_unlock(&s->job_mu); break; }
        uint32_t chunk = s->result_q[s->result_head].chunk;
        int slot = s->result_q[s->result_head].slot;
        int ok = s->result_q[s->result_head].ok;
        s->result_head = (s->result_head + 1) % RWND_SLOTS;
        s->result_count--;
        pthread_mutex_unlock(&s->job_mu);

        int c = (int)(chunk % (uint32_t)s->streams);
        download_channel_t *ch = &s->ch[c];
        s->slots[slot].used = 0;
        ch->used--;
        if (ok) {
            s->chunk_state[chunk] = DL_RECEIVED;
            s->received_count++;
        } else {
            s->had_io_error = 1;
        }
    }
}

int writer_had_io_error(download_session_t *s) {
    return s->had_io_error;
}
