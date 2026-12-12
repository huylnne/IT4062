/* peer/writer.c — xem writer.h. Mỗi phiên tải có đúng 1 luồng ghi đĩa; nó
 * chỉ làm duy nhất 1 việc là gọi pwrite(). Mọi trạng thái dùng chung giữa 2
 * luồng là 2 vòng (ring) job/result bên dưới, được bảo vệ bởi job_mu, cộng
 * 1 "self-pipe" (wake_pipe) để đánh thức poll() ở luồng chính. */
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

/* Thân luồng ghi đĩa: chờ job_cv báo có việc, với mỗi việc thì pwrite() dữ
 * liệu trong slot ra đúng offset trong file (chunk * CHUNK_SIZE), có thể
 * ngủ trước 1 chút để mô phỏng đĩa chậm (--fault-disk-delay, SPEC 8.3),
 * rồi đưa kết quả vào result_q và ghi 1 byte vào wake_pipe để poll() ở
 * luồng chính nhận ra có kết quả mới mà không cần bận rộn chờ (busy-wait).
 * Luồng thoát khi job_quit được bật và hàng đợi job đã rỗng hẳn. */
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

/* Dựng toàn bộ hạ tầng cho luồng ghi đĩa của phiên s: self-pipe (wake_pipe)
 * để báo thức luồng chính, mutex + condition variable cho 2 vòng job/result,
 * rồi tạo luồng (pthread_create) chạy writer_main. Mọi bước có thể lỗi
 * (pipe/mutex/cond/thread) đều dọn dẹp đúng thứ tự ngược lại trước khi trả
 * về -1, tránh rò rỉ tài nguyên nếu lỡ lỗi giữa chừng. */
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

/* Báo cho luồng ghi đĩa dừng lại (đặt job_quit, đánh thức nó bằng
 * pthread_cond_broadcast phòng khi nó đang ngủ chờ việc), join để chắc nó
 * đã thoát hẳn rồi mới huỷ mutex/cond và đóng wake_pipe. An toàn khi gọi dù
 * writer_start từng thất bại giữa chừng, nhờ kiểm tra writer_started trước. */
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

/* Đẩy slot vào cuối vòng job (vị trí tail = job_head + job_count, mod
 * RWND_SLOTS) rồi đánh thức luồng ghi đĩa. Nơi gọi (luồng chính) đảm bảo
 * vòng này không bao giờ tràn, vì slots_count == RWND_SLOTS đã giới hạn số
 * chunk có thể "đang bay" (chưa ghi xong) cùng lúc. */
void writer_submit(download_session_t *s, int slot) {
    pthread_mutex_lock(&s->job_mu);
    int idx = (s->job_head + s->job_count) % RWND_SLOTS;
    s->job_q[idx] = slot;
    s->job_count++;
    pthread_cond_signal(&s->job_cv);
    pthread_mutex_unlock(&s->job_mu);
}

/* Gọi từ luồng chính: lấy hết mọi kết quả ghi đang chờ trong result_q
 * (không chặn, dừng ngay khi rỗng), giải phóng từng slot và giảm `used`
 * của kênh tương ứng, cập nhật chunk_state thành DL_RECEIVED nếu ghi thành
 * công, hoặc đặt had_io_error nếu pwrite lỗi. */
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

/* Đúng nếu đã từng có lần pwrite thất bại ở phiên này (nơi gọi dùng để
 * quyết định huỷ phiên với lỗi FILE_IO). */
int writer_had_io_error(download_session_t *s) {
    return s->had_io_error;
}
