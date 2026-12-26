#include "terminal/pty.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static volatile sig_atomic_t g_winch = 0;
static struct termios g_orig_tio;
static bool g_raw_active = false;

static void on_winch(int sig)
{
    (void)sig;
    g_winch = 1;
}

static void restore_host_tty(void)
{
    if (g_raw_active) {
        (void)tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_tio);
        g_raw_active = false;
    }
}

static void query_host_size(int *cols, int *rows)
{
    struct winsize ws;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = (int)ws.ws_col;
        *rows = (int)ws.ws_row;
    } else {
        *cols = 80;
        *rows = 24;
    }
}

static bool write_all_blocking(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);

    int cols = 80;
    int rows = 24;
    query_host_size(&cols, &rows);

    struct sigaction sa;
    sa.sa_handler = on_winch;
    sa.sa_flags = 0;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGWINCH, &sa, NULL);

    if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &g_orig_tio) == 0) {
        struct termios raw = g_orig_tio;
        cfmakeraw(&raw);
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
            g_raw_active = true;
            atexit(restore_host_tty);
        }
    }

    int err = 0;
    TerminalPty *pty = pty_spawn(cols, rows, NULL, &err);
    if (pty == NULL) {
        restore_host_tty();
        errno = err;
        perror("pty_spawn");
        return 1;
    }

    int master_fd = pty_master_fd(pty);
    uint8_t buf[16384];
    bool running = true;

    while (running) {
        if (g_winch) {
            g_winch = 0;
            query_host_size(&cols, &rows);
            (void)pty_resize(pty, cols, rows);
        }

        struct pollfd fds[2];
        fds[0].fd = STDIN_FILENO;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = master_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int pr = poll(fds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (fds[0].revents & POLLIN) {
            ssize_t r = read(STDIN_FILENO, buf, sizeof(buf));
            if (r > 0) {
                size_t off = 0;
                while (off < (size_t)r) {
                    ssize_t w = write(master_fd, buf + off, (size_t)r - off);
                    if (w > 0) {
                        off += (size_t)w;
                    } else if (w < 0 && errno == EINTR) {
                        continue;
                    } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        struct pollfd pw = {master_fd, POLLOUT, 0};
                        (void)poll(&pw, 1, 50);
                    } else {
                        running = false;
                        break;
                    }
                }
            } else if (r == 0) {
                running = false;
            }
        }

        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t r;
            do {
                r = read(master_fd, buf, sizeof(buf));
            } while (r < 0 && errno == EINTR);

            if (r > 0) {
                if (!write_all_blocking(STDOUT_FILENO, buf, (size_t)r)) {
                    running = false;
                }
            } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                running = false;
            }
        }
    }

    int status = pty_close_and_reap(pty, 500);
    restore_host_tty();
    if (status >= 0 && WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return 0;
}
