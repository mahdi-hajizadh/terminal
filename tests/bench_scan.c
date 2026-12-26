#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "terminal/asm.h"

__attribute__((noinline))
static size_t scan_c_ref(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n && p[i] >= 0x20 && p[i] <= 0x7E)
        i++;
    return i;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static volatile size_t sink;

typedef struct {
    const char *label;
    size_t len;
    size_t stop_at;
    size_t iters;
} BenchCase;

static void run_case(uint8_t *buf, const BenchCase *c)
{
    memset(buf, 'A', c->len);
    if (c->stop_at < c->len)
        buf[c->stop_at] = 0x1B;

    /* Warmup */
    size_t acc = 0;
    for (size_t i = 0; i < 1000; i++) {
        acc += scan_c_ref(buf, c->len);
        acc += terminal_scan_ascii(buf, c->len);
    }
    sink = acc;

    uint64_t t0 = now_ns();
    size_t c_acc = 0;
    for (size_t i = 0; i < c->iters; i++) {
        const uint8_t *p = buf;
        size_t n = c->len;
        __asm__ volatile("" : "+r"(p), "+r"(n) : : "memory");
        c_acc += scan_c_ref(p, n);
    }
    uint64_t t1 = now_ns();

    uint64_t t2 = now_ns();
    size_t asm_acc = 0;
    for (size_t i = 0; i < c->iters; i++) {
        const uint8_t *p = buf;
        size_t n = c->len;
        __asm__ volatile("" : "+r"(p), "+r"(n) : : "memory");
        asm_acc += terminal_scan_ascii(p, n);
    }
    uint64_t t3 = now_ns();

    if (c_acc != asm_acc) {
        fprintf(stderr, "MISMATCH on %s: c=%zu asm=%zu\n", c->label, c_acc, asm_acc);
        exit(1);
    }
    sink = c_acc + asm_acc;

    double c_ns = (double)(t1 - t0) / (double)c->iters;
    double asm_ns = (double)(t3 - t2) / (double)c->iters;
    double scanned = (double)(c->stop_at < c->len ? c->stop_at : c->len);
    double c_gbs = (c_ns > 0.0) ? (scanned / c_ns) : 0.0;
    double asm_gbs = (asm_ns > 0.0) ? (scanned / asm_ns) : 0.0;
    double speedup = (asm_ns > 0.0) ? (c_ns / asm_ns) : 0.0;

    printf("%-20s %8zu %10.2f %10.2f %10.2f %10.2f %7.2fx\n",
           c->label, (size_t)scanned, c_ns, asm_ns, c_gbs, asm_gbs, speedup);
}

int main(void)
{
    const size_t max_len = 65536;
    uint8_t *buf = aligned_alloc(64, max_len);
    if (!buf) {
        perror("aligned_alloc");
        return 1;
    }

    const BenchCase cases[] = {
        {"short-8 (all)",      8,     8,     5000000},
        {"short-15 (all)",     15,    15,    5000000},
        {"vec-16 (all)",       16,    16,    5000000},
        {"mixed-32 (ESC@24)",  32,    24,    5000000},
        {"line-80 (all)",      80,    80,    2000000},
        {"run-256 (all)",      256,   256,   1000000},
        {"run-1024 (all)",     1024,  1024,  500000},
        {"run-4096 (all)",     4096,  4096,  200000},
        {"run-65536 (all)",    65536, 65536, 20000},
        {"esc-at-0 (len=256)", 256,   0,     5000000},
    };

    printf("%-20s %8s %10s %10s %10s %10s %8s\n",
           "case", "scanned", "C (ns)", "ASM (ns)", "C (GB/s)", "ASM (GB/s)", "speedup");
    printf("------------------------------------------------------------------------------------\n");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        run_case(buf, &cases[i]);

    free(buf);
    return 0;
}
