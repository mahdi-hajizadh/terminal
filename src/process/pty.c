#include "terminal/pty.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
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

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return (slash != NULL && slash[1] != '\0') ? (slash + 1) : path;
}

static void free_envp(char **envp)
{
    if (envp == NULL) {
        return;
    }
    for (size_t i = 0; envp[i] != NULL; i++) {
        free(envp[i]);
    }
    free(envp);
}

static bool has_env_key(const char *entry, const char *key, size_t key_len)
{
    return strncmp(entry, key, key_len) == 0 && entry[key_len] == '=';
}

/* Clone environ, preserving locale and all other vars, overriding TERM and
 * COLORTERM. Returns NULL on allocation failure. */
static char **build_envp(void)
{
    size_t count = 0;
    if (environ != NULL) {
        while (environ[count] != NULL) {
            count++;
        }
    }

    char **envp = calloc(count + 3, sizeof(char *));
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
        } else {
            envp[out] = strdup(e);
        }
        if (envp[out] == NULL) {
            free_envp(envp);
            return NULL;
        }
        out++;
    }

    if (!saw_term) {
        envp[out] = strdup("TERM=xterm-256color");
        if (envp[out] == NULL) {
            free_envp(envp);
            return NULL;
        }
        out++;
    }
    if (!saw_colorterm) {
        envp[out] = strdup("COLORTERM=truecolor");
        if (envp[out] == NULL) {
            free_envp(envp);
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

TerminalPty *pty_spawn(int cols, int rows, const char *shell_path, int *out_errno)
{
    const char *exec_path = (shell_path != NULL && shell_path[0] != '\0')
                                ? shell_path
                                : "/bin/bash";
    const char *home_dir = getenv("HOME");

    int master_fd = -1;
    int slave_setup_fd = -1;
    int err_pipe[2] = {-1, -1};
    char **envp = NULL;
    TerminalPty *pty = NULL;
    int saved_errno = 0;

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

    envp = build_envp();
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

    const char *argv0 = (shell_path != NULL && shell_path[0] != '\0')
                            ? path_basename(exec_path)
                            : "bash";
    char *const argv[] = {(char *)argv0, NULL};

    pid_t pid = fork();
    if (pid < 0) {
        saved_errno = errno;
        goto fail;
    }

    if (pid == 0) {
        /* Child: strictly async-signal-safe path; does not return. */
        terminal_child_exec(slave_name, exec_path, argv, envp, home_dir,
                            err_pipe[1]);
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

    free_envp(envp);
    envp = NULL;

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
    free_envp(envp);
    free(pty);
    if (out_errno != NULL) {
        *out_errno = saved_errno;
    }
    errno = saved_errno;
    return NULL;
}

int pty_resize(TerminalPty *pty, int cols, int rows)
{
    if (pty == NULL || pty->master_fd < 0) {
        errno = EBADF;
        return -1;
    }

    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = clamp_dim(cols, 80);
    ws.ws_row = clamp_dim(rows, 24);
    return ioctl(pty->master_fd, TIOCSWINSZ, &ws);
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
