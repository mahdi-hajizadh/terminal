#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/terminal.h"
#include "terminal/url.h"
#include "terminal/utf8.h"

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

/* Populate a line of TerminalCells from a UTF-8 string, marking CJK/wide
 * codepoints (simple range check sufficient for tests) with width = 2 + 0. */
static bool is_test_wide(uint32_t cp)
{
    return (cp >= 0x1100u && cp <= 0x115Fu) ||
           (cp >= 0x2E80u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE10u && cp <= 0xFE6Fu) ||
           (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0x20000u && cp <= 0x2FFFDu);
}

static int fill_cells(TerminalCell *cells, int cap, const char *utf8)
{
    memset(cells, 0, (size_t)cap * sizeof(*cells));
    Utf8Decoder dec;
    utf8_decoder_reset(&dec);

    int col = 0;
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p && col < cap) {
        uint32_t out[2];
        size_t n = utf8_decoder_feed(&dec, *p++, out);
        for (size_t i = 0; i < n && col < cap; i++) {
            uint32_t cp = out[i];
            int w = is_test_wide(cp) ? 2 : 1;
            if (w == 2 && col + 1 >= cap)
                return col;
            cells[col].codepoint = cp;
            cells[col].width = (uint8_t)w;
            if (w == 2) {
                cells[col + 1].codepoint = 0;
                cells[col + 1].width = 0;
            }
            col += w;
        }
    }
    return col;
}

static void expect_url(const char *line, int click_col,
                       int want_start, int want_end, const char *want_uri)
{
    TerminalCell cells[256];
    int cols = fill_cells(cells, 256, line);
    int s = -1, e = -1;
    char uri[TERM_MAX_URI_BYTES];
    memset(uri, 0xAA, sizeof(uri));

    bool ok = url_find_at_col(cells, cols, click_col, &s, &e, uri, sizeof(uri));
    if (!ok) {
        fprintf(stderr, "FAIL: expected URL '%s' at col %d in \"%s\", got false\n",
                want_uri, click_col, line);
        exit(1);
    }
    if (s != want_start || e != want_end || strcmp(uri, want_uri) != 0) {
        fprintf(stderr,
                "FAIL: \"%s\" @ %d -> got [%d,%d] '%s', want [%d,%d] '%s'\n",
                line, click_col, s, e, uri, want_start, want_end, want_uri);
        exit(1);
    }
}

static void expect_no_url(const char *line, int click_col)
{
    TerminalCell cells[256];
    int cols = fill_cells(cells, 256, line);
    int s = -1, e = -1;
    char uri[TERM_MAX_URI_BYTES];

    if (url_find_at_col(cells, cols, click_col, &s, &e, uri, sizeof(uri))) {
        fprintf(stderr,
                "FAIL: expected NO URL at col %d in \"%s\", got [%d,%d] '%s'\n",
                click_col, line, s, e, uri);
        exit(1);
    }
}

static void expect_word(const char *line, int click_col,
                        int want_start, int want_end)
{
    TerminalCell cells[256];
    int cols = fill_cells(cells, 256, line);
    int s = -1, e = -1;
    bool ok = url_word_bounds_at_col(cells, cols, click_col, &s, &e);
    CHECK(ok);
    if (s != want_start || e != want_end) {
        fprintf(stderr,
                "FAIL: word \"%s\" @ %d -> got [%d,%d], want [%d,%d]\n",
                line, click_col, s, e, want_start, want_end);
        exit(1);
    }
}

static void test_url_schemes(void)
{
    /* https with port, path, query, fragment */
    const char *u1 = "https://example.com:8443/a/b?x=1&y=2#frag";
    expect_url(u1, 0, 0, (int)strlen(u1) - 1, u1);
    expect_url(u1, 20, 0, (int)strlen(u1) - 1, u1);
    expect_url(u1, (int)strlen(u1) - 1, 0, (int)strlen(u1) - 1, u1);

    /* http */
    const char *u2 = "http://localhost:3000/api/v1";
    expect_url(u2, 5, 0, (int)strlen(u2) - 1, u2);

    /* IPv6 with brackets */
    const char *u2b = "http://[::1]:8080/health";
    expect_url(u2b, 10, 0, (int)strlen(u2b) - 1, u2b);
    const char *u2c = "http://[::1]";
    expect_url(u2c, 11, 0, (int)strlen(u2c) - 1, u2c);

    /* file:// */
    const char *u3 = "open file:///home/mehdi/notes.md now";
    expect_url(u3, 12, 5, 31, "file:///home/mehdi/notes.md");

    /* mailto: */
    const char *u4 = "email mailto:user@example.com?subject=hi";
    expect_url(u4, 15, 6, 39, "mailto:user@example.com?subject=hi");

    /* case-insensitive scheme */
    const char *u5 = "HTTPS://Example.COM/Path";
    expect_url(u5, 2, 0, 23, "HTTPS://Example.COM/Path");

    /* nested URL inside query string */
    const char *u6 = "https://web.archive.org/web/2020/https://example.com";
    expect_url(u6, 40, 0, (int)strlen(u6) - 1, u6);
}

static void test_url_trimming_and_parens(void)
{
    /* trailing punctuation */
    expect_url("Visit https://example.com/test.", 10, 6, 29,
               "https://example.com/test");
    expect_no_url("Visit https://example.com/test.", 30);

    expect_url("Go https://example.com/a, then", 5, 3, 23,
               "https://example.com/a");
    expect_url("See https://example.com/a; https://b.org!", 5, 4, 24,
               "https://example.com/a");
    expect_url("See https://example.com/a; https://b.org!", 30, 27, 39,
               "https://b.org");
    expect_url("Really https://example.com/?", 12, 7, 26,
               "https://example.com/");
    expect_url("URL: https://example.com/foo:", 10, 5, 27,
               "https://example.com/foo");
    expect_url("'https://example.com/foo'", 5, 1, 23,
               "https://example.com/foo");
    expect_url("\"https://example.com/foo\"", 5, 1, 23,
               "https://example.com/foo");

    /* balanced enclosing parens */
    const char *wiki = "(https://en.wikipedia.org/wiki/C_(programming_language))";
    expect_url(wiki, 1, 1, 54,
               "https://en.wikipedia.org/wiki/C_(programming_language)");
    expect_url(wiki, 54, 1, 54,
               "https://en.wikipedia.org/wiki/C_(programming_language)");
    expect_no_url(wiki, 0);
    expect_no_url(wiki, 55);

    /* other enclosing brackets */
    expect_url("[https://example.com/foo]", 4, 1, 23, "https://example.com/foo");
    expect_url("{https://example.com/{id}}", 4, 1, 24, "https://example.com/{id}");
    expect_url("<https://example.com/bar>", 4, 1, 23, "https://example.com/bar");
    expect_url("(`https://example.com/md`)", 4, 2, 23, "https://example.com/md");
    expect_url("(https://example.com/end.)", 4, 1, 23, "https://example.com/end");
}

static void test_url_rejection_and_unicode(void)
{
    /* plain text & bare schemes */
    expect_no_url("just some ordinary text", 5);
    expect_no_url("https://", 0);
    expect_no_url("http://", 3);
    expect_no_url("http:// ", 2);
    expect_no_url("https:///only-slash", 1);
    expect_no_url("file://", 2);
    expect_no_url("mailto:", 2);
    expect_no_url("mailto:@", 2);
    expect_no_url("mailto:not-an-email", 4);
    expect_no_url("ftp://example.com/file", 2);
    expect_no_url("nothttps://example.com", 5);
    expect_no_url("git+https://example.com/repo", 6);

    /* Persian text around URLs */
    /* "سایت " is 5 cells (cols 0..4), URL is 19 cells (cols 5..23) */
    const char *fa = "سایت https://example.com عالی";
    expect_url(fa, 5, 5, 23, "https://example.com");
    expect_url(fa, 15, 5, 23, "https://example.com");
    expect_no_url(fa, 0);
    expect_no_url(fa, 26);

    /* URL containing wide CJK chars (width == 2 + 0) */
    /* "https://x.jp/" (13 cols) + '中' (cols 13..14) + '文' (cols 15..16) */
    const char *cjk = "https://x.jp/中文 ok";
    expect_url(cjk, 14, 0, 16, "https://x.jp/中文"); /* click continuation cell */
    expect_url(cjk, 16, 0, 16, "https://x.jp/中文");
    expect_no_url(cjk, 18);

    /* Buffer too small / NULL args / over-long URL */
    TerminalCell cells[TERM_MAX_URI_BYTES + 32];
    int cols = fill_cells(cells, 256, "https://example.com");
    CHECK(!url_find_at_col(NULL, cols, 0, NULL, NULL, NULL, 0));
    CHECK(!url_find_at_col(cells, 0, 0, NULL, NULL, NULL, 0));
    CHECK(!url_find_at_col(cells, cols, -1, NULL, NULL, NULL, 0));
    CHECK(!url_find_at_col(cells, cols, cols, NULL, NULL, NULL, 0));
    char tiny[8];
    CHECK(!url_find_at_col(cells, cols, 0, NULL, NULL, tiny, sizeof(tiny)));
    CHECK(url_find_at_col(cells, cols, 0, NULL, NULL, NULL, 0));

    /* Enforce TERM_MAX_URI_BYTES */
    memset(cells, 0, sizeof(cells));
    const char *pfx = "https://a.co/";
    int n = (int)strlen(pfx);
    for (int i = 0; i < n; i++) {
        cells[i].codepoint = (uint32_t)pfx[i];
        cells[i].width = 1;
    }
    for (int i = n; i < (int)TERM_MAX_URI_BYTES + 10; i++) {
        cells[i].codepoint = 'x';
        cells[i].width = 1;
    }
    char big[TERM_MAX_URI_BYTES];
    CHECK(!url_find_at_col(cells, (int)TERM_MAX_URI_BYTES + 10, 5,
                           NULL, NULL, big, sizeof(big)));
}

static void test_word_bounds(void)
{
    /* identifiers and paths */
    expect_word("open /home/mehdi/foo_bar.c now", 10, 5, 25);
    expect_word("open /home/mehdi/foo_bar.c now", 0, 0, 3);
    expect_word("open /home/mehdi/foo_bar.c now", 29, 27, 29);

    /* whitespace runs */
    expect_word("ab   cd", 2, 2, 4);
    expect_word("ab   cd", 4, 2, 4);

    /* punctuation runs */
    expect_word("foo::=bar", 3, 3, 5);
    expect_word("foo::=bar", 5, 3, 5);

    /* Persian words: "سلام" (0..3), ' ' (4), "دنیا" (5..8) */
    expect_word("سلام دنیا", 1, 0, 3);
    expect_word("سلام دنیا", 4, 4, 4);
    expect_word("سلام دنیا", 7, 5, 8);

    /* Persian with ZWNJ kept together as one word */
    expect_word("می‌شود خوب", 0, 0, 5);
    expect_word("می‌شود خوب", 5, 0, 5);

    /* Persian punctuation separated */
    expect_word("سلام، دنیا", 4, 4, 4);
    expect_word("سلام، دنیا", 2, 0, 3);

    /* Wide CJK cells never split: 'a'(0) ' '(1) '中'(2..3) '文'(4..5) ' '(6) 'b'(7) */
    expect_word("a 中文 b", 2, 2, 5);
    expect_word("a 中文 b", 3, 2, 5); /* continuation half */
    expect_word("a 中文 b", 5, 2, 5); /* second char continuation half */

    /* Invalid args & empty cells */
    TerminalCell empty[4];
    memset(empty, 0, sizeof(empty));
    int s = -1, e = -1;
    CHECK(!url_word_bounds_at_col(NULL, 4, 0, &s, &e));
    CHECK(!url_word_bounds_at_col(empty, 0, 0, &s, &e));
    CHECK(!url_word_bounds_at_col(empty, 4, -1, &s, &e));
    CHECK(!url_word_bounds_at_col(empty, 4, 4, &s, &e));
    CHECK(url_word_bounds_at_col(empty, 4, 2, &s, &e));
    CHECK(s == 0 && e == 3);
}

int main(void)
{
    test_url_schemes();
    test_url_trimming_and_parens();
    test_url_rejection_and_unicode();
    test_word_bounds();
    printf("test_url: ALL PASSED\n");
    return 0;
}
