#include "terminal/pty.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* Implemented in src/process/child.c */
void terminal_child_exec(const char *slave_name,
                         const char *exec_path,
                         char *const argv[],
                         char *const envp[],
                         const char *working_dir,
                         const char *home_dir,
                         int err_fd);

struct TerminalPty {
    int master_fd;
    pid_t child_pid;
    bool exited;
    int exit_status;
};

static unsigned short clamp_dim(int v, unsigned short fallback)
{
    if (v <= 0) {
        return fallback;
    }
    if (v > 65535) {
        return 65535;
    }
    return (unsigned short)v;
}

static unsigned short clamp_px(int v)
{
    if (v <= 0) {
        return 0;
    }
    if (v > 65535) {
        return 65535;
    }
    return (unsigned short)v;
}

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return (slash != NULL && slash[1] != '\0') ? (slash + 1) : path;
}

static void free_str_array(char **arr)
{
    if (arr == NULL) {
        return;
    }
    for (size_t i = 0; arr[i] != NULL; i++) {
        free(arr[i]);
    }
    free(arr);
}

static bool has_env_key(const char *entry, const char *key, size_t key_len)
{
    return strncmp(entry, key, key_len) == 0 && entry[key_len] == '=';
}

static bool colon_list_contains(const char *list, const char *dir)
{
    if (list == NULL || dir == NULL || dir[0] == '\0') {
        return false;
    }
    size_t dlen = strlen(dir);
    const char *p = list;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = (colon != NULL) ? (size_t)(colon - p) : strlen(p);
        if (len == dlen && memcmp(p, dir, dlen) == 0) {
            return true;
        }
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    return false;
}

static char *prepend_xdg_data_dir(const char *existing, const char *dir)
{
    const char *base = (existing != NULL && existing[0] != '\0')
                           ? existing
                           : "/usr/local/share:/usr/share";
    if (colon_list_contains(base, dir)) {
        return strdup(base);
    }
    size_t dlen = strlen(dir);
    size_t blen = strlen(base);
    char *out = malloc(dlen + 1u + blen + 1u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    out[dlen] = ':';
    memcpy(out + dlen + 1u, base, blen + 1u);
    return out;
}

static bool is_readable_regular_file(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    return access(path, R_OK) == 0;
}

static char *join_path(const char *dir, const char *rel)
{
    size_t dlen = strlen(dir);
    size_t rlen = strlen(rel);
    bool need_slash = (dlen > 0 && dir[dlen - 1] != '/');
    size_t total = dlen + (need_slash ? 1u : 0u) + rlen + 1u;
    char *out = malloc(total);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    size_t pos = dlen;
    if (need_slash) {
        out[pos++] = '/';
    }
    memcpy(out + pos, rel, rlen + 1u);
    return out;
}

static char *make_env_entry(const char *key, const char *val)
{
    size_t klen = strlen(key);
    size_t vlen = strlen(val);
    char *out = malloc(klen + 1u + vlen + 1u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, key, klen);
    out[klen] = '=';
    memcpy(out + klen + 1u, val, vlen + 1u);
    return out;
}

/* Clone environ, preserving locale and all other vars, overriding TERM and
 * COLORTERM. When zsh_zdotdir is non-NULL, also overrides ZDOTDIR and saves
 * the prior ZDOTDIR (if orig_zdotdir is non-NULL) in TERMINAL_ORIG_ZDOTDIR.
 * When fish_xdg_data_dir is non-NULL, prepends it to XDG_DATA_DIRS (defaulting
 * unset/empty XDG_DATA_DIRS to /usr/local/share:/usr/share per XDG spec).
 * When cli_toolkit is true, sets TERMINAL_CLI_TOOLKIT=1; otherwise strips any
 * inherited TERMINAL_CLI_TOOLKIT.
 * Returns NULL on allocation failure. */
static char **build_envp(const char *zsh_zdotdir,
                         const char *orig_zdotdir,
                         const char *fish_xdg_data_dir,
                         const char *orig_xdg_data_dirs,
                         bool cli_toolkit)
{
    size_t count = 0;
    if (environ != NULL) {
        while (environ[count] != NULL) {
            count++;
        }
    }

    /* Extra slots: TERM, COLORTERM, ZDOTDIR, TERMINAL_ORIG_ZDOTDIR,
     * XDG_DATA_DIRS, TERMINAL_CLI_TOOLKIT, NULL. */
    char **envp = calloc(count + 7, sizeof(char *));
    if (envp == NULL) {
        return NULL;
    }

    size_t out = 0;
    bool saw_term = false;
    bool saw_colorterm = false;

    for (size_t i = 0; i < count; i++) {
        const char *e = environ[i];
        if (has_env_key(e, "TERM", 4)) {
            if (saw_term) {
                continue;
            }
            envp[out] = strdup("TERM=xterm-256color");
            saw_term = true;
        } else if (has_env_key(e, "COLORTERM", 9)) {
            if (saw_colorterm) {
                continue;
            }
            envp[out] = strdup("COLORTERM=truecolor");
            saw_colorterm = true;
        } else if (has_env_key(e, "TERMINAL_CLI_TOOLKIT", 20)) {
            continue;
        } else if (zsh_zdotdir != NULL &&
                   (has_env_key(e, "ZDOTDIR", 7) ||
                    has_env_key(e, "TERMINAL_ORIG_ZDOTDIR", 21))) {
            continue;
        } else if (fish_xdg_data_dir != NULL &&
                   has_env_key(e, "XDG_DATA_DIRS", 13)) {
            continue;
        } else {
            envp[out] = strdup(e);
        }
        if (envp[out] == NULL) {
            free_str_array(envp);
            return NULL;
        }
        out++;
    }

    if (!saw_term) {
        envp[out] = strdup("TERM=xterm-256color");
        if (envp[out] == NULL) {
            free_str_array(envp);
            return NULL;
        }
        out++;
    }
    if (!saw_colorterm) {
        envp[out] = strdup("COLORTERM=truecolor");
        if (envp[out] == NULL) {
            free_str_array(envp);
            return NULL;
        }
        out++;
    }

    if (zsh_zdotdir != NULL) {
        if (orig_zdotdir != NULL) {
            envp[out] = make_env_entry("TERMINAL_ORIG_ZDOTDIR", orig_zdotdir);
            if (envp[out] == NULL) {
                free_str_array(envp);
                return NULL;
            }
            out++;
        }
        envp[out] = make_env_entry("ZDOTDIR", zsh_zdotdir);
        if (envp[out] == NULL) {
            free_str_array(envp);
            return NULL;
        }
        out++;
    }

    if (fish_xdg_data_dir != NULL) {
        char *merged = prepend_xdg_data_dir(orig_xdg_data_dirs, fish_xdg_data_dir);
        if (merged == NULL) {
            free_str_array(envp);
            return NULL;
        }
        envp[out] = make_env_entry("XDG_DATA_DIRS", merged);
        free(merged);
        if (envp[out] == NULL) {
            free_str_array(envp);
            return NULL;
        }
        out++;
    }

    if (cli_toolkit) {
        envp[out] = strdup("TERMINAL_CLI_TOOLKIT=1");
        if (envp[out] == NULL) {
            free_str_array(envp);
            return NULL;
        }
        out++;
    }

    envp[out] = NULL;
    return envp;
}

static int read_err_pipe(int fd, int *child_err)
{
    char *dst = (char *)child_err;
    size_t got = 0;

    while (got < sizeof(*child_err)) {
        ssize_t n = read(fd, dst + got, sizeof(*child_err) - got);
        if (n > 0) {
            got += (size_t)n;
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }

    if (got == 0) {
        return 0; /* EOF: execve succeeded */
    }
    if (got == sizeof(*child_err)) {
        return 1; /* child reported errno */
    }
    /* Truncated write from child indicates unexpected failure. */
    *child_err = EIO;
    return 1;
}

static int64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void sleep_ms(int ms)
{
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &req) < 0 && errno == EINTR) {
    }
}

static TerminalPty *pty_spawn_internal(int cols,
                                       int rows,
                                       const char *shell_path,
                                       bool fallback_to_env_shell,
                                       const char *working_dir,
                                       bool shell_integration,
                                       const char *integration_dir,
                                       const char *const *exec_argv,
                                       bool cli_toolkit,
                                       int *out_errno)
{
    bool has_exec_argv = (exec_argv != NULL && exec_argv[0] != NULL &&
                          exec_argv[0][0] != '\0');

    const char *exec_path = "/bin/bash";
    if (has_exec_argv) {
        exec_path = exec_argv[0];
    } else if (shell_path != NULL && shell_path[0] != '\0') {
        exec_path = shell_path;
    } else if (fallback_to_env_shell) {
        const char *env_shell = getenv("SHELL");
        if (env_shell != NULL && env_shell[0] != '\0' &&
            access(env_shell, X_OK) == 0) {
            exec_path = env_shell;
        }
    }

    const char *home_dir = getenv("HOME");
    const char *orig_zdotdir = getenv("ZDOTDIR");
    const char *orig_xdg_data_dirs = getenv("XDG_DATA_DIRS");

    int master_fd = -1;
    int slave_setup_fd = -1;
    int err_pipe[2] = {-1, -1};
    char **envp = NULL;
    char **custom_argv = NULL;
    char *resolved_int_dir = NULL;
    char *bash_rcfile = NULL;
    char *zsh_zdotdir = NULL;
    char *zsh_zshrc = NULL;
    char *fish_xdg_data_dir = NULL;
    char *fish_rc = NULL;
    TerminalPty *pty = NULL;
    int saved_errno = 0;

    if (has_exec_argv) {
        size_t argc_count = 0;
        while (exec_argv[argc_count] != NULL) {
            argc_count++;
        }
        custom_argv = calloc(argc_count + 1u, sizeof(char *));
        if (custom_argv == NULL) {
            saved_errno = ENOMEM;
            goto fail;
        }
        for (size_t i = 0; i < argc_count; i++) {
            custom_argv[i] = strdup(exec_argv[i]);
            if (custom_argv[i] == NULL) {
                saved_errno = ENOMEM;
                goto fail;
            }
        }
        custom_argv[argc_count] = NULL;
    } else if (shell_integration && integration_dir != NULL && integration_dir[0] != '\0') {
        /* Prepare shell integration paths/env strictly in parent BEFORE fork(). */
        const char *shell_base = path_basename(exec_path);
        resolved_int_dir = realpath(integration_dir, NULL);
        if (resolved_int_dir != NULL) {
            if (strcmp(shell_base, "bash") == 0) {
                char *candidate = join_path(resolved_int_dir, "bash-init.sh");
                if (candidate != NULL && is_readable_regular_file(candidate)) {
                    bash_rcfile = candidate;
                } else {
                    free(candidate);
                }
            } else if (strcmp(shell_base, "zsh") == 0) {
                char *cand_dir = join_path(resolved_int_dir, "zsh");
                char *cand_rc = (cand_dir != NULL)
                                    ? join_path(cand_dir, ".zshrc")
                                    : NULL;
                if (cand_dir != NULL && cand_rc != NULL &&
                    is_readable_regular_file(cand_rc)) {
                    zsh_zdotdir = cand_dir;
                    zsh_zshrc = cand_rc;
                } else {
                    free(cand_dir);
                    free(cand_rc);
                }
            } else if (strcmp(shell_base, "fish") == 0) {
                char *cand_dir = join_path(resolved_int_dir, "fish");
                char *cand_rc =
                    (cand_dir != NULL)
                        ? join_path(cand_dir,
                                    "vendor_conf.d/terminal-shell-integration.fish")
                        : NULL;
                if (cand_dir != NULL && cand_rc != NULL &&
                    is_readable_regular_file(cand_rc)) {
                    fish_xdg_data_dir = cand_dir;
                    fish_rc = cand_rc;
                } else {
                    free(cand_dir);
                    free(cand_rc);
                }
            }
        }
    }

    master_fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master_fd < 0) {
        saved_errno = errno;
        goto fail;
    }

    if (grantpt(master_fd) != 0 || unlockpt(master_fd) != 0) {
        saved_errno = errno;
        goto fail;
    }

    char slave_name[128];
    if (ptsname_r(master_fd, slave_name, sizeof(slave_name)) != 0) {
        saved_errno = errno;
        goto fail;
    }

    int flags = fcntl(master_fd, F_GETFL, 0);
    if (flags < 0 || fcntl(master_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        saved_errno = errno;
        goto fail;
    }

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = clamp_dim(cols, 80);
    ws.ws_row = clamp_dim(rows, 24);
    if (ioctl(master_fd, TIOCSWINSZ, &ws) < 0) {
        saved_errno = errno;
        goto fail;
    }

    /* Open slave briefly in parent to enable IUTF8 before fork; keep it open
     * until after fork returns so the slave refcount never drops to 0. */
    slave_setup_fd = open(slave_name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (slave_setup_fd >= 0) {
        struct termios tio;
        if (tcgetattr(slave_setup_fd, &tio) == 0) {
            tio.c_iflag |= IUTF8;
            (void)tcsetattr(slave_setup_fd, TCSANOW, &tio);
        }
    }

    envp = build_envp(zsh_zdotdir, orig_zdotdir,
                      fish_xdg_data_dir, orig_xdg_data_dirs, cli_toolkit);
    if (envp == NULL) {
        saved_errno = errno ? errno : ENOMEM;
        goto fail;
    }

    if (pipe2(err_pipe, O_CLOEXEC) != 0) {
        saved_errno = errno;
        goto fail;
    }

    pty = calloc(1, sizeof(*pty));
    if (pty == NULL) {
        saved_errno = ENOMEM;
        goto fail;
    }

    const char *argv0 = path_basename(exec_path);
    char *const bash_argv[] = {(char *)argv0, (char *)"--rcfile", bash_rcfile, NULL};
    char *const plain_argv[] = {(char *)argv0, NULL};
    char *const *argv = (custom_argv != NULL)
                            ? (char *const *)custom_argv
                            : ((bash_rcfile != NULL) ? bash_argv : plain_argv);

    pid_t pid = fork();
    if (pid < 0) {
        saved_errno = errno;
        goto fail;
    }

    if (pid == 0) {
        /* Child: strictly async-signal-safe path; does not return. */
        terminal_child_exec(slave_name, exec_path, argv, envp, working_dir,
                            home_dir, err_pipe[1]);
    }

    /* Parent */
    (void)close(err_pipe[1]);
    err_pipe[1] = -1;
    if (slave_setup_fd >= 0) {
        (void)close(slave_setup_fd);
        slave_setup_fd = -1;
    }

    int child_err = 0;
    int pipe_rc = read_err_pipe(err_pipe[0], &child_err);
    int read_err = errno;
    (void)close(err_pipe[0]);
    err_pipe[0] = -1;

    free_str_array(envp);
    envp = NULL;
    free_str_array(custom_argv);
    custom_argv = NULL;
    free(resolved_int_dir);
    resolved_int_dir = NULL;
    free(bash_rcfile);
    bash_rcfile = NULL;
    free(zsh_zdotdir);
    zsh_zdotdir = NULL;
    free(zsh_zshrc);
    zsh_zshrc = NULL;
    free(fish_xdg_data_dir);
    fish_xdg_data_dir = NULL;
    free(fish_rc);
    fish_rc = NULL;

    if (pipe_rc < 0) {
        saved_errno = read_err;
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
        goto fail;
    }
    if (pipe_rc > 0) {
        saved_errno = child_err;
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
        goto fail;
    }

    pty->master_fd = master_fd;
    pty->child_pid = pid;
    pty->exited = false;
    pty->exit_status = 0;
    return pty;

fail:
    if (err_pipe[0] >= 0) {
        (void)close(err_pipe[0]);
    }
    if (err_pipe[1] >= 0) {
        (void)close(err_pipe[1]);
    }
    if (slave_setup_fd >= 0) {
        (void)close(slave_setup_fd);
    }
    if (master_fd >= 0) {
        (void)close(master_fd);
    }
    free_str_array(envp);
    free_str_array(custom_argv);
    free(resolved_int_dir);
    free(bash_rcfile);
    free(zsh_zdotdir);
    free(zsh_zshrc);
    free(fish_xdg_data_dir);
    free(fish_rc);
    free(pty);
    if (out_errno != NULL) {
        *out_errno = saved_errno;
    }
    errno = saved_errno;
    return NULL;
}

TerminalPty *pty_spawn(int cols, int rows, const char *shell_path, int *out_errno)
{
    return pty_spawn_internal(cols, rows, shell_path, false, NULL, false, NULL,
                              NULL, false, out_errno);
}

TerminalPty *pty_spawn_ex(const TerminalPtySpawnOpts *opts, int *out_errno)
{
    if (opts == NULL) {
        if (out_errno != NULL) {
            *out_errno = EINVAL;
        }
        errno = EINVAL;
        return NULL;
    }
    return pty_spawn_internal(opts->cols, opts->rows, opts->shell_path, true,
                              opts->working_dir, opts->shell_integration,
                              opts->integration_dir, opts->exec_argv,
                              opts->cli_toolkit, out_errno);
}

bool pty_child_cwd(const TerminalPty *pty, char *out_buf, size_t out_cap)
{
    if (pty == NULL || out_buf == NULL || out_cap == 0) {
        return false;
    }
    out_buf[0] = '\0';
    if (pty->exited || pty->child_pid <= 0) {
        return false;
    }

    pid_t pids[2];
    int npids = 0;
    if (pty->master_fd >= 0) {
        pid_t fg = tcgetpgrp(pty->master_fd);
        if (fg > 0) {
            pids[npids++] = fg;
        }
    }
    if (npids == 0 || pids[0] != pty->child_pid) {
        pids[npids++] = pty->child_pid;
    }

    for (int i = 0; i < npids; i++) {
        char proc_path[64];
        int pn = snprintf(proc_path, sizeof(proc_path), "/proc/%ld/cwd",
                          (long)pids[i]);
        if (pn <= 0 || (size_t)pn >= sizeof(proc_path)) {
            continue;
        }
        ssize_t n = readlink(proc_path, out_buf, out_cap);
        if (n > 0 && (size_t)n < out_cap) {
            out_buf[n] = '\0';
            if (out_buf[0] == '/') {
                return true;
            }
            out_buf[0] = '\0';
        } else if (n > 0 && (size_t)n == out_cap) {
            out_buf[0] = '\0';
            return false;
        }
    }

    out_buf[0] = '\0';
    return false;
}

int pty_resize_px(TerminalPty *pty, int cols, int rows, int px_w, int px_h)
{
    if (pty == NULL || pty->master_fd < 0) {
        errno = EBADF;
        return -1;
    }

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = clamp_dim(cols, 80);
    ws.ws_row = clamp_dim(rows, 24);
    ws.ws_xpixel = clamp_px(px_w);
    ws.ws_ypixel = clamp_px(px_h);
    return ioctl(pty->master_fd, TIOCSWINSZ, &ws);
}

int pty_resize(TerminalPty *pty, int cols, int rows)
{
    return pty_resize_px(pty, cols, rows, 0, 0);
}

int pty_master_fd(const TerminalPty *pty)
{
    if (pty == NULL) {
        return -1;
    }
    return pty->master_fd;
}

pid_t pty_child_pid(const TerminalPty *pty)
{
    if (pty == NULL) {
        return -1;
    }
    return pty->child_pid;
}

bool pty_is_exited(TerminalPty *pty)
{
    if (pty == NULL) {
        return true;
    }
    if (pty->exited) {
        return true;
    }

    int status = 0;
    pid_t r;
    do {
        r = waitpid(pty->child_pid, &status, WNOHANG);
    } while (r < 0 && errno == EINTR);

    if (r == pty->child_pid) {
        pty->exited = true;
        pty->exit_status = status;
        return true;
    }
    if (r < 0 && errno == ECHILD) {
        pty->exited = true;
        pty->exit_status = -1;
        return true;
    }
    return false;
}

int pty_close_and_reap(TerminalPty *pty, int timeout_ms)
{
    if (pty == NULL) {
        return -1;
    }

    if (pty->master_fd >= 0) {
        (void)close(pty->master_fd);
        pty->master_fd = -1;
    }

    int status = -1;
    if (pty->exited) {
        status = pty->exit_status;
        free(pty);
        return status;
    }

    if (timeout_ms < 0) {
        timeout_ms = 1000;
    }

    pid_t pid = pty->child_pid;

    /* Check without reaping (WNOWAIT) so the zombie pins the PGID until we
     * finish signaling the process group. */
    siginfo_t si;
    memset(&si, 0, sizeof(si));
    int wid;
    do {
        wid = waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT);
    } while (wid < 0 && errno == EINTR);

    bool leader_dead = (wid == 0 && si.si_pid == pid);
    if (!leader_dead) {
        (void)kill(-pid, SIGHUP);
        int64_t deadline = monotonic_ms() + timeout_ms;
        while (!leader_dead) {
            memset(&si, 0, sizeof(si));
            do {
                wid = waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT);
            } while (wid < 0 && errno == EINTR);

            if (wid == 0 && si.si_pid == pid) {
                leader_dead = true;
                break;
            }
            if (wid < 0 && errno == ECHILD) {
                leader_dead = true;
                break;
            }
            if (monotonic_ms() >= deadline) {
                break;
            }
            sleep_ms(5);
        }
    }

    /* Guarantee neither the leader nor any remaining process in its group
     * survives as an orphan. The leader is still unreaped here, so its PID
     * and PGID cannot have been reused. */
    if (!leader_dead) {
        (void)kill(-pid, SIGKILL);
    } else if (kill(-pid, 0) == 0) {
        (void)kill(-pid, SIGHUP);
        sleep_ms(10);
        if (kill(-pid, 0) == 0) {
            (void)kill(-pid, SIGKILL);
        }
    }

    pid_t r;
    do {
        r = waitpid(pid, &status, 0);
    } while (r < 0 && errno == EINTR);

    if (r < 0) {
        status = -1;
    }

    pty->exited = true;
    pty->exit_status = status;
    free(pty);
    return status;
}
