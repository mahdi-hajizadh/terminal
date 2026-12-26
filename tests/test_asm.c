#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "terminal/asm.h"

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "failed at line %d\n", __LINE__); exit(1); } } while (0)

static size_t scan_reference(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n && p[i] >= 0x20 && p[i] <= 0x7E)
        i++;
    return i;
}

int main(void)
{
    int fd[2];
    char out[4] = {0};

    CHECK(pipe(fd) == 0);
    CHECK(terminal_write(fd[1], "abc", 3) == 3);
    CHECK(terminal_read(fd[0], out, 3) == 3);
    CHECK(memcmp(out, "abc", 3) == 0);
    CHECK(terminal_write(-1, "x", 1) == -EBADF);
    CHECK(close(fd[0]) == 0);
    CHECK(close(fd[1]) == 0);

    /* Edge cases: NULL/empty, boundaries, multi-hit in one vector, unaligned */
    CHECK(terminal_scan_ascii(NULL, 0) == 0);

    const uint8_t edges[] = {0x00, 0x1F, 0x20, 0x7E, 0x7F, 0x80, 0xFF};
    uint8_t buf[96];
    for (size_t align = 0; align < 16; align++) {
        uint8_t *p = buf + align;
        for (size_t len = 0; len <= 64; len++) {
            memset(p, 'A', len);
            CHECK(terminal_scan_ascii(p, len) == len);
            for (size_t e = 0; e < sizeof(edges); e++) {
                for (size_t pos = 0; pos < len; pos++) {
                    p[pos] = edges[e];
                    CHECK(terminal_scan_ascii(p, len) == scan_reference(p, len));
                    p[pos] = 'A';
                }
            }
        }
    }

    /* Multiple non-printable bytes inside one 16-byte chunk (first wins) */
    memset(buf, 'a', 32);
    buf[3] = 0x7F;
    buf[7] = 0x00;
    buf[12] = 0x80;
    CHECK(terminal_scan_ascii(buf, 32) == 3);

    srand(1);
    for (int round = 0; round < 20000; round++) {
        size_t n = (size_t)(rand() % 200);
        uint8_t *data = malloc(n ? n : 1);
        CHECK(data != NULL);
        memset(data, 'a', n);
        if (n) {
            int hits = 1 + (rand() % 4);
            for (int h = 0; h < hits; h++)
                data[(size_t)rand() % n] = (uint8_t)(rand() % 256);
        }
        CHECK(terminal_scan_ascii(data, n) == scan_reference(data, n));
        free(data);
    }

    printf("test_asm: all checks passed\n");
    return 0;
}
