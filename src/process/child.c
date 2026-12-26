#include <errno.h>
#include <fcntl.h>
#include <linux/close_range.h>
#include <signal.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* Strictly async-signal-safe helper executed in the forked child before
 * execve(). Never calls malloc, stdio, getenv, or any non-async-signal-safe
 * library routine. Does not return. */

static void write_errno_and_exit(int err_fd, int err)
{
    const char *p = (const char *)&err;
    size_t remaining = sizeof(err);
    while (remaining > 0) {
        ssize_t n = write(err_fd, p, remaining);
        if (n > 0) {
            p += (size_t)n;
            remaining -= (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    _exit(127);
}

static void reset_signals_and_mask(void)
{
    struct sigaction sa;
    sa.sa_handler = SIG_DFL;
    sa.sa_flags = 0;
    sigemptyset(&sa.sa_mask);

    for (int sig = 1; sig < NSIG; sig++) {
        if (sig == SIGKILL || sig == SIGSTOP) {
            continue;
        }
        (void)sigaction(sig, &sa, NULL);
    }
    /* Explicitly guarantee SIGPIPE is reset to SIG_DFL (SIG_IGN survives exec). */
    (void)sigaction(SIGPIPE, &sa, NULL);

    sigset_t empty;
    sigemptyset(&empty);
    (void)sigprocmask(SIG_SETMASK, &empty, NULL);
}

static int has_prefix_eq(const char *entry, const char *key, size_t key_len)
{
    for (size_t i = 0; i < key_len; i++) {
        if (entry[i] != key[i]) {
            return 0;
        }
    }
    return entry[key_len] == '=';
}

static size_t cstr_len(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int has_slash(const char *s)
{
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (s[i] == '/') {
            return 1;
        }
    }
    return 0;
}

static const char *find_env_value(char *const envp[], const char *key, size_t key_len)
{
    if (envp == NULL) {
        return NULL;
    }
    for (size_t i = 0; envp[i] != NULL; i++) {
        if (has_prefix_eq(envp[i], key, key_len)) {
            return envp[i] + key_len + 1;
        }
    }
    return NULL;
}

/* Async-signal-safe PATH lookup matching execvp semantics while passing the
 * explicit envp array (preserving TERM, COLORTERM, TERM_PROGRAM, etc.). */
static int execvpe_safe(const char *exec_path,
                        char *const argv[],
                        char *const envp[])
{
    if (exec_path == NULL || exec_path[0] == '\0') {
        return ENOENT;
    }

    if (has_slash(exec_path)) {
        execve(exec_path, argv, envp);
        return errno;
    }

    const char *path_val = find_env_value(envp, "PATH", 4);
    if (path_val == NULL || path_val[0] == '\0') {
        path_val = "/bin:/usr/bin";
    }

    size_t cmd_len = cstr_len(exec_path);
    int saw_eacces = 0;
    int saw_enametoolong = 0;
    char candidate[4096];

    const char *p = path_val;
    for (;;) {
        const char *colon = p;
        while (*colon != '\0' && *colon != ':') {
            colon++;
        }

        const char *dir = p;
        size_t dir_len = (size_t)(colon - p);
        if (dir_len == 0) {
            dir = ".";
            dir_len = 1;
        }

        int need_slash = (dir[dir_len - 1] != '/');
        size_t total = dir_len + (size_t)need_slash + cmd_len + 1u;
        if (total > sizeof(candidate)) {
            saw_enametoolong = 1;
        } else {
            size_t pos = 0;
            for (size_t i = 0; i < dir_len; i++) {
                candidate[pos++] = dir[i];
            }
            if (need_slash) {
                candidate[pos++] = '/';
            }
            for (size_t i = 0; i < cmd_len; i++) {
                candidate[pos++] = exec_path[i];
            }
            candidate[pos] = '\0';

            execve(candidate, argv, envp);
            int err = errno;
            if (err == EACCES) {
                saw_eacces = 1;
            } else if (err != ENOENT && err != ENOTDIR && err != ESTALE) {
                return err;
            }
        }

        if (*colon == '\0') {
            break;
        }
        p = colon + 1;
    }

    if (saw_eacces) {
        return EACCES;
    }
    if (saw_enametoolong) {
        return ENAMETOOLONG;
    }
    return ENOENT;
}

void terminal_child_exec(const char *slave_name,
                         const char *exec_path,
                         char *const argv[],
                         char *const envp[],
                         const char *working_dir,
                         const char *home_dir,
                         int err_fd)
{
    /* Ensure err_fd is >= 3 so dup2 onto 0/1/2 cannot overwrite it. */
    if (err_fd >= 0 && err_fd <= 2) {
        int moved = fcntl(err_fd, F_DUPFD_CLOEXEC, 3);
        if (moved < 0) {
            write_errno_and_exit(err_fd, errno);
        }
        err_fd = moved;
    }

    if (setsid() < 0) {
        write_errno_and_exit(err_fd, errno);
    }

    int slave_fd = open(slave_name, O_RDWR);
    if (slave_fd < 0) {
        write_errno_and_exit(err_fd, errno);
    }

    if (ioctl(slave_fd, TIOCSCTTY, 0) < 0) {
        write_errno_and_exit(err_fd, errno);
    }

    for (int target = 0; target <= 2; target++) {
        if (slave_fd == target) {
            continue;
        }
        int r;
        do {
            r = dup2(slave_fd, target);
        } while (r < 0 && errno == EINTR);
        if (r < 0) {
            write_errno_and_exit(err_fd, errno);
        }
    }

    if (slave_fd > 2) {
        (void)close(slave_fd);
    }

    /* Mark all descriptors >= 3 close-on-exec so no parent FDs leak into
     * the shell while keeping the O_CLOEXEC error pipe alive until execve. */
    if (close_range(3, ~0U, CLOSE_RANGE_CLOEXEC) != 0 && errno != ENOSYS) {
        write_errno_and_exit(err_fd, errno);
    }

    reset_signals_and_mask();

    int chdir_ok = 0;
    if (working_dir != NULL && working_dir[0] != '\0') {
        if (chdir(working_dir) == 0) {
            chdir_ok = 1;
        }
    }
    if (!chdir_ok && home_dir != NULL && home_dir[0] != '\0') {
        /* If chdir(HOME) fails, stay in current working directory. */
        if (chdir(home_dir) != 0) {
            /* keep cwd */
        }
    }

    /* Inject TERM_PROGRAM and TERM_PROGRAM_VERSION using a stack-allocated
     * pointer array (strictly async-signal-safe, zero heap allocation). */
    static char term_program_entry[] = "TERM_PROGRAM=terminal";
    static char term_program_ver_entry[] = "TERM_PROGRAM_VERSION=0.8.0";
    char *merged_env[2048];
    size_t out = 0;
    int overflow = 0;

    if (envp != NULL) {
        for (size_t i = 0; envp[i] != NULL; i++) {
            if (has_prefix_eq(envp[i], "TERM_PROGRAM", 12) ||
                has_prefix_eq(envp[i], "TERM_PROGRAM_VERSION", 20)) {
                continue;
            }
            if (out >= (sizeof(merged_env) / sizeof(merged_env[0])) - 3) {
                overflow = 1;
                break;
            }
            merged_env[out++] = envp[i];
        }
    }

    char *const *exec_envp = envp;
    if (!overflow) {
        merged_env[out++] = term_program_entry;
        merged_env[out++] = term_program_ver_entry;
        merged_env[out] = NULL;
        exec_envp = merged_env;
    }

    int err = execvpe_safe(exec_path, argv, exec_envp);
    write_errno_and_exit(err_fd, err);
}
