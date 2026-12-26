#include "terminal/pty.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

typedef struct {
    atomic_int wake_count;
} WakeState;

static void on_wake(void *user)
{
    WakeState *st = user;
    atomic_fetch_add_explicit(&st->wake_count, 1, memory_order_relaxed);
}

static int64_t now_ms(void)
{
    struct timespec ts;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void sleep_ms(int ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

static void send_all(TerminalIoThread *io, const char *str)
{
    const uint8_t *p = (const uint8_t *)str;
    size_t rem = strlen(str);
    int64_t deadline = now_ms() + 5000;
    while (rem > 0) {
        size_t n = io_thread_write_outbound(io, p, rem, false);
        p += n;
        rem -= n;
        if (rem > 0) {
            CHECK(now_ms() < deadline);
            sleep_ms(2);
        }
    }
}

static bool wait_for_substr(TerminalIoThread *io,
                            char *accum,
                            size_t accum_cap,
                            size_t *accum_len,
                            const char *needle,
                            int timeout_ms,
                            bool *out_eof)
{
    uint8_t slice[TERMINAL_IO_DRAIN_MAX];
    int64_t deadline = now_ms() + timeout_ms;
    bool eof = false;

    while (now_ms() < deadline) {
        bool more = false;
        size_t n = io_thread_drain_inbound(io, slice, sizeof(slice), &more, &eof);
        if (n > 0) {
            if (*accum_len + n < accum_cap) {
                memcpy(accum + *accum_len, slice, n);
                *accum_len += n;
            } else {
                size_t keep = accum_cap / 2;
                if (n >= accum_cap - 1) {
                    memcpy(accum, slice + n - (accum_cap - 1), accum_cap - 1);
                    *accum_len = accum_cap - 1;
                } else {
                    memmove(accum, accum + (*accum_len - keep), keep);
                    *accum_len = keep;
                    size_t copy = n;
                    if (*accum_len + copy >= accum_cap) {
                        copy = accum_cap - 1 - *accum_len;
                    }
                    memcpy(accum + *accum_len, slice, copy);
                    *accum_len += copy;
                }
            }
            accum[*accum_len] = '\0';
            if (needle != NULL && strstr(accum, needle) != NULL) {
                if (out_eof != NULL) {
                    *out_eof = eof;
                }
                return true;
            }
        }
        if (eof) {
            if (out_eof != NULL) {
                *out_eof = true;
            }
            return (needle != NULL && strstr(accum, needle) != NULL);
        }
        if (!more) {
            sleep_ms(5);
        }
    }

    if (out_eof != NULL) {
        *out_eof = eof;
    }
    return false;
}

static void wait_for_eof(TerminalIoThread *io, int timeout_ms)
{
    uint8_t slice[TERMINAL_IO_DRAIN_MAX];
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        bool more = false;
        bool eof = false;
        (void)io_thread_drain_inbound(io, slice, sizeof(slice), &more, &eof);
        if (eof) {
            return;
        }
        if (!more) {
            sleep_ms(5);
        }
    }
    fprintf(stderr, "Timed out waiting for EOF\n");
    exit(1);
}

static void test_exec_failure(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, "/nonexistent/path/to/shell_xyz", &err);
    CHECK(pty == NULL);
    CHECK(err == ENOENT);
    printf("PASS: test_exec_failure (errno=%d)\n", err);
}

static void test_bash_echo_and_env(void)
{
    WakeState ws = {0};
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    CHECK(pty_master_fd(pty) >= 0);
    CHECK(pty_child_pid(pty) > 0);
    CHECK(!pty_is_exited(pty));

    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), on_wake, &ws);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    send_all(io, "printf '__TERM=%s__COLOR=%s__HELLO__\\n' \"$TERM\" \"$COLORTERM\"\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len,
                          "__TERM=xterm-256color__COLOR=truecolor__HELLO__",
                          5000, NULL));
    CHECK(atomic_load(&ws.wake_count) > 0);

    /* Ctrl+D cleanly exits Bash */
    send_all(io, "\x04");
    wait_for_eof(io, 5000);

    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("PASS: test_bash_echo_and_env\n");
}

static void test_sigpipe_pipeline(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    int64_t t0 = now_ms();
    send_all(io, "yes | head -n 1; echo __SIGPIPE\"\"_OK__\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__SIGPIPE_OK__",
                          3000, NULL));
    CHECK(now_ms() - t0 < 3000);

    send_all(io, "\x04");
    wait_for_eof(io, 5000);

    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("PASS: test_sigpipe_pipeline\n");
}

static void test_ctrl_c_and_ctrl_d(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    send_all(io, "sleep 30\n");
    sleep_ms(150);
    /* Ctrl+C interrupts sleep */
    send_all(io, "\x03");
    send_all(io, "echo __AFTER\"\"_SIGINT__\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__AFTER_SIGINT__",
                          3000, NULL));

    /* Ctrl+D exits Bash cleanly */
    send_all(io, "\x04");
    wait_for_eof(io, 5000);

    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("PASS: test_ctrl_c_and_ctrl_d\n");
}

static void test_resize(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    send_all(io, "echo __INIT__$(stty size)__\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__INIT__24 80__",
                          5000, NULL));

    CHECK(pty_resize(pty, 111, 37) == 0);
    sleep_ms(50);

    send_all(io, "echo __RESIZED__$(stty size)__\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__RESIZED__37 111__",
                          5000, NULL));

    send_all(io, "\x04");
    wait_for_eof(io, 5000);

    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("PASS: test_resize\n");
}

static void test_clean_shutdown_busy_child(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    pid_t child_pid = pty_child_pid(pty);
    CHECK(child_pid > 0);

    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    /* Spawn a busy job ignoring SIGHUP inside the same process group (set +m). */
    send_all(io, "set +m; trap '' HUP; echo __BUSY\"\"_START__; yes 'busy_line' >/dev/null & sleep 60\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__BUSY_START__",
                          5000, NULL));
    sleep_ms(100);

    io_thread_stop_and_join(io);
    int64_t t0 = now_ms();
    int status = pty_close_and_reap(pty, 150);
    CHECK(status != -1);
    CHECK(now_ms() - t0 < 2000);

    /* Ensure the child PID is completely reaped (no zombie) and the process
     * group finishes tearing down (SIGKILL is asynchronous across siblings). */
    int wstatus = 0;
    errno = 0;
    CHECK(waitpid(child_pid, &wstatus, WNOHANG) == -1 && errno == ECHILD);
    int64_t pg_deadline = now_ms() + 1000;
    bool pg_gone = false;
    while (now_ms() < pg_deadline) {
        errno = 0;
        if (kill(-child_pid, 0) == -1 && errno == ESRCH) {
            pg_gone = true;
            break;
        }
        sleep_ms(5);
    }
    CHECK(pg_gone);
    printf("PASS: test_clean_shutdown_busy_child\n");
}

static void test_heavy_output_backpressure(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    /* Emit >400 KiB (larger than 256 KiB inbound ring) and sleep briefly so
     * backpressure actually engages and resumes cleanly via eventfd. */
    send_all(io, "seq 1 60000; echo __SEQ\"\"_DONE__\n");
    sleep_ms(100);

    uint8_t slice[TERMINAL_IO_DRAIN_MAX];
    char tail[1024];
    size_t tail_len = 0;
    size_t total = 0;
    bool saw_done = false;
    int64_t deadline = now_ms() + 5000;

    while (now_ms() < deadline && !saw_done) {
        bool more = false;
        bool eof = false;
        size_t n = io_thread_drain_inbound(io, slice, sizeof(slice), &more, &eof);
        if (n > 0) {
            total += n;
            size_t keep = sizeof(tail) - 1;
            if (n >= keep) {
                memcpy(tail, slice + n - keep, keep);
                tail_len = keep;
            } else if (tail_len + n > keep) {
                size_t drop = (tail_len + n) - keep;
                memmove(tail, tail + drop, tail_len - drop);
                tail_len -= drop;
                memcpy(tail + tail_len, slice, n);
                tail_len += n;
            } else {
                memcpy(tail + tail_len, slice, n);
                tail_len += n;
            }
            tail[tail_len] = '\0';
            if (strstr(tail, "__SEQ_DONE__") != NULL) {
                saw_done = true;
            }
        } else if (eof) {
            break;
        } else if (!more) {
            sleep_ms(2);
        }
    }

    CHECK(saw_done);
    CHECK(total > TERMINAL_IO_INBOUND_CAP);

    send_all(io, "\x04");
    wait_for_eof(io, 5000);

    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("PASS: test_heavy_output_backpressure (bytes=%zu)\n", total);
}

static void test_drop_if_full_rate_limit(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    /* Burst past REPLY_BUCKET_CAP (4096 bytes) using drop_if_full=true:
     * automatic replies must eventually be dropped rather than flooding PTY. */
    uint8_t reply[64];
    memset(reply, 'R', sizeof(reply));
    size_t accepted = 0;
    size_t dropped = 0;
    for (int i = 0; i < 200; i++) {
        size_t n = io_thread_write_outbound(io, reply, sizeof(reply), true);
        if (n == sizeof(reply)) {
            accepted++;
        } else {
            CHECK(n == 0);
            dropped++;
        }
    }
    CHECK(accepted > 0);
    CHECK(dropped > 0);

    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 300);
    CHECK(status != -1);
    printf("PASS: test_drop_if_full_rate_limit (accepted=%zu dropped=%zu)\n",
           accepted, dropped);
}

int main(void)
{
    /* Match parent process policy: ignore SIGPIPE in parent, child resets it. */
    signal(SIGPIPE, SIG_IGN);

    test_exec_failure();
    test_bash_echo_and_env();
    test_sigpipe_pipeline();
    test_ctrl_c_and_ctrl_d();
    test_resize();
    test_clean_shutdown_busy_child();
    test_heavy_output_backpressure();
    test_drop_if_full_rate_limit();

    /* NULL-safety smoke checks */
    io_thread_stop_and_join(NULL);
    CHECK(pty_close_and_reap(NULL, 0) == -1);
    CHECK(pty_master_fd(NULL) == -1);
    CHECK(pty_child_pid(NULL) == -1);
    CHECK(pty_is_exited(NULL));

    printf("ALL PTY TESTS PASSED\n");
    return 0;
}
