#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "terminal/bidi.h"
#include "terminal/terminal.h"

#define BENCH_COLS       120
#define BENCH_ROWS       40
#define BENCH_SCROLLBACK 10000
#define BENCH_CHUNK      65536u
#define MIB              (1024u * 1024u)

static volatile uint64_t g_sink;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static Terminal *make_term(int cols, int rows, int scrollback)
{
    TerminalConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.columns = cols;
    cfg.rows = rows;
    cfg.scrollback_lines = scrollback;
    Terminal *t = terminal_create(&cfg);
    if (!t) {
        fprintf(stderr, "terminal_create failed\n");
        exit(1);
    }
    return t;
}

static uint8_t *fill_pattern(const char *pattern, size_t total_bytes)
{
    size_t plen = strlen(pattern);
    uint8_t *buf = malloc(total_bytes);
    if (!buf) {
        perror("malloc");
        exit(1);
    }
    size_t off = 0;
    while (off < total_bytes) {
        size_t chunk = total_bytes - off;
        if (chunk > plen)
            chunk = plen;
        memcpy(buf + off, pattern, chunk);
        off += chunk;
    }
    return buf;
}

static void feed_all(Terminal *t, const uint8_t *buf, size_t total_bytes)
{
    size_t off = 0;
    while (off < total_bytes) {
        size_t n = total_bytes - off;
        if (n > BENCH_CHUNK)
            n = BENCH_CHUNK;
        terminal_feed(t, buf + off, n);
        off += n;
    }
}

static double elapsed_ms(uint64_t t0, uint64_t t1)
{
    return (double)(t1 - t0) / 1e6;
}

static double mib_per_sec(size_t bytes, uint64_t t0, uint64_t t1)
{
    double sec = (double)(t1 - t0) / 1e9;
    if (sec <= 0.0)
        return 0.0;
    return ((double)bytes / (double)MIB) / sec;
}

static void bench_plain_ascii(void)
{
    const size_t total = 50u * MIB;
    const char *pat =
        "The quick brown fox jumps over the lazy dog 0123456789 "
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz ==\r\n";
    uint8_t *buf = fill_pattern(pat, total);

    /* Warmup */
    Terminal *t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    feed_all(t, buf, 2u * MIB);
    terminal_destroy(t);

    /* Timed run */
    t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    uint64_t t0 = now_ns();
    feed_all(t, buf, total);
    uint64_t t1 = now_ns();
    g_sink += terminal_generation(t);
    terminal_destroy(t);
    free(buf);

    printf("| Plain ASCII (`terminal_feed`, 120x40) | 50 MiB | %8.2f ms | %8.1f MiB/s |\n",
           elapsed_ms(t0, t1), mib_per_sec(total, t0, t1));
}

static void bench_dense_sgr(void)
{
    const size_t total = 20u * MIB;
    const char *pat =
        "\x1b[1;38;5;196;48;5;235mERR\x1b[0m "
        "\x1b[3;38;2;80;200;120mok\x1b[0m "
        "\x1b[4:3;38;2;255;180;40;58;2;255;80;80mwarn\x1b[0m "
        "\x1b[38;5;39;48;2;20;24;36m0xDEADBEEF\x1b[0m "
        "\x1b[2;38;2;160;160;180mstatus=200 latency=1.2ms\x1b[0m\r\n";
    uint8_t *buf = fill_pattern(pat, total);

    /* Warmup */
    Terminal *t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    feed_all(t, buf, 2u * MIB);
    terminal_destroy(t);

    /* Timed run */
    t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    uint64_t t0 = now_ns();
    feed_all(t, buf, total);
    uint64_t t1 = now_ns();
    g_sink += terminal_generation(t);
    terminal_destroy(t);
    free(buf);

    printf("| Dense SGR 256 / TrueColor ANSI | 20 MiB | %8.2f ms | %8.1f MiB/s |\n",
           elapsed_ms(t0, t1), mib_per_sec(total, t0, t1));
}

static void bench_heavy_scroll(void)
{
    const size_t total = 20u * MIB;
    const char *pat = "y\ny\ny\ny\ny\ny\ny\ny\ny\ny\ny\ny\ny\ny\ny\ny\n";
    uint8_t *buf = fill_pattern(pat, total);

    /* Warmup */
    Terminal *t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    feed_all(t, buf, 1u * MIB);
    terminal_destroy(t);

    /* Timed run */
    t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    uint64_t t0 = now_ns();
    feed_all(t, buf, total);
    uint64_t t1 = now_ns();
    g_sink += terminal_generation(t) + (uint64_t)terminal_scrollback_count(t);
    terminal_destroy(t);
    free(buf);

    printf("| Heavy scroll (`yes`, 10k scrollback) | 20 MiB | %8.2f ms | %8.1f MiB/s |\n",
           elapsed_ms(t0, t1), mib_per_sec(total, t0, t1));
}

static void bench_mixed_bidi_utf8(void)
{
    const size_t total = 10u * MIB;
    const char *pat =
        "INFO [server] سلام دنیا — اتصال برقرار شد latency=12ms status=OK\r\n"
        "WARN [client] خطا در پردازش درخواست کاربر: retry=3 => backoff\r\n"
        "LOG  [parser] متن فارسی در کنار کد C: if (a != b && c >= d) return;\r\n";
    uint8_t *buf = fill_pattern(pat, total);

    BidiLineLayout layout;
    bidi_layout_init(&layout);

    /* Warmup */
    Terminal *t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    for (size_t off = 0; off < 512u * 1024u; off += BENCH_CHUNK) {
        size_t n = 512u * 1024u - off;
        if (n > BENCH_CHUNK)
            n = BENCH_CHUNK;
        terminal_feed(t, buf + off, n);
        const TerminalScreen *scr = terminal_screen(t);
        for (int r = 0; r < scr->rows; r++) {
            bidi_analyze_line_ex(scr->lines[r].cells, scr->columns, true, true, &layout);
            g_sink += (uint64_t)layout.run_count;
        }
    }
    terminal_destroy(t);

    /* Timed run: feed + bidi_analyze_line_ex across active viewport per 64 KiB chunk */
    t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);
    uint64_t runs_total = 0;
    uint64_t t0 = now_ns();
    size_t off = 0;
    while (off < total) {
        size_t n = total - off;
        if (n > BENCH_CHUNK)
            n = BENCH_CHUNK;
        terminal_feed(t, buf + off, n);
        const TerminalScreen *scr = terminal_screen(t);
        for (int r = 0; r < scr->rows; r++) {
            if (bidi_analyze_line_ex(scr->lines[r].cells, scr->columns, true, true, &layout))
                runs_total += (uint64_t)layout.run_count;
        }
        off += n;
    }
    uint64_t t1 = now_ns();
    g_sink += runs_total + terminal_generation(t);
    terminal_destroy(t);
    bidi_layout_free(&layout);
    free(buf);

    printf("| Mixed Persian+EN UTF-8 + `bidi_analyze_line_ex` | 10 MiB | %8.2f ms | %8.1f MiB/s |\n",
           elapsed_ms(t0, t1), mib_per_sec(total, t0, t1));
}

static void bench_reflow_10k(void)
{
    Terminal *t = make_term(BENCH_COLS, BENCH_ROWS, BENCH_SCROLLBACK);

    /* Fill scrollback with 10,000 realistic lines (mix of short & wrapping lines). */
    char line[256];
    for (int i = 0; i < BENCH_SCROLLBACK + BENCH_ROWS; i++) {
        int n;
        if ((i & 3) == 0) {
            n = snprintf(line, sizeof(line),
                         "[%05d] reflow test long wrapping line: "
                         "abcdefghijklmnopqrstuvwxyz0123456789 "
                         "abcdefghijklmnopqrstuvwxyz0123456789 "
                         "end-marker\r\n", i);
        } else {
            n = snprintf(line, sizeof(line),
                         "[%05d] short log line: ok latency=0.4ms status=200\r\n", i);
        }
        terminal_feed(t, (const uint8_t *)line, (size_t)n);
    }

    /* Warmup cycle */
    if (!terminal_resize(t, 80, BENCH_ROWS) || !terminal_resize(t, BENCH_COLS, BENCH_ROWS)) {
        fprintf(stderr, "warmup resize failed\n");
        exit(1);
    }

    const int iters = 5;
    uint64_t total_shrink_ns = 0;
    uint64_t total_expand_ns = 0;
    for (int i = 0; i < iters; i++) {
        uint64_t t0 = now_ns();
        if (!terminal_resize(t, 80, BENCH_ROWS)) {
            fprintf(stderr, "resize 80 failed\n");
            exit(1);
        }
        uint64_t t1 = now_ns();
        if (!terminal_resize(t, BENCH_COLS, BENCH_ROWS)) {
            fprintf(stderr, "resize 120 failed\n");
            exit(1);
        }
        uint64_t t2 = now_ns();
        total_shrink_ns += (t1 - t0);
        total_expand_ns += (t2 - t1);
    }

    g_sink += (uint64_t)terminal_scrollback_count(t);
    terminal_destroy(t);

    double shrink_ms = (double)total_shrink_ns / (1e6 * (double)iters);
    double expand_ms = (double)total_expand_ns / (1e6 * (double)iters);
    double rt_ms = shrink_ms + expand_ms;

    printf("| 10k-line reflow (`120->80->120`, avg %dx) | 10,000 lines | %8.2f ms | %.2f / %.2f ms |\n",
           iters, rt_ms, shrink_ms, expand_ms);
}

int main(void)
{
    printf("| Workload | Size | Elapsed | Throughput / Split |\n");
    printf("| --- | ---: | ---: | ---: |\n");
    bench_plain_ascii();
    bench_dense_sgr();
    bench_heavy_scroll();
    bench_mixed_bidi_utf8();
    bench_reflow_10k();
    return 0;
}
