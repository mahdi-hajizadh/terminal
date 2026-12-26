#include "terminal/pty.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

/* Rate limit parameters for automatic engine replies (drop_if_full == true). */
#define REPLY_BUCKET_CAP    4096.0
#define REPLY_REFILL_BPS    8192.0

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t head; /* read index */
    size_t tail; /* write index */
    size_t len;
} RingBuf;

struct TerminalIoThread {
    int master_fd;
    int wake_fd;
    TerminalWakeUiFn wake_ui_cb;
    void *wake_ui_user;

    pthread_t thread;
    bool thread_started;
    atomic_bool stop;
    atomic_bool eof_atomic;

    pthread_mutex_t inbound_mu;
    RingBuf inbound;
    bool event_pending;
    bool eof;

    pthread_mutex_t outbound_mu;
    RingBuf outbound;
    double reply_tokens;
    int64_t last_refill_ns;
};

static bool rb_init(RingBuf *rb, size_t cap)
{
    rb->buf = malloc(cap);
    if (rb->buf == NULL) {
        return false;
    }
    rb->cap = cap;
    rb->head = 0;
    rb->tail = 0;
    rb->len = 0;
    return true;
}

static void rb_destroy(RingBuf *rb)
{
    free(rb->buf);
    rb->buf = NULL;
    rb->cap = 0;
    rb->head = 0;
    rb->tail = 0;
    rb->len = 0;
}

static size_t rb_free(const RingBuf *rb)
{
    return rb->cap - rb->len;
}

static size_t rb_write(RingBuf *rb, const uint8_t *src, size_t n)
{
    size_t avail = rb_free(rb);
    if (n > avail) {
        n = avail;
    }
    if (n == 0) {
        return 0;
    }

    size_t first = rb->cap - rb->tail;
    if (first > n) {
        first = n;
    }
    memcpy(rb->buf + rb->tail, src, first);
    size_t second = n - first;
    if (second > 0) {
        memcpy(rb->buf, src + first, second);
    }
    rb->tail = (rb->tail + n) % rb->cap;
    rb->len += n;
    return n;
}

static size_t rb_read(RingBuf *rb, uint8_t *dst, size_t n)
{
    if (n > rb->len) {
        n = rb->len;
    }
    if (n == 0) {
        return 0;
    }

    size_t first = rb->cap - rb->head;
    if (first > n) {
        first = n;
    }
    memcpy(dst, rb->buf + rb->head, first);
    size_t second = n - first;
    if (second > 0) {
        memcpy(dst + first, rb->buf, second);
    }
    rb->head = (rb->head + n) % rb->cap;
    rb->len -= n;
    return n;
}

static int64_t monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void wake_eventfd(int wake_fd)
{
    uint64_t one = 1;
    ssize_t r;
    do {
        r = write(wake_fd, &one, sizeof(one));
    } while (r < 0 && errno == EINTR);
    /* Ignore EAGAIN: counter is already non-zero and reader will wake. */
}

static void drain_eventfd(int wake_fd)
{
    uint64_t val;
    for (;;) {
        ssize_t r = read(wake_fd, &val, sizeof(val));
        if (r > 0) {
            continue;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

static void notify_ui_eof(TerminalIoThread *io)
{
    bool should_wake = false;
    pthread_mutex_lock(&io->inbound_mu);
    io->eof = true;
    if (!io->event_pending) {
        io->event_pending = true;
        should_wake = true;
    }
    pthread_mutex_unlock(&io->inbound_mu);

    atomic_store_explicit(&io->eof_atomic, true, memory_order_release);

    if (should_wake && io->wake_ui_cb != NULL) {
        io->wake_ui_cb(io->wake_ui_user);
    }
}

static void *io_thread_main(void *arg)
{
    TerminalIoThread *io = arg;
    uint8_t in_tmp[32768];
    uint8_t out_tmp[32768];
    size_t out_off = 0;
    size_t out_len = 0;
    bool eof_seen = false;

    for (;;) {
        if (atomic_load_explicit(&io->stop, memory_order_acquire)) {
            break;
        }

        size_t in_avail = 0;
        if (!eof_seen) {
            pthread_mutex_lock(&io->inbound_mu);
            in_avail = rb_free(&io->inbound);
            pthread_mutex_unlock(&io->inbound_mu);
        }

        bool have_out = (out_off < out_len);
        if (!eof_seen && !have_out) {
            pthread_mutex_lock(&io->outbound_mu);
            have_out = (io->outbound.len > 0);
            pthread_mutex_unlock(&io->outbound_mu);
        }

        struct pollfd fds[2];
        if (eof_seen || (in_avail == 0 && !have_out)) {
            /* Disable master_fd when at EOF or paused for backpressure with no
             * outbound data so poll() never spins on persistent POLLHUP/POLLERR. */
            fds[0].fd = -1;
            fds[0].events = 0;
            fds[0].revents = 0;
        } else {
            fds[0].fd = io->master_fd;
            fds[0].events = 0;
            if (in_avail > 0) {
                fds[0].events |= POLLIN;
            }
            if (have_out) {
                fds[0].events |= POLLOUT;
            }
            fds[0].revents = 0;
        }

        fds[1].fd = io->wake_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int pr = poll(fds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (fds[1].revents & POLLIN) {
            drain_eventfd(io->wake_fd);
        }

        if (atomic_load_explicit(&io->stop, memory_order_acquire)) {
            break;
        }

        /* Process outbound writes first to keep input latency crisp. */
        if (!eof_seen && ((fds[0].revents & POLLOUT) || have_out)) {
            for (;;) {
                if (out_off == out_len) {
                    out_off = 0;
                    pthread_mutex_lock(&io->outbound_mu);
                    out_len = rb_read(&io->outbound, out_tmp, sizeof(out_tmp));
                    pthread_mutex_unlock(&io->outbound_mu);
                    if (out_len == 0) {
                        break;
                    }
                }

                ssize_t w = write(io->master_fd, out_tmp + out_off,
                                  out_len - out_off);
                if (w > 0) {
                    out_off += (size_t)w;
                    continue;
                }
                if (w < 0 && errno == EINTR) {
                    continue;
                }
                if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    break;
                }
                /* EIO, EPIPE, EBADF, etc.: PTY slave is gone. */
                out_off = 0;
                out_len = 0;
                eof_seen = true;
                notify_ui_eof(io);
                break;
            }
        }

        /* Process inbound reads while ring buffer has free space. */
        if (!eof_seen && in_avail > 0 &&
            (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            size_t to_read = in_avail < sizeof(in_tmp) ? in_avail : sizeof(in_tmp);
            ssize_t r;
            do {
                r = read(io->master_fd, in_tmp, to_read);
            } while (r < 0 && errno == EINTR);

            if (r > 0) {
                bool should_wake = false;
                pthread_mutex_lock(&io->inbound_mu);
                (void)rb_write(&io->inbound, in_tmp, (size_t)r);
                if (!io->event_pending) {
                    io->event_pending = true;
                    should_wake = true;
                }
                pthread_mutex_unlock(&io->inbound_mu);

                if (should_wake && io->wake_ui_cb != NULL) {
                    io->wake_ui_cb(io->wake_ui_user);
                }
            } else if (r == 0) {
                eof_seen = true;
                notify_ui_eof(io);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                /* Spurious wakeup or drained by another read; retry next poll. */
            } else {
                /* On Linux, reading PTY master after slave closes yields EIO. */
                eof_seen = true;
                notify_ui_eof(io);
            }
        }
    }

    return NULL;
}

TerminalIoThread *io_thread_start(int master_fd,
                                  TerminalWakeUiFn wake_ui_cb,
                                  void *wake_ui_user)
{
    if (master_fd < 0) {
        errno = EBADF;
        return NULL;
    }

    TerminalIoThread *io = calloc(1, sizeof(*io));
    if (io == NULL) {
        return NULL;
    }

    io->master_fd = master_fd;
    io->wake_fd = -1;
    io->wake_ui_cb = wake_ui_cb;
    io->wake_ui_user = wake_ui_user;
    atomic_init(&io->stop, false);
    atomic_init(&io->eof_atomic, false);
    io->reply_tokens = REPLY_BUCKET_CAP;
    io->last_refill_ns = monotonic_ns();

    io->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (io->wake_fd < 0) {
        free(io);
        return NULL;
    }

    if (!rb_init(&io->inbound, TERMINAL_IO_INBOUND_CAP) ||
        !rb_init(&io->outbound, TERMINAL_IO_OUTBOUND_CAP)) {
        rb_destroy(&io->inbound);
        rb_destroy(&io->outbound);
        (void)close(io->wake_fd);
        free(io);
        errno = ENOMEM;
        return NULL;
    }

    if (pthread_mutex_init(&io->inbound_mu, NULL) != 0) {
        rb_destroy(&io->inbound);
        rb_destroy(&io->outbound);
        (void)close(io->wake_fd);
        free(io);
        return NULL;
    }
    if (pthread_mutex_init(&io->outbound_mu, NULL) != 0) {
        pthread_mutex_destroy(&io->inbound_mu);
        rb_destroy(&io->inbound);
        rb_destroy(&io->outbound);
        (void)close(io->wake_fd);
        free(io);
        return NULL;
    }

    int err = pthread_create(&io->thread, NULL, io_thread_main, io);
    if (err != 0) {
        pthread_mutex_destroy(&io->outbound_mu);
        pthread_mutex_destroy(&io->inbound_mu);
        rb_destroy(&io->inbound);
        rb_destroy(&io->outbound);
        (void)close(io->wake_fd);
        free(io);
        errno = err;
        return NULL;
    }

    io->thread_started = true;
    return io;
}

size_t io_thread_drain_inbound(TerminalIoThread *io,
                               uint8_t *buf,
                               size_t max_len,
                               bool *more_available,
                               bool *eof_reached)
{
    if (more_available != NULL) {
        *more_available = false;
    }
    if (eof_reached != NULL) {
        *eof_reached = false;
    }
    if (io == NULL) {
        return 0;
    }

    pthread_mutex_lock(&io->inbound_mu);
    bool was_full = (io->inbound.len == io->inbound.cap);
    size_t n = (buf != NULL && max_len > 0) ? rb_read(&io->inbound, buf, max_len) : 0;
    bool now_empty = (io->inbound.len == 0);
    bool now_nonfull = (io->inbound.len < io->inbound.cap);
    bool eof_done = (io->eof && now_empty);

    if (now_empty) {
        io->event_pending = false;
    }
    pthread_mutex_unlock(&io->inbound_mu);

    if (more_available != NULL) {
        *more_available = !now_empty;
    }
    if (eof_reached != NULL) {
        *eof_reached = eof_done;
    }

    if (was_full && now_nonfull) {
        wake_eventfd(io->wake_fd);
    }

    return n;
}

size_t io_thread_write_outbound(TerminalIoThread *io,
                                const uint8_t *data,
                                size_t len,
                                bool drop_if_full)
{
    if (io == NULL || data == NULL || len == 0) {
        return 0;
    }
    if (atomic_load_explicit(&io->eof_atomic, memory_order_acquire)) {
        return 0;
    }

    size_t accepted = 0;

    pthread_mutex_lock(&io->outbound_mu);
    if (drop_if_full) {
        int64_t now = monotonic_ns();
        int64_t elapsed_ns = now - io->last_refill_ns;
        if (elapsed_ns > 0) {
            io->reply_tokens += ((double)elapsed_ns / 1e9) * REPLY_REFILL_BPS;
            if (io->reply_tokens > REPLY_BUCKET_CAP) {
                io->reply_tokens = REPLY_BUCKET_CAP;
            }
            io->last_refill_ns = now;
        }
        if (len <= rb_free(&io->outbound) && (double)len <= io->reply_tokens) {
            accepted = rb_write(&io->outbound, data, len);
            io->reply_tokens -= (double)accepted;
        }
    } else {
        accepted = rb_write(&io->outbound, data, len);
    }
    pthread_mutex_unlock(&io->outbound_mu);

    if (accepted > 0) {
        wake_eventfd(io->wake_fd);
    }
    return accepted;
}

void io_thread_stop_and_join(TerminalIoThread *io)
{
    if (io == NULL) {
        return;
    }

    atomic_store_explicit(&io->stop, true, memory_order_release);
    wake_eventfd(io->wake_fd);

    if (io->thread_started) {
        (void)pthread_join(io->thread, NULL);
        io->thread_started = false;
    }

    pthread_mutex_destroy(&io->outbound_mu);
    pthread_mutex_destroy(&io->inbound_mu);
    rb_destroy(&io->inbound);
    rb_destroy(&io->outbound);
    if (io->wake_fd >= 0) {
        (void)close(io->wake_fd);
        io->wake_fd = -1;
    }
    free(io);
}
