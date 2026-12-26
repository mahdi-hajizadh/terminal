#include <locale.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/screen.h"
#include "terminal/terminal.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static Terminal *make_term(int cols, int rows, int sb)
{
    TerminalConfig cfg = {
        .columns = cols,
        .rows = rows,
        .scrollback_lines = sb,
        .reply = NULL,
        .title = NULL,
        .user = NULL,
    };
    Terminal *t = terminal_create(&cfg);
    CHECK(t != NULL);
    return t;
}

static void feed_str(Terminal *t, const char *s)
{
    terminal_feed(t, (const uint8_t *)s, strlen(s));
}

static uint32_t cell_cp(const Terminal *t, int row, int col)
{
    const TerminalScreen *sc = terminal_screen(t);
    CHECK(row >= 0 && row < sc->rows && col >= 0 && col < sc->columns);
    return sc->lines[row].cells[col].codepoint;
}

static const TerminalCell *cell_at(const Terminal *t, int row, int col)
{
    const TerminalScreen *sc = terminal_screen(t);
    CHECK(row >= 0 && row < sc->rows && col >= 0 && col < sc->columns);
    return &sc->lines[row].cells[col];
}

static void assert_invariants(const Terminal *t, int sb_cap)
{
    const TerminalScreen *sc = terminal_screen(t);
    CHECK(sc->columns >= 1 && sc->rows >= 1);
    CHECK(sc->cursor_row >= 0 && sc->cursor_row < sc->rows);
    CHECK(sc->cursor_col >= 0 && sc->cursor_col < sc->columns);

    int sb = terminal_scrollback_count(t);
    CHECK(sb >= 0);
    if (sc->alt_screen)
        CHECK(sb == 0);
    else if (sb_cap > 0)
        CHECK(sb <= sb_cap);

    for (int off = sb; off >= 0; off--) {
        int row_limit = (off == 0) ? sc->rows : 1;
        for (int r = 0; r < row_limit; r++) {
            const TerminalLine *line = terminal_get_line(t, off, r);
            CHECK(line != NULL && line->cells != NULL);
            for (int c = 0; c < sc->columns; c++) {
                const TerminalCell *cell = &line->cells[c];
                if (cell->width == 2) {
                    CHECK(c + 1 < sc->columns);
                    CHECK(line->cells[c + 1].width == 0);
                    c++;
                } else {
                    CHECK(cell->width == 1);
                }
            }
        }
    }
}

static void test_narrow_and_widen_roundtrip(void)
{
    Terminal *t = make_term(20, 6, 100);
    const char *msg = "0123456789abcdefghij"; /* 20 chars -> pending_wrap */
    feed_str(t, msg);
    feed_str(t, "\r\nsecond line");

    int orig_sb = terminal_scrollback_count(t);
    CHECK(orig_sb == 0);

    /* Narrow to 5 cols: "0123456789abcdefghij" becomes 4 wrapped lines,
     * "second line" becomes 3 lines -> 7 total lines on 6-row screen (1 in sb). */
    CHECK(terminal_resize(t, 5, 6));
    assert_invariants(t, 100);
    CHECK(terminal_scrollback_count(t) == 1);

    const TerminalLine *sb0 = terminal_get_line(t, 1, 0);
    CHECK(sb0 != NULL && sb0->wrapped == true);
    CHECK(sb0->cells[0].codepoint == '0' && sb0->cells[4].codepoint == '4');
    CHECK(terminal_screen(t)->lines[0].wrapped == true);
    CHECK(cell_cp(t, 0, 0) == '5');
    CHECK(terminal_screen(t)->lines[2].wrapped == false);
    CHECK(cell_cp(t, 2, 4) == 'j');
    CHECK(cell_cp(t, 3, 0) == 's');
    CHECK(terminal_screen(t)->lines[3].wrapped == true);
    CHECK(cell_cp(t, 5, 0) == 'e');
    CHECK(terminal_screen(t)->lines[5].wrapped == false);

    int r = -1, c = -1;
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 5 && c == 1); /* right after 'e' of "second line" */

    /* Round-trip through multiple widths back to 20x6 */
    CHECK(terminal_resize(t, 7, 6));
    assert_invariants(t, 100);
    CHECK(terminal_resize(t, 3, 6));
    assert_invariants(t, 100);
    CHECK(terminal_resize(t, 20, 6));
    assert_invariants(t, 100);

    CHECK(terminal_scrollback_count(t) == 0);
    char *txt = terminal_extract_text(t, 0, 0, 1, 19);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "0123456789abcdefghij\nsecond line") == 0);
    free(txt);
    CHECK(terminal_screen(t)->lines[0].wrapped == false);
    CHECK(terminal_screen(t)->lines[1].wrapped == false);

    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 1 && c == 11);

    terminal_destroy(t);
}

static void test_explicit_spaces_and_cursor_space(void)
{
    Terminal *t = make_term(12, 4, 50);

    /* Explicit spaces preserved, trailing empty cells trimmed */
    feed_str(t, "abc   ");       /* 3 explicit 0x20 spaces at cols 3..5 */
    feed_str(t, "\x1b[1;1H");    /* move cursor back to col 0 */
    CHECK(terminal_resize(t, 5, 4));
    assert_invariants(t, 50);
    CHECK(cell_cp(t, 0, 0) == 'a');
    CHECK(cell_cp(t, 0, 3) == ' ');
    CHECK(cell_cp(t, 0, 4) == ' ');
    CHECK(terminal_screen(t)->lines[0].wrapped == true);
    CHECK(cell_cp(t, 1, 0) == ' ');
    CHECK(cell_cp(t, 1, 1) == 0); /* empty cell trimmed */

    int r = -1, c = -1;
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 0);

    /* Round-trip back to 12 preserves the 3 explicit spaces */
    CHECK(terminal_resize(t, 12, 4));
    assert_invariants(t, 50);
    char *txt = terminal_extract_text(t, 0, 0, 0, 11);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "abc   ") == 0);
    free(txt);

    /* Cursor positioned past last non-empty cell tracks accurately */
    feed_str(t, "\x1b[2J\x1b[1;1Hhi\x1b[1;9H"); /* cursor at (0, 8) */
    CHECK(terminal_resize(t, 5, 4));
    assert_invariants(t, 50);
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 1 && c == 3); /* index 8 on width 5 -> (1, 3) */

    terminal_destroy(t);
}

static void test_wide_char_boundary_and_roundtrip(void)
{
    Terminal *t = make_term(10, 5, 50);
    /* a (1) + 中 (2) + 文 (2) + b (1) + 字 (2) + c (1) = 9 cols */
    feed_str(t, "a\xe4\xb8\xad\xe6\x96\x87" "b\xe5\xad\x97" "c");
    CHECK(terminal_resize(t, 4, 5));
    assert_invariants(t, 50);

    /* Row 0: a(0) 中(1,2) pad(3) wrapped
     * Row 1: 文(0,1) b(2) pad(3) wrapped
     * Row 2: 字(0,1) c(2) */
    CHECK(cell_cp(t, 0, 0) == 'a');
    CHECK(cell_cp(t, 0, 1) == 0x4E2Du);
    CHECK(cell_at(t, 0, 1)->width == 2);
    CHECK(cell_at(t, 0, 2)->width == 0);
    CHECK(cell_cp(t, 0, 3) == 0);
    CHECK(terminal_screen(t)->lines[0].wrapped == true);

    CHECK(cell_cp(t, 1, 0) == 0x6587u);
    CHECK(cell_at(t, 1, 0)->width == 2);
    CHECK(cell_cp(t, 1, 2) == 'b');
    CHECK(cell_cp(t, 1, 3) == 0);
    CHECK(terminal_screen(t)->lines[1].wrapped == true);

    CHECK(cell_cp(t, 2, 0) == 0x5B57u);
    CHECK(cell_cp(t, 2, 2) == 'c');
    CHECK(terminal_screen(t)->lines[2].wrapped == false);

    /* Widen back to 10: NO phantom spaces where wrap padding cells existed! */
    CHECK(terminal_resize(t, 10, 5));
    assert_invariants(t, 50);
    char *txt = terminal_extract_text(t, 0, 0, 0, 9);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "a\xe4\xb8\xad\xe6\x96\x87" "b\xe5\xad\x97" "c") == 0);
    free(txt);

    /* Narrow through odd widths and back to 10 */
    CHECK(terminal_resize(t, 3, 5));
    assert_invariants(t, 50);
    CHECK(terminal_resize(t, 2, 5));
    assert_invariants(t, 50);
    CHECK(terminal_resize(t, 10, 5));
    assert_invariants(t, 50);
    txt = terminal_extract_text(t, 0, 0, 0, 9);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "a\xe4\xb8\xad\xe6\x96\x87" "b\xe5\xad\x97" "c") == 0);
    free(txt);

    /* Resize to 1x1 safely (no OOB/UB/hang) */
    CHECK(terminal_resize(t, 1, 1));
    assert_invariants(t, 50);
    CHECK(terminal_resize(t, 10, 5));
    assert_invariants(t, 50);

    terminal_destroy(t);
}

static void test_cursor_tracking_pending_wrap_and_saved(void)
{
    Terminal *t = make_term(6, 4, 20);
    feed_str(t, "ABCDEF"); /* fills row 0 exactly, pending_wrap = true */
    CHECK(terminal_screen(t)->pending_wrap == true);

    /* Widen to 10: typing 'G' should append immediately at col 6 */
    CHECK(terminal_resize(t, 10, 4));
    assert_invariants(t, 20);
    int r = -1, c = -1;
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 6);
    CHECK(terminal_screen(t)->pending_wrap == false);
    feed_str(t, "G");
    CHECK(cell_cp(t, 0, 6) == 'G');

    /* Cursor on continuation cell of wide char snaps to base cell */
    feed_str(t, "\x1b[2J\x1b[1;1Haa\xe4\xb8\xad\x1b[1;4H"); /* col 3 = right half of 中 */
    CHECK(terminal_resize(t, 3, 4));
    assert_invariants(t, 20);
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 1 && c == 0); /* snapped to base cell of 中 which wrapped to (1,0) */

    /* DECSC/DECRC tracks across reflow */
    CHECK(terminal_resize(t, 10, 4));
    feed_str(t, "\x1b[2J\x1b[3J\x1b[1;1H0123456789\x1b[1;8H\x1b" "7\x1b[1;1H");
    CHECK(terminal_resize(t, 5, 4));
    assert_invariants(t, 20);
    feed_str(t, "\x1b" "8");
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 1 && c == 2); /* index 7 on width 5 -> (1, 2) */

    terminal_destroy(t);
}

static void test_scrollback_cap_and_height_resize(void)
{
    Terminal *t = make_term(20, 4, 10);
    for (int i = 0; i < 15; i++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "LINE%02d-ABCDEFGHIJK\r\n", i);
        feed_str(t, buf);
    }
    CHECK(terminal_scrollback_count(t) == 10);

    /* Narrowing multiplies line count far beyond cap=10 */
    CHECK(terminal_resize(t, 5, 4));
    assert_invariants(t, 10);
    CHECK(terminal_scrollback_count(t) == 10);

    /* Height-only shrink keeps cursor visible */
    feed_str(t, "\x1b[2J\x1b[3J\x1b[1;1HA\r\nB\r\nC\r\nD");
    CHECK(terminal_resize(t, 5, 2));
    assert_invariants(t, 10);
    CHECK(terminal_scrollback_count(t) == 2);
    CHECK(cell_cp(t, 0, 0) == 'C');
    CHECK(cell_cp(t, 1, 0) == 'D');

    /* Height-only grow pulls lines back from scrollback */
    CHECK(terminal_resize(t, 5, 4));
    assert_invariants(t, 10);
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(cell_cp(t, 0, 0) == 'A');
    CHECK(cell_cp(t, 3, 0) == 'D');

    /* Height-only shrink discards trailing empty lines before pushing to scrollback */
    feed_str(t, "\x1b[2J\x1b[3J\x1b[1;1HPROMPT$ ");
    CHECK(terminal_resize(t, 20, 2));
    assert_invariants(t, 10);
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(cell_cp(t, 0, 0) == 'P');

    terminal_destroy(t);
}

static void test_alt_screen_no_reflow(void)
{
    Terminal *t = make_term(10, 4, 20);
    feed_str(t, "0123456789"); /* primary line */

    feed_str(t, "\x1b[?1049h");
    feed_str(t, "ABCDEFGHIJ"); /* alt line */

    /* Resize narrower while on alt screen */
    CHECK(terminal_resize(t, 5, 4));
    assert_invariants(t, 20);
    CHECK(terminal_alt_screen(t) == true);
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(cell_cp(t, 0, 0) == 'A');
    CHECK(cell_cp(t, 0, 4) == 'E');
    CHECK(cell_cp(t, 1, 0) == 0); /* NOT reflowed */
    CHECK(terminal_screen(t)->lines[0].wrapped == false);

    /* Leaving alt screen shows primary screen which DID reflow */
    feed_str(t, "\x1b[?1049l");
    assert_invariants(t, 20);
    CHECK(cell_cp(t, 0, 0) == '0');
    CHECK(cell_cp(t, 0, 4) == '4');
    CHECK(terminal_screen(t)->lines[0].wrapped == true);
    CHECK(cell_cp(t, 1, 0) == '5');
    CHECK(cell_cp(t, 1, 4) == '9');

    terminal_destroy(t);
}

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void test_stress_random_resizes(void)
{
    const int sb_cap = 32;
    Terminal *t = make_term(16, 6, sb_cap);
    uint32_t rng = 0xDEADBEEFu;

    for (int iter = 0; iter < 200; iter++) {
        uint32_t r = xorshift32(&rng);
        switch (r % 6) {
        case 0:
            feed_str(t, "hello world ");
            break;
        case 1:
            feed_str(t, "\xe4\xb8\xad\xe6\x96\x87\xcc\x81"); /* wide + combining */
            break;
        case 2:
            feed_str(t, "\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85 "); /* سلام */
            break;
        case 3:
            feed_str(t, "\r\n");
            break;
        case 4:
            if ((r >> 8) & 1)
                feed_str(t, "\x1b[?1049h");
            else
                feed_str(t, "\x1b[?1049l");
            break;
        case 5:
            feed_str(t, "\x1b[3;2H\x1b" "7");
            break;
        }

        int new_cols = (int)(1 + (xorshift32(&rng) % 40));
        int new_rows = (int)(1 + (xorshift32(&rng) % 16));
        CHECK(terminal_resize(t, new_cols, new_rows));
        assert_invariants(t, sb_cap);
    }

    terminal_destroy(t);
}

static void test_prompt_mark_and_styles_reflow(void)
{
    Terminal *t = make_term(20, 6, 50);
    feed_str(t, "\x1b]133;A\x07\x1b]8;;https://example.com\x07\x1b[4:3;58;2;200;100;50m0123456789abcdefghij\x1b]8;;\x07");
    CHECK(terminal_find_prompt_row(t, 10, -1) == 0);

    CHECK(terminal_resize(t, 5, 6));
    assert_invariants(t, 50);
    CHECK(terminal_find_prompt_row(t, 10, -1) == 0);
    CHECK(cell_at(t, 2, 0)->underline_style == TERM_ULINE_CURLY);
    CHECK(cell_at(t, 2, 0)->underline_color == TERM_COLOR_PACK_RGB(200, 100, 50));
    CHECK(cell_at(t, 2, 0)->hyperlink_id != 0);
    CHECK(strcmp(terminal_hyperlink_uri(t, cell_at(t, 2, 0)->hyperlink_id),
                 "https://example.com") == 0);

    CHECK(terminal_resize(t, 20, 6));
    assert_invariants(t, 50);
    CHECK(terminal_find_prompt_row(t, 10, -1) == 0);
    CHECK(cell_at(t, 0, 19)->underline_style == TERM_ULINE_CURLY);

    terminal_destroy(t);
}

static void test_grapheme_and_declrm_reflow(void)
{
    Terminal *t = make_term(12, 6, 50);
    const char *family = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d"
                         "\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6";
    const char *flag_ir = "\xf0\x9f\x87\xae\xf0\x9f\x87\xb7";

    feed_str(t, "\x1b[?69h\x1b[2;8s");
    feed_str(t, family);
    feed_str(t, flag_ir);
    feed_str(t, "ok");
    /* Resize resets DECSLRM margins and preserves grapheme clusters */
    CHECK(terminal_resize(t, 5, 6));
    assert_invariants(t, 50);
    CHECK(terminal_resize(t, 12, 6));
    assert_invariants(t, 50);

    char *txt = terminal_extract_text(t, 0, 0, 0, 11);
    CHECK(txt != NULL);
    char exp[128];
    snprintf(exp, sizeof(exp), "%s%sok", family, flag_ir);
    CHECK(strcmp(txt, exp) == 0);
    free(txt);

    terminal_destroy(t);
}

int main(void)
{
    setlocale(LC_CTYPE, "");

    test_narrow_and_widen_roundtrip();
    test_explicit_spaces_and_cursor_space();
    test_wide_char_boundary_and_roundtrip();
    test_cursor_tracking_pending_wrap_and_saved();
    test_scrollback_cap_and_height_resize();
    test_alt_screen_no_reflow();
    test_stress_random_resizes();
    test_prompt_mark_and_styles_reflow();
    test_grapheme_and_declrm_reflow();

    printf("test_reflow: all tests passed\n");
    return 0;
}