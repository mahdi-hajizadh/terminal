#pragma once

#include <stddef.h>
#include <stdint.h>

/* Raw Linux x86-64 syscall wrappers: return bytes transferred or -errno.
 * They do not set errno and do not retry on EINTR. */
long terminal_write(int fd, const void *buffer, size_t length);
long terminal_read(int fd, void *buffer, size_t length);

/* Returns count of leading printable ASCII bytes in [0x20, 0x7E]. */
size_t terminal_scan_ascii(const uint8_t *data, size_t length);
