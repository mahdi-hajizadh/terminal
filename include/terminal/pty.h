#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Recommended per-slice drain size for the UI thread (64 KiB). */
#define TERMINAL_IO_DRAIN_MAX (64u * 1024u)

/* Default bounded ring buffer capacities (256 KiB each). */
#define TERMINAL_IO_INBOUND_CAP  (256u * 1024u)
#define TERMINAL_IO_OUTBOUND_CAP (256u * 1024u)

typedef struct TerminalPty TerminalPty;
typedef struct TerminalIoThread TerminalIoThread;

/* Invoked on the I/O thread when inbound transitions from idle -> pending
 * (data available or EOF reached). Implementations must be thread-safe and
 * non-blocking (e.g. SDL_PushEvent). */
typedef void (*TerminalWakeUiFn)(void *user);

typedef struct {
    int cols;
    int rows;
    const char *shell_path;
    const char *working_dir;
    bool shell_integration;
    const char *integration_dir;
    const char *const *exec_argv;
    bool cli_toolkit;
} TerminalPtySpawnOpts;

/* --------------------------------------------------------------------------
 * PTY & child process lifecycle
 * -------------------------------------------------------------------------- */

/* Spawn an interactive shell attached to a new PTY with initial dimensions
 * (cols x rows). MUST be called before SDL_Init / starting worker threads so
 * the process is single-threaded and no GUI/GPU descriptors exist yet.
 *
 * shell_path: path to executable (e.g. "/bin/bash"), or NULL for "/bin/bash".
 * out_errno:  optional; receives errno on failure (including execve failures
 *             reported via the close-on-exec error pipe).
 *
 * Returns a live TerminalPty handle on success, or NULL on failure. */
TerminalPty *pty_spawn(int cols, int rows, const char *shell_path, int *out_errno);

/* Extended spawn with working directory inheritance, optional direct command
 * execution, and optional zero-config shell integration (Bash/Zsh/Fish).
 *
 * If opts->exec_argv is non-NULL and opts->exec_argv[0] is non-empty, executes
 * opts->exec_argv directly (with PATH lookup when exec_argv[0] has no '/')
 * without invoking an intermediate shell or shell-integration rcfile.
 *
 * Otherwise, if opts->shell_path is NULL/empty, uses $SHELL when executable,
 * else "/bin/bash".
 * If opts->working_dir is non-empty and chdir() succeeds, starts there;
 * otherwise falls back to $HOME, else keeps current working directory.
 * If opts->shell_integration is true and opts->exec_argv is NULL and
 * opts->integration_dir exists:
 *   - bash: invokes `bash --rcfile <integration_dir>/bash-init.sh` if present.
 *   - zsh:  sets ZDOTDIR=<integration_dir>/zsh (saving prior ZDOTDIR in
 *           TERMINAL_ORIG_ZDOTDIR) if <integration_dir>/zsh/.zshrc is present.
 *   - fish: prepends <integration_dir>/fish to XDG_DATA_DIRS (defaulting the
 *           existing value to /usr/local/share:/usr/share when unset) if
 *           <integration_dir>/fish/vendor_conf.d/terminal-shell-integration.fish
 *           is present.
 *
 * out_errno: optional; receives errno on failure.
 * Returns a live TerminalPty handle on success, or NULL on failure. */
TerminalPty *pty_spawn_ex(const TerminalPtySpawnOpts *opts, int *out_errno);

/* Read the current working directory of the PTY's foreground process group
 * leader (falling back to the child shell PID) via /proc/<pid>/cwd readlink.
 * Useful when OSC 7 has not been emitted yet.
 * Returns true and writes a NUL-terminated path into out_buf on success. */
bool pty_child_cwd(const TerminalPty *pty, char *out_buf, size_t out_cap);

/* Send TIOCSWINSZ to the PTY master so the kernel updates window size
 * (cells and optional pixel dimensions, clamped to 0..65535) and delivers
 * SIGWINCH to the foreground process group.
 * Returns 0 on success, -1 on failure (with errno set). */
int pty_resize_px(TerminalPty *pty, int cols, int rows, int px_w, int px_h);

/* Backwards-compatible wrapper calling pty_resize_px(pty, cols, rows, 0, 0). */
int pty_resize(TerminalPty *pty, int cols, int rows);

/* Return the non-blocking PTY master file descriptor, or -1 if closed/NULL. */
int pty_master_fd(const TerminalPty *pty);

/* Return the child process ID (also its process group ID), or -1 if NULL. */
pid_t pty_child_pid(const TerminalPty *pty);

/* Non-blocking check whether the child has already exited (caches wait status
 * so subsequent calls and pty_close_and_reap never wait on a reused PID). */
bool pty_is_exited(TerminalPty *pty);

/* Close the master fd, send SIGHUP to the child's process group (-child_pid)
 * if still alive, wait up to timeout_ms (polling waitpid(WNOHANG)), escalate
 * to SIGKILL on -child_pid if still alive, reap the child, and free pty.
 *
 * Must be called AFTER io_thread_stop_and_join() if an I/O thread is using
 * this PTY's master fd.
 *
 * Returns the raw waitpid status on success, or -1 if pty is NULL or reaping
 * failed. Safe to pass NULL. */
int pty_close_and_reap(TerminalPty *pty, int timeout_ms);

/* --------------------------------------------------------------------------
 * PTY I/O thread & bounded ring buffers
 * -------------------------------------------------------------------------- */

/* Start the background poll()+eventfd() I/O thread for master_fd.
 * Does NOT take ownership of master_fd; the caller must call
 * io_thread_stop_and_join() before closing master_fd via pty_close_and_reap().
 *
 * wake_ui_cb may be NULL (useful for headless tests that poll via drain).
 * Returns handle on success, or NULL on failure. */
TerminalIoThread *io_thread_start(int master_fd,
                                  TerminalWakeUiFn wake_ui_cb,
                                  void *wake_ui_user);

/* Drain up to max_len bytes from the inbound ring buffer into buf without
 * holding any lock after returning (never hold locks during terminal_feed).
 *
 * more_available: optional; set true if unread bytes remain in inbound after
 *                 this drain (event_pending remains true so the caller keeps
 *                 draining in slices).
 * eof_reached:    optional; set true once the master reached EOF (EIO/HUP/0)
 *                 AND all buffered inbound bytes have been drained.
 *
 * If inbound transitioned from full to non-full, wakes the I/O thread so it
 * resumes polling POLLIN on the master fd.
 * Returns the number of bytes copied into buf. */
size_t io_thread_drain_inbound(TerminalIoThread *io,
                               uint8_t *buf,
                               size_t max_len,
                               bool *more_available,
                               bool *eof_reached);

/* Enqueue bytes into the bounded outbound ring buffer without blocking.
 *
 * If drop_if_full is false: accepts as many bytes as currently fit (partial
 *   write allowed) and returns the count accepted (0 if completely full).
 * If drop_if_full is true (intended for automatic engine replies like DSR/DA):
 *   enforces rate limiting and all-or-nothing drop if len does not fit;
 *   returns len when accepted, or 0 when dropped.
 *
 * Wakes the I/O thread via eventfd when bytes are accepted. */
size_t io_thread_write_outbound(TerminalIoThread *io,
                                const uint8_t *data,
                                size_t len,
                                bool drop_if_full);

/* Signal the I/O thread to stop via eventfd, join it, release internal
 * buffers/mutexes/eventfd, and free io. Safe to pass NULL. */
void io_thread_stop_and_join(TerminalIoThread *io);

#ifdef __cplusplus
}
#endif
