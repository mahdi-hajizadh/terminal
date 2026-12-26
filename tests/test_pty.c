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
#include <sys/ioctl.h>
#include <sys/stat.h>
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

static const char *find_integration_dir(void)
{
    if (access("assets/shell-integration/bash-init.sh", R_OK) == 0) {
        return "assets/shell-integration";
    }
    if (access("../assets/shell-integration/bash-init.sh", R_OK) == 0) {
        return "../assets/shell-integration";
    }
    fprintf(stderr, "Could not locate assets/shell-integration/bash-init.sh\n");
    exit(1);
}

static void write_text_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    CHECK(fputs(content, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static void test_spawn_ex_working_dir_and_cwd(void)
{
    char tmpl[] = "/tmp/term_pty_cwd_XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);

    char *expected = realpath(dir, NULL);
    CHECK(expected != NULL);

    TerminalPtySpawnOpts opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = "/bin/bash",
        .working_dir = expected,
        .shell_integration = false,
        .integration_dir = NULL,
    };

    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);

    char cwd_buf[512];
    CHECK(pty_child_cwd(pty, cwd_buf, sizeof(cwd_buf)));
    CHECK(strcmp(cwd_buf, expected) == 0);

    /* Tiny buffer must fail safely without truncation claiming success */
    char tiny[4];
    CHECK(!pty_child_cwd(pty, tiny, sizeof(tiny)));
    CHECK(tiny[0] == '\0');

    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    char cmd[700];
    snprintf(cmd, sizeof(cmd),
             "echo __PWD=\"$(pwd)\"__VER=\"$TERM_PROGRAM_VERSION\"__\n");
    send_all(io, cmd);

    char needle[700];
    snprintf(needle, sizeof(needle), "__PWD=%s__VER=0.8.0__", expected);
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, needle, 5000, NULL));

    /* Verify pty_child_cwd tracks cd changes live */
    send_all(io, "cd /tmp && echo __CD\"\"_DONE__\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__CD_DONE__",
                          5000, NULL));
    CHECK(pty_child_cwd(pty, cwd_buf, sizeof(cwd_buf)));
    CHECK(strcmp(cwd_buf, "/tmp") == 0);

    send_all(io, "\x04");
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* Invalid working_dir falls back cleanly rather than failing spawn */
    opts.working_dir = "/nonexistent/working/dir/xyz";
    pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    CHECK(pty_child_cwd(pty, cwd_buf, sizeof(cwd_buf)));
    CHECK(cwd_buf[0] == '/');
    CHECK(pty_close_and_reap(pty, 500) != -1);

    free(expected);
    CHECK(rmdir(dir) == 0);
    printf("PASS: test_spawn_ex_working_dir_and_cwd\n");
}

static void test_spawn_ex_bash_shell_integration(void)
{
    const char *int_dir = find_integration_dir();

    char home_tmpl[] = "/tmp/term_pty_home_XXXXXX";
    char *tmp_home = mkdtemp(home_tmpl);
    CHECK(tmp_home != NULL);

    char bashrc_path[512];
    snprintf(bashrc_path, sizeof(bashrc_path), "%s/.bashrc", tmp_home);
    write_text_file(bashrc_path, "export HISTFILE=/dev/null\nexport MY_RC_MARKER='__BASHRC_OK__'\n");

    char wd_tmpl[] = "/tmp/term_pty_si_wd_XXXXXX";
    char *tmp_wd = mkdtemp(wd_tmpl);
    CHECK(tmp_wd != NULL);

    const char *orig_home = getenv("HOME");
    char *saved_home = (orig_home != NULL) ? strdup(orig_home) : NULL;
    CHECK(setenv("HOME", tmp_home, 1) == 0);

    TerminalPtySpawnOpts opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = "/bin/bash",
        .working_dir = tmp_wd,
        .shell_integration = true,
        .integration_dir = int_dir,
    };

    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    /* Expect OSC 133;A and OSC 7 automatically from initial prompt */
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "\033]133;A\033\\",
                          5000, NULL));
    CHECK(strstr(out, "\033]7;file://") != NULL);
    CHECK(strstr(out, tmp_wd) != NULL);

    /* User .bashrc must also have been sourced */
    send_all(io, "echo \"${MY_RC_MARKER}\"\n");
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "__BASHRC_OK__",
                          5000, NULL));

    send_all(io, "\x04");
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    if (saved_home != NULL) {
        CHECK(setenv("HOME", saved_home, 1) == 0);
        free(saved_home);
    } else {
        unsetenv("HOME");
    }
    char hist_path[512];
    snprintf(hist_path, sizeof(hist_path), "%s/.bash_history", tmp_home);
    (void)unlink(hist_path);
    CHECK(unlink(bashrc_path) == 0);
    CHECK(rmdir(tmp_home) == 0);
    CHECK(rmdir(tmp_wd) == 0);
    printf("PASS: test_spawn_ex_bash_shell_integration\n");
}

static void test_spawn_ex_zsh_shell_integration(void)
{
    const char *zsh_path = NULL;
    if (access("/usr/bin/zsh", X_OK) == 0) {
        zsh_path = "/usr/bin/zsh";
    } else if (access("/bin/zsh", X_OK) == 0) {
        zsh_path = "/bin/zsh";
    }
    if (zsh_path == NULL) {
        printf("SKIP: test_spawn_ex_zsh_shell_integration (zsh not installed)\n");
        return;
    }

    const char *int_dir = find_integration_dir();

    char zdot_tmpl[] = "/tmp/term_pty_zdot_XXXXXX";
    char *tmp_zdot = mkdtemp(zdot_tmpl);
    CHECK(tmp_zdot != NULL);

    char zshrc_path[512];
    snprintf(zshrc_path, sizeof(zshrc_path), "%s/.zshrc", tmp_zdot);
    write_text_file(zshrc_path, "unset HISTFILE\nexport MY_ZSH_MARKER='__ZSHRC_OK__'\n");

    char wd_tmpl[] = "/tmp/term_pty_zsh_wd_XXXXXX";
    char *tmp_wd = mkdtemp(wd_tmpl);
    CHECK(tmp_wd != NULL);

    const char *orig_zdot = getenv("ZDOTDIR");
    char *saved_zdot = (orig_zdot != NULL) ? strdup(orig_zdot) : NULL;
    CHECK(setenv("ZDOTDIR", tmp_zdot, 1) == 0);

    TerminalPtySpawnOpts opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = zsh_path,
        .working_dir = tmp_wd,
        .shell_integration = true,
        .integration_dir = int_dir,
    };

    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[65536];
    size_t out_len = 0;
    out[0] = '\0';

    /* Expect OSC 133;A and OSC 7 automatically from initial prompt */
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "\033]133;A\033\\",
                          5000, NULL));
    CHECK(strstr(out, "\033]7;file://") != NULL);
    CHECK(strstr(out, tmp_wd) != NULL);

    /* User .zshrc sourced and ZDOTDIR restored cleanly */
    send_all(io, "echo \"${MY_ZSH_MARKER}|${ZDOTDIR}|${TERMINAL_ORIG_ZDOTDIR:-UNSET}\"\n");
    char needle[700];
    snprintf(needle, sizeof(needle), "__ZSHRC_OK__|%s|UNSET", tmp_zdot);
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, needle, 5000, NULL));

    send_all(io, "\x04");
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    if (saved_zdot != NULL) {
        CHECK(setenv("ZDOTDIR", saved_zdot, 1) == 0);
        free(saved_zdot);
    } else {
        unsetenv("ZDOTDIR");
    }
    char zhist_path[512];
    snprintf(zhist_path, sizeof(zhist_path), "%s/.zsh_history", tmp_zdot);
    (void)unlink(zhist_path);
    CHECK(unlink(zshrc_path) == 0);
    CHECK(rmdir(tmp_zdot) == 0);
    CHECK(rmdir(tmp_wd) == 0);
    printf("PASS: test_spawn_ex_zsh_shell_integration\n");
}

static void test_spawn_ex_exec_argv(void)
{
    /* 1. Direct absolute path execution */
    const char *echo_argv[] = {"/bin/echo", "hello-exec", NULL};
    TerminalPtySpawnOpts opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = "/nonexistent/should-be-ignored",
        .working_dir = NULL,
        .shell_integration = true,
        .integration_dir = find_integration_dir(),
        .exec_argv = echo_argv,
    };

    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[4096];
    size_t out_len = 0;
    out[0] = '\0';
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "hello-exec",
                          5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* 2. PATH lookup without leading '/' */
    const char *printf_argv[] = {"printf", "%s", "custom", NULL};
    opts.exec_argv = printf_argv;
    pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    out_len = 0;
    out[0] = '\0';
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, "custom",
                          5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* 3. Preserves TERM/COLORTERM/TERM_PROGRAM/TERM_PROGRAM_VERSION/working_dir */
    char wd_tmpl[] = "/tmp/term_pty_exec_wd_XXXXXX";
    char *tmp_wd = mkdtemp(wd_tmpl);
    CHECK(tmp_wd != NULL);
    char *expected_wd = realpath(tmp_wd, NULL);
    CHECK(expected_wd != NULL);

    const char *env_argv[] = {
        "/bin/sh", "-c",
        "printf '__T=%s__C=%s__P=%s__V=%s__D=%s__\\n' \"$TERM\" \"$COLORTERM\" \"$TERM_PROGRAM\" \"$TERM_PROGRAM_VERSION\" \"$(pwd)\"",
        NULL
    };
    opts.exec_argv = env_argv;
    opts.working_dir = expected_wd;
    pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char needle[768];
    snprintf(needle, sizeof(needle),
             "__T=xterm-256color__C=truecolor__P=terminal__V=0.8.0__D=%s__",
             expected_wd);
    out_len = 0;
    out[0] = '\0';
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, needle,
                          5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* 4. Nonexistent command reports ENOENT */
    const char *bad_argv[] = {"definitely_nonexistent_cmd_xyz_99999", NULL};
    opts.exec_argv = bad_argv;
    err = 0;
    pty = pty_spawn_ex(&opts, &err);
    CHECK(pty == NULL);
    CHECK(err == ENOENT);

    free(expected_wd);
    CHECK(rmdir(tmp_wd) == 0);
    printf("PASS: test_spawn_ex_exec_argv\n");
}

static void test_spawn_ex_fish_xdg_data_dirs(void)
{
    const char *int_dir = find_integration_dir();
    char *abs_int_dir = realpath(int_dir, NULL);
    CHECK(abs_int_dir != NULL);

    char expected_fish_dir[1024];
    snprintf(expected_fish_dir, sizeof(expected_fish_dir), "%s/fish", abs_int_dir);

    /* Create mock executable named 'fish' to verify XDG_DATA_DIRS injection
     * even when fish is not installed on the host. */
    char bin_tmpl[] = "/tmp/term_pty_fishbin_XXXXXX";
    char *tmp_bin = mkdtemp(bin_tmpl);
    CHECK(tmp_bin != NULL);

    char mock_fish[512];
    snprintf(mock_fish, sizeof(mock_fish), "%s/fish", tmp_bin);
    write_text_file(mock_fish,
                    "#!/bin/sh\n"
                    "printf '__XDG=%s__VER=%s__\\n' \"${XDG_DATA_DIRS:-UNSET}\" \"$TERM_PROGRAM_VERSION\"\n");
    CHECK(chmod(mock_fish, 0755) == 0);

    const char *orig_xdg = getenv("XDG_DATA_DIRS");
    char *saved_xdg = (orig_xdg != NULL) ? strdup(orig_xdg) : NULL;

    /* Case A: XDG_DATA_DIRS unset -> defaults existing to /usr/local/share:/usr/share */
    CHECK(unsetenv("XDG_DATA_DIRS") == 0);
    TerminalPtySpawnOpts opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = mock_fish,
        .working_dir = NULL,
        .shell_integration = true,
        .integration_dir = int_dir,
        .exec_argv = NULL,
    };

    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[4096];
    size_t out_len = 0;
    out[0] = '\0';
    char needle[1400];
    snprintf(needle, sizeof(needle),
             "__XDG=%s:/usr/local/share:/usr/share__VER=0.8.0__",
             expected_fish_dir);
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, needle, 5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* Case B: XDG_DATA_DIRS already set -> prepends <abs_int_dir>/fish */
    CHECK(setenv("XDG_DATA_DIRS", "/custom/data:/opt/share", 1) == 0);
    pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    out_len = 0;
    out[0] = '\0';
    snprintf(needle, sizeof(needle),
             "__XDG=%s:/custom/data:/opt/share__VER=0.8.0__",
             expected_fish_dir);
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len, needle, 5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* Case C: real fish interactive auto-load check if installed */
    const char *fish_path = NULL;
    if (access("/usr/bin/fish", X_OK) == 0) {
        fish_path = "/usr/bin/fish";
    } else if (access("/bin/fish", X_OK) == 0) {
        fish_path = "/bin/fish";
    }
    if (fish_path != NULL) {
        char wd_tmpl[] = "/tmp/term_pty_fish_wd_XXXXXX";
        char *tmp_wd = mkdtemp(wd_tmpl);
        CHECK(tmp_wd != NULL);

        opts.shell_path = fish_path;
        opts.working_dir = tmp_wd;
        pty = pty_spawn_ex(&opts, &err);
        CHECK(pty != NULL);
        io = io_thread_start(pty_master_fd(pty), NULL, NULL);
        CHECK(io != NULL);

        char fish_out[65536];
        size_t fish_len = 0;
        fish_out[0] = '\0';
        CHECK(wait_for_substr(io, fish_out, sizeof(fish_out), &fish_len,
                              "\033]133;A\033\\", 5000, NULL));
        CHECK(strstr(fish_out, "\033]7;file://") != NULL);

        send_all(io, "\x04");
        wait_for_eof(io, 5000);
        io_thread_stop_and_join(io);
        status = pty_close_and_reap(pty, 1000);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        CHECK(rmdir(tmp_wd) == 0);
        printf("PASS: test_spawn_ex_fish_xdg_data_dirs (mock + real fish)\n");
    } else {
        printf("PASS: test_spawn_ex_fish_xdg_data_dirs (mock verified; fish not installed)\n");
    }

    if (saved_xdg != NULL) {
        CHECK(setenv("XDG_DATA_DIRS", saved_xdg, 1) == 0);
        free(saved_xdg);
    } else {
        unsetenv("XDG_DATA_DIRS");
    }
    free(abs_int_dir);
    CHECK(unlink(mock_fish) == 0);
    CHECK(rmdir(tmp_bin) == 0);
}

static void test_resize_px(void)
{
    int err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &err);
    CHECK(pty != NULL);

    CHECK(pty_resize_px(pty, 100, 30, 1000, 660) == 0);
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    CHECK(ioctl(pty_master_fd(pty), TIOCGWINSZ, &ws) == 0);
    CHECK(ws.ws_col == 100 && ws.ws_row == 30);
    CHECK(ws.ws_xpixel == 1000 && ws.ws_ypixel == 660);

    /* Clamping: negative -> 0, > 65535 -> 65535 */
    CHECK(pty_resize_px(pty, 80, 24, -42, 99999) == 0);
    memset(&ws, 0, sizeof(ws));
    CHECK(ioctl(pty_master_fd(pty), TIOCGWINSZ, &ws) == 0);
    CHECK(ws.ws_col == 80 && ws.ws_row == 24);
    CHECK(ws.ws_xpixel == 0 && ws.ws_ypixel == 65535);

    /* Backwards-compatible pty_resize() sets pixel dims to 0 */
    CHECK(pty_resize(pty, 90, 25) == 0);
    memset(&ws, 0, sizeof(ws));
    CHECK(ioctl(pty_master_fd(pty), TIOCGWINSZ, &ws) == 0);
    CHECK(ws.ws_col == 90 && ws.ws_row == 25);
    CHECK(ws.ws_xpixel == 0 && ws.ws_ypixel == 0);

    CHECK(pty_resize_px(NULL, 80, 24, 640, 384) == -1 && errno == EBADF);

    CHECK(pty_close_and_reap(pty, 500) != -1);
    printf("PASS: test_resize_px\n");
}

static void test_spawn_ex_cli_toolkit(void)
{
    const char *orig_tk = getenv("TERMINAL_CLI_TOOLKIT");
    char *saved_tk = (orig_tk != NULL) ? strdup(orig_tk) : NULL;

    const char *env_argv[] = {
        "/bin/sh", "-c",
        "printf '__TK=%s__VER=%s__\\n' \"${TERMINAL_CLI_TOOLKIT:-UNSET}\" \"$TERM_PROGRAM_VERSION\"",
        NULL
    };

    /* Case 1: cli_toolkit = true -> TERMINAL_CLI_TOOLKIT=1 */
    CHECK(unsetenv("TERMINAL_CLI_TOOLKIT") == 0);
    TerminalPtySpawnOpts opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = NULL,
        .working_dir = NULL,
        .shell_integration = false,
        .integration_dir = NULL,
        .exec_argv = env_argv,
        .cli_toolkit = true,
    };

    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    TerminalIoThread *io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    char out[4096];
    size_t out_len = 0;
    out[0] = '\0';
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len,
                          "__TK=1__VER=0.8.0__", 5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    int status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* Case 2: cli_toolkit = false strips inherited TERMINAL_CLI_TOOLKIT=1 */
    CHECK(setenv("TERMINAL_CLI_TOOLKIT", "1", 1) == 0);
    opts.cli_toolkit = false;
    pty = pty_spawn_ex(&opts, &err);
    CHECK(pty != NULL);
    io = io_thread_start(pty_master_fd(pty), NULL, NULL);
    CHECK(io != NULL);

    out_len = 0;
    out[0] = '\0';
    CHECK(wait_for_substr(io, out, sizeof(out), &out_len,
                          "__TK=UNSET__VER=0.8.0__", 5000, NULL));
    wait_for_eof(io, 5000);
    io_thread_stop_and_join(io);
    status = pty_close_and_reap(pty, 1000);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    if (saved_tk != NULL) {
        CHECK(setenv("TERMINAL_CLI_TOOLKIT", saved_tk, 1) == 0);
        free(saved_tk);
    } else {
        unsetenv("TERMINAL_CLI_TOOLKIT");
    }
    printf("PASS: test_spawn_ex_cli_toolkit\n");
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
    test_resize_px();
    test_clean_shutdown_busy_child();
    test_heavy_output_backpressure();
    test_drop_if_full_rate_limit();
    test_spawn_ex_working_dir_and_cwd();
    test_spawn_ex_bash_shell_integration();
    test_spawn_ex_zsh_shell_integration();
    test_spawn_ex_exec_argv();
    test_spawn_ex_fish_xdg_data_dirs();
    test_spawn_ex_cli_toolkit();

    /* NULL-safety smoke checks */
    io_thread_stop_and_join(NULL);
    CHECK(pty_close_and_reap(NULL, 0) == -1);
    CHECK(pty_master_fd(NULL) == -1);
    CHECK(pty_child_pid(NULL) == -1);
    CHECK(pty_is_exited(NULL));
    int err = 0;
    CHECK(pty_spawn_ex(NULL, &err) == NULL && err == EINVAL);
    char buf[64];
    CHECK(!pty_child_cwd(NULL, buf, sizeof(buf)));

    printf("ALL PTY TESTS PASSED\n");
    return 0;
}
