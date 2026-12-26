#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/graphics.h"
#include "terminal/screen.h"
#include "terminal/terminal.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    char reply_buf[1024];
    size_t reply_len;
    char title_buf[1024];
    int title_calls;
    char clip_buf[8192];
    size_t clip_len;
    int clip_calls;
    char notify_title[512];
    char notify_body[1024];
    int notify_calls;
} TestSink;

static void sink_notify(void *user, const char *title, const char *body)
{
    TestSink *s = user;
    s->notify_calls++;
    snprintf(s->notify_title, sizeof(s->notify_title), "%s", title ? title : "");
    snprintf(s->notify_body, sizeof(s->notify_body), "%s", body ? body : "");
}

static void sink_clip(void *user, const char *utf8_text, size_t len)
{
    TestSink *s = user;
    s->clip_calls++;
    s->clip_len = len;
    if (len < sizeof(s->clip_buf)) {
        memcpy(s->clip_buf, utf8_text, len);
        s->clip_buf[len] = '\0';
    }
}

static void sink_reply(void *user, const uint8_t *data, size_t len)
{
    TestSink *s = user;
    if (s->reply_len + len < sizeof(s->reply_buf)) {
        memcpy(s->reply_buf + s->reply_len, data, len);
        s->reply_len += len;
        s->reply_buf[s->reply_len] = '\0';
    }
}

static void sink_title(void *user, const char *utf8_title)
{
    TestSink *s = user;
    s->title_calls++;
    size_t n = strlen(utf8_title);
    if (n >= sizeof(s->title_buf))
        n = sizeof(s->title_buf) - 1;
    memcpy(s->title_buf, utf8_title, n);
    s->title_buf[n] = '\0';
}

static Terminal *make_term(int cols, int rows, int sb, TestSink *sink)
{
    TerminalConfig cfg = {
        .columns = cols,
        .rows = rows,
        .scrollback_lines = sb,
        .reply = sink ? sink_reply : NULL,
        .title = sink ? sink_title : NULL,
        .clipboard_write = sink ? sink_clip : NULL,
        .notify = sink ? sink_notify : NULL,
        .user = sink,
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

static void test_controls_and_cursor(void)
{
    Terminal *t = make_term(20, 6, 100, NULL);

    /* BEL ignored, HT 8-col tabs, BS, CR, LF, VT, FF */
    feed_str(t, "A\x07\tB");
    CHECK(cell_cp(t, 0, 0) == 'A');
    CHECK(cell_cp(t, 0, 8) == 'B');

    feed_str(t, "\bC\rD\nE\x0b" "F\x0c" "G");
    CHECK(cell_cp(t, 0, 8) == 'C');
    CHECK(cell_cp(t, 0, 0) == 'D');
    CHECK(cell_cp(t, 1, 1) == 'E');
    CHECK(cell_cp(t, 2, 2) == 'F');
    CHECK(cell_cp(t, 3, 3) == 'G');

    /* CUP, HVP, CUU, CUD, CUF, CUB, CNL, CPL, CHA, VPA */
    feed_str(t, "\x1b[3;5HX");     /* (2,4) */
    CHECK(cell_cp(t, 2, 4) == 'X');
    feed_str(t, "\x1b[2;3fY");     /* (1,2) */
    CHECK(cell_cp(t, 1, 2) == 'Y');
    feed_str(t, "\x1b[1A\x1b[2CZ"); /* (0,5) */
    CHECK(cell_cp(t, 0, 5) == 'Z');
    feed_str(t, "\x1b[2B\x1b[3DW"); /* (2,3) */
    CHECK(cell_cp(t, 2, 3) == 'W');
    feed_str(t, "\x1b[2E!");       /* (4,0) */
    CHECK(cell_cp(t, 4, 0) == '!');
    feed_str(t, "\x1b[3F?");       /* (1,0) */
    CHECK(cell_cp(t, 1, 0) == '?');
    feed_str(t, "\x1b[10G@");      /* (1,9) */
    CHECK(cell_cp(t, 1, 9) == '@');
    feed_str(t, "\x1b[5d#");       /* (4,10) */
    CHECK(cell_cp(t, 4, 10) == '#');

    /* DECSC/DECRC (ESC 7/8) saves/restores cursor AND SGR */
    feed_str(t, "\x1b[2;4H\x1b[1;31m\x1b" "7");
    feed_str(t, "\x1b[5;10H\x1b[0m\x1b" "8" "Q");
    CHECK(cell_cp(t, 1, 3) == 'Q');
    CHECK((cell_at(t, 1, 3)->attributes & TERM_ATTR_BOLD) != 0);
    CHECK(cell_at(t, 1, 3)->foreground == TERM_COLOR_PACK_INDEX(1));

    /* CSI s / CSI u saves/restores cursor position */
    feed_str(t, "\x1b[4;7H\x1b[s\x1b[1;1H\x1b[u" "R");
    CHECK(cell_cp(t, 3, 6) == 'R');

    terminal_destroy(t);
}

static void test_erase_edit_rep_irm_bce(void)
{
    Terminal *t = make_term(12, 4, 100, NULL);

    /* Fill line 0 with abcdefghij */
    feed_str(t, "abcdefghij");
    CHECK(cell_cp(t, 0, 0) == 'a' && cell_cp(t, 0, 9) == 'j');

    /* REP (CSI Ps b) */
    feed_str(t, "\x1b[2;1HZ\x1b[4b");
    for (int c = 0; c < 5; c++)
        CHECK(cell_cp(t, 1, c) == 'Z');
    CHECK(cell_cp(t, 1, 5) == 0);

    /* IRM (CSI 4 h/l) */
    feed_str(t, "\x1b[1;3H\x1b[4h12\x1b[4l");
    CHECK(cell_cp(t, 0, 0) == 'a');
    CHECK(cell_cp(t, 0, 1) == 'b');
    CHECK(cell_cp(t, 0, 2) == '1');
    CHECK(cell_cp(t, 0, 3) == '2');
    CHECK(cell_cp(t, 0, 4) == 'c');
    CHECK(cell_cp(t, 0, 11) == 'j');

    /* ICH & DCH with BCE */
    uint32_t blue_bg = TERM_COLOR_PACK_INDEX(4);
    feed_str(t, "\x1b[44m");
    feed_str(t, "\x1b[1;2H\x1b[2@"); /* insert 2 blanks at col 1 */
    CHECK(cell_cp(t, 0, 1) == 0 && cell_at(t, 0, 1)->background == blue_bg);
    CHECK(cell_cp(t, 0, 2) == 0 && cell_at(t, 0, 2)->background == blue_bg);
    CHECK(cell_cp(t, 0, 3) == 'b');

    feed_str(t, "\x1b[1;2H\x1b[2P"); /* delete 2 at col 1 */
    CHECK(cell_cp(t, 0, 1) == 'b');
    CHECK(cell_cp(t, 0, 10) == 0 && cell_at(t, 0, 10)->background == blue_bg);
    CHECK(cell_cp(t, 0, 11) == 0 && cell_at(t, 0, 11)->background == blue_bg);

    /* ECH with BCE */
    feed_str(t, "\x1b[1;1H\x1b[3X");
    for (int c = 0; c < 3; c++) {
        CHECK(cell_cp(t, 0, c) == 0);
        CHECK(cell_at(t, 0, c)->background == blue_bg);
    }
    CHECK(cell_cp(t, 0, 3) == '2');

    /* EL 0, 1, 2 with BCE */
    uint32_t red_bg = TERM_COLOR_PACK_INDEX(1);
    feed_str(t, "\x1b[0m\x1b[3;1H0123456789");
    feed_str(t, "\x1b[41m\x1b[3;8H\x1b[0K"); /* EL 0 */
    CHECK(cell_cp(t, 2, 6) == '6');
    CHECK(cell_cp(t, 2, 7) == 0 && cell_at(t, 2, 7)->background == red_bg);
    feed_str(t, "\x1b[3;3H\x1b[1K");        /* EL 1 */
    CHECK(cell_cp(t, 2, 2) == 0 && cell_at(t, 2, 2)->background == red_bg);
    CHECK(cell_cp(t, 2, 3) == '3');
    feed_str(t, "\x1b[3;1H\x1b[2K");        /* EL 2 */
    CHECK(cell_cp(t, 2, 3) == 0 && cell_at(t, 2, 3)->background == red_bg);

    /* IL & DL with BCE */
    feed_str(t, "\x1b[0m\x1b[1;1HL0\x1b[2;1HL1\x1b[3;1HL2\x1b[4;1HL3");
    feed_str(t, "\x1b[42m\x1b[2;1H\x1b[1L");
    CHECK(cell_cp(t, 0, 1) == '0');
    CHECK(cell_cp(t, 1, 0) == 0 && cell_at(t, 1, 0)->background == TERM_COLOR_PACK_INDEX(2));
    CHECK(cell_cp(t, 2, 1) == '1');
    CHECK(cell_cp(t, 3, 1) == '2');

    feed_str(t, "\x1b[2;1H\x1b[1M");
    CHECK(cell_cp(t, 1, 1) == '1');
    CHECK(cell_cp(t, 2, 1) == '2');
    CHECK(cell_cp(t, 3, 0) == 0 && cell_at(t, 3, 0)->background == TERM_COLOR_PACK_INDEX(2));

    /* ED 0, 1, 2, 3 (scrollback clear) */
    feed_str(t, "\x1b[0m\x1b[4;1H\n\n\n\n");
    CHECK(terminal_scrollback_count(t) > 0);
    feed_str(t, "\x1b[3J");
    CHECK(terminal_scrollback_count(t) == 0);

    feed_str(t, "\x1b[1;1HAAAA\x1b[2;1HBBBB\x1b[3;1HCCCC\x1b[4;1HDDDD");
    feed_str(t, "\x1b[45m\x1b[2;3H\x1b[0J"); /* ED 0 */
    CHECK(cell_cp(t, 1, 1) == 'B');
    CHECK(cell_cp(t, 1, 2) == 0 && cell_at(t, 1, 2)->background == TERM_COLOR_PACK_INDEX(5));
    CHECK(cell_cp(t, 3, 0) == 0 && cell_at(t, 3, 0)->background == TERM_COLOR_PACK_INDEX(5));

    feed_str(t, "\x1b[0m\x1b[1;1HAAAA\x1b[2;1HBBBB");
    feed_str(t, "\x1b[46m\x1b[2;2H\x1b[1J"); /* ED 1 */
    CHECK(cell_cp(t, 0, 0) == 0 && cell_at(t, 0, 0)->background == TERM_COLOR_PACK_INDEX(6));
    CHECK(cell_cp(t, 1, 1) == 0 && cell_at(t, 1, 1)->background == TERM_COLOR_PACK_INDEX(6));
    CHECK(cell_cp(t, 1, 2) == 'B');

    feed_str(t, "\x1b[43m\x1b[2J");          /* ED 2 */
    CHECK(cell_cp(t, 1, 2) == 0 && cell_at(t, 1, 2)->background == TERM_COLOR_PACK_INDEX(3));

    terminal_destroy(t);
}

static void test_scrolling_and_decstbm(void)
{
    Terminal *t = make_term(10, 5, 100, NULL);

    feed_str(t, "L0\r\nL1\r\nL2\r\nL3\r\nL4");
    /* Scroll region rows 2..4 (1-based) */
    feed_str(t, "\x1b[2;4r");
    int r = -1, c = -1;
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 0);

    /* Move to bottom of region (row 3 zero-based) and IND */
    feed_str(t, "\x1b[4;1H\x1b" "D" "NEW");
    CHECK(cell_cp(t, 0, 1) == '0'); /* outside region untouched */
    CHECK(cell_cp(t, 1, 1) == '2'); /* L2 moved up */
    CHECK(cell_cp(t, 2, 1) == '3');
    CHECK(cell_cp(t, 3, 0) == 'N');
    CHECK(cell_cp(t, 4, 1) == '4'); /* outside region untouched */
    CHECK(terminal_scrollback_count(t) == 0); /* top > 0 does not pollute scrollback */

    /* RI at top of region scrolls region down */
    feed_str(t, "\x1b[2;1H\x1b" "M" "TOP");
    CHECK(cell_cp(t, 1, 0) == 'T');
    CHECK(cell_cp(t, 2, 1) == '2');
    CHECK(cell_cp(t, 3, 1) == '3');
    CHECK(cell_cp(t, 4, 1) == '4');

    /* SU & SD */
    feed_str(t, "\x1b[1S");
    CHECK(cell_cp(t, 1, 1) == '2');
    CHECK(cell_cp(t, 3, 0) == 0);

    feed_str(t, "\x1b[1T");
    CHECK(cell_cp(t, 1, 0) == 0);
    CHECK(cell_cp(t, 2, 1) == '2');

    /* NEL */
    feed_str(t, "\x1b[1;5H\x1b" "E" "Z");
    CHECK(cell_cp(t, 1, 0) == 'Z');

    /* DECOM (?6) */
    feed_str(t, "\x1b[?6h\x1b[1;1H" "O");
    CHECK(cell_cp(t, 1, 0) == 'O'); /* row 1 inside region 2..4 -> abs row 1 */
    feed_str(t, "\x1b[99;1H" "B");
    CHECK(cell_cp(t, 3, 0) == 'B'); /* clamped to scroll_bottom (3) */
    feed_str(t, "\x1b[?6l");

    terminal_destroy(t);
}

static void test_sgr_colors_and_attrs(void)
{
    Terminal *t = make_term(20, 4, 10, NULL);

    /* Bold, underline, inverse, 16-color + bright */
    feed_str(t, "\x1b[1;4;7;31;102mA");
    const TerminalCell *a = cell_at(t, 0, 0);
    CHECK(a->codepoint == 'A');
    CHECK(a->attributes == (TERM_ATTR_BOLD | TERM_ATTR_UNDERLINE | TERM_ATTR_INVERSE));
    CHECK(a->foreground == TERM_COLOR_PACK_INDEX(1));
    CHECK(a->background == TERM_COLOR_PACK_INDEX(10));

    /* Turn off bold/underline/inverse individually */
    feed_str(t, "\x1b[22;24;27;39;49mB");
    const TerminalCell *b = cell_at(t, 0, 1);
    CHECK(b->attributes == 0);
    CHECK(b->foreground == TERM_COLOR_DEFAULT);
    CHECK(b->background == TERM_COLOR_DEFAULT);

    /* 256-color semicolon and colon forms */
    feed_str(t, "\x1b[38;5;200;48;5;17mC");
    CHECK(cell_at(t, 0, 2)->foreground == TERM_COLOR_PACK_INDEX(200));
    CHECK(cell_at(t, 0, 2)->background == TERM_COLOR_PACK_INDEX(17));

    feed_str(t, "\x1b[38:5:123;48:5:234mD");
    CHECK(cell_at(t, 0, 3)->foreground == TERM_COLOR_PACK_INDEX(123));
    CHECK(cell_at(t, 0, 3)->background == TERM_COLOR_PACK_INDEX(234));

    /* RGB semicolon and colon forms (both with and without colorspace slot) */
    feed_str(t, "\x1b[38;2;10;20;30;48;2;40;50;60mE");
    CHECK(cell_at(t, 0, 4)->foreground == TERM_COLOR_PACK_RGB(10, 20, 30));
    CHECK(cell_at(t, 0, 4)->background == TERM_COLOR_PACK_RGB(40, 50, 60));

    feed_str(t, "\x1b[38:2::111:122:133;48:2:0:1:2:3mF");
    CHECK(cell_at(t, 0, 5)->foreground == TERM_COLOR_PACK_RGB(111, 122, 133));
    CHECK(cell_at(t, 0, 5)->background == TERM_COLOR_PACK_RGB(1, 2, 3));

    feed_str(t, "\x1b[38:2:9:8:7mG");
    CHECK(cell_at(t, 0, 6)->foreground == TERM_COLOR_PACK_RGB(9, 8, 7));

    terminal_destroy(t);
}

static void test_modes_alt_screen_charsets_replies(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(10, 4, 50, &sink);

    CHECK(terminal_cursor_visible(t) == true);
    CHECK(terminal_app_cursor_keys(t) == false);
    CHECK(terminal_bracketed_paste(t) == false);
    CHECK(terminal_alt_screen(t) == false);

    feed_str(t, "\x1b[?1h\x1b[?25l\x1b[?2004h");
    CHECK(terminal_app_cursor_keys(t) == true);
    CHECK(terminal_cursor_visible(t) == false);
    CHECK(terminal_bracketed_paste(t) == true);

    feed_str(t, "\x1b[?1l\x1b[?25h\x1b[?2004l");
    CHECK(terminal_app_cursor_keys(t) == false);
    CHECK(terminal_cursor_visible(t) == true);
    CHECK(terminal_bracketed_paste(t) == false);

    /* Alternate screen ?1049 with implicit save/restore & no scrollback */
    feed_str(t, "PRIM\r\n\r\n\r\n\r\n\r\nEND");
    int sb_before = terminal_scrollback_count(t);
    CHECK(sb_before > 0);
    int pr = 0, pc = 0;
    terminal_cursor_pos(t, &pr, &pc);

    feed_str(t, "\x1b[?1049h");
    CHECK(terminal_alt_screen(t) == true);
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(cell_cp(t, 0, 0) == 0);
    feed_str(t, "ALT\r\n\r\n\r\n\r\n\r\nX");
    CHECK(terminal_scrollback_count(t) == 0);

    feed_str(t, "\x1b[?1049l");
    CHECK(terminal_alt_screen(t) == false);
    CHECK(terminal_scrollback_count(t) == sb_before);
    CHECK(cell_cp(t, 3, 0) == 'E');
    int pr2 = 0, pc2 = 0;
    terminal_cursor_pos(t, &pr2, &pc2);
    CHECK(pr == pr2 && pc == pc2);

    /* Charsets: ESC ( 0 / B, ESC ) 0 + SO / SI */
    feed_str(t, "\x1b[2J\x1b[1;1H\x1b(0" "lqkxmj" "\x1b(B" "A");
    CHECK(cell_cp(t, 0, 0) == 0x250Cu);
    CHECK(cell_cp(t, 0, 1) == 0x2500u);
    CHECK(cell_cp(t, 0, 2) == 0x2510u);
    CHECK(cell_cp(t, 0, 3) == 0x2502u);
    CHECK(cell_cp(t, 0, 4) == 0x2514u);
    CHECK(cell_cp(t, 0, 5) == 0x2518u);
    CHECK(cell_cp(t, 0, 6) == 'A');

    feed_str(t, "\x1b)0\x0e" "q" "\x0f" "q");
    CHECK(cell_cp(t, 0, 7) == 0x2500u);
    CHECK(cell_cp(t, 0, 8) == 'q');

    /* Keypad & window ops safely ignored */
    sink.reply_len = 0;
    feed_str(t, "\x1b=\x1b>\x1b[22;0t\x1b[23;0t");
    CHECK(sink.reply_len == 0);

    /* Replies: DSR 5, DSR 6, primary DA */
    feed_str(t, "\x1b[2;4H\x1b[5n");
    CHECK(strcmp(sink.reply_buf, "\x1b[0n") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b[6n");
    CHECK(strcmp(sink.reply_buf, "\x1b[2;4R") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b[c");
    CHECK(strcmp(sink.reply_buf, "\x1b[?62;c") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b[0c");
    CHECK(strcmp(sink.reply_buf, "\x1b[?62;c") == 0);

    terminal_destroy(t);
}

static void test_osc_titles_and_sanitization(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(20, 4, 10, &sink);

    /* OSC 0 with BEL and Persian UTF-8 bytes inside 0x80..0x9F */
    const char *persian = "سلام منوچهر و یوسف";
    char osc[256];
    snprintf(osc, sizeof(osc), "\x1b]0;%s\x07", persian);
    feed_str(t, osc);
    CHECK(sink.title_calls == 1);
    CHECK(strcmp(sink.title_buf, persian) == 0);

    /* OSC 2 with ST terminator and C0/DEL/UTF-8 C1 stripping */
    feed_str(t, "\x1b]2;Hi\x01\x7f\xc2\x85\xc2\x9b" "World\x1b\\");
    CHECK(sink.title_calls == 2);
    CHECK(strcmp(sink.title_buf, "HiWorld") == 0);

    /* OSC 1 ignored */
    feed_str(t, "\x1b]1;Ignored\x07");
    CHECK(sink.title_calls == 2);

    /* Cap at 512 bytes without splitting multibyte UTF-8 */
    uint8_t long_osc[800];
    size_t pos = 0;
    long_osc[pos++] = 0x1b;
    long_osc[pos++] = ']';
    long_osc[pos++] = '2';
    long_osc[pos++] = ';';
    /* Fill with 2-byte Persian letter 'م' (0xD9 0x85) */
    for (int i = 0; i < 300; i++) {
        long_osc[pos++] = 0xD9;
        long_osc[pos++] = 0x85;
    }
    long_osc[pos++] = 0x07;
    terminal_feed(t, long_osc, pos);
    CHECK(sink.title_calls == 3);
    CHECK(strlen(sink.title_buf) == TERM_MAX_TITLE_BYTES);
    CHECK((uint8_t)sink.title_buf[TERM_MAX_TITLE_BYTES - 2] == 0xD9);
    CHECK((uint8_t)sink.title_buf[TERM_MAX_TITLE_BYTES - 1] == 0x85);

    terminal_destroy(t);
}

static void test_wide_combining_and_selection(void)
{
    Terminal *t = make_term(6, 4, 20, NULL);

    /* wcwidth wrapper handles < 0 safely */
    CHECK(terminal_char_width(0x0001u) < 0);
    CHECK(terminal_char_width(0x007Fu) < 0);
    CHECK(terminal_char_width(0x0085u) < 0);
    CHECK(terminal_char_width('A') == 1);
    CHECK(terminal_char_width(0x0301u) == 0);  /* combining acute */
    CHECK(terminal_char_width(0x4E2Du) == 2);  /* 中 */

    /* Stray combining mark ignored */
    feed_str(t, "\xcc\x81"); /* U+0301 at col 0 */
    CHECK(cell_cp(t, 0, 0) == 0);

    /* Combining marks attach to base cell (max 2) */
    feed_str(t, "e\xcc\x81\xcc\x82\xcc\x83");
    CHECK(cell_cp(t, 0, 0) == 'e');
    CHECK(cell_at(t, 0, 0)->combining[0] == 0x0301u);
    CHECK(cell_at(t, 0, 0)->combining[1] == 0x0302u);

    /* Combining mark attaches to first cell of wide char, not continuation */
    feed_str(t, "\xe4\xb8\xad\xcc\x81"); /* 中 + U+0301 */
    CHECK(cell_cp(t, 0, 1) == 0x4E2Du);
    CHECK(cell_at(t, 0, 1)->width == 2);
    CHECK(cell_at(t, 0, 1)->combining[0] == 0x0301u);
    CHECK(cell_at(t, 0, 2)->width == 0);
    CHECK(cell_at(t, 0, 2)->combining[0] == 0);

    /* Overwriting right half of wide char clears both halves */
    feed_str(t, "\x1b[1;3H" "X");
    CHECK(cell_cp(t, 0, 1) == 0 && cell_at(t, 0, 1)->width == 1);
    CHECK(cell_cp(t, 0, 2) == 'X');

    /* Overwriting left half of wide char clears both halves */
    feed_str(t, "\x1b[2;1H\xe4\xb8\xad\x1b[2;1H" "Y");
    CHECK(cell_cp(t, 1, 0) == 'Y');
    CHECK(cell_cp(t, 1, 1) == 0 && cell_at(t, 1, 1)->width == 1);

    /* Wide char at last column wraps under DECAWM */
    feed_str(t, "\x1b[3;6H\xe4\xb8\xad");
    CHECK(cell_cp(t, 2, 5) == 0);
    CHECK(terminal_screen(t)->lines[2].wrapped == true);
    CHECK(cell_cp(t, 3, 0) == 0x4E2Du);
    CHECK(cell_at(t, 3, 0)->width == 2);
    CHECK(cell_at(t, 3, 1)->width == 0);

    /* Deferred pending wrap (DECAWM) */
    feed_str(t, "\x1b[2J\x1b[1;1H123456");
    CHECK(terminal_screen(t)->pending_wrap == true);
    CHECK(terminal_screen(t)->cursor_row == 0);
    CHECK(terminal_screen(t)->cursor_col == 5);
    feed_str(t, "7");
    CHECK(terminal_screen(t)->pending_wrap == false);
    CHECK(terminal_screen(t)->lines[0].wrapped == true);
    CHECK(cell_cp(t, 1, 0) == '7');

    /* Selection text extraction: soft-wrap joined, trailing empty trimmed, explicit space kept */
    feed_str(t, "\x1b[3;1Hhi "); /* explicit trailing space at col 2 */
    char *txt = terminal_extract_text(t, 0, 0, 2, 5);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "1234567\nhi ") == 0);
    free(txt);

    /* Selection with wide char & combining mark skips width==0 */
    feed_str(t, "\x1b[2J\x1b[1;1He\xcc\x81\xe4\xb8\xadZ");
    txt = terminal_extract_text(t, 0, 0, 0, 5);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "e\xcc\x81\xe4\xb8\xadZ") == 0);
    free(txt);

    /* Reversed selection endpoints are normalized */
    txt = terminal_extract_text(t, 0, 3, 0, 0);
    CHECK(txt != NULL);
    CHECK(strcmp(txt, "e\xcc\x81\xe4\xb8\xadZ") == 0);
    free(txt);

    terminal_destroy(t);
}

static void test_scrollback_ring_and_resize(void)
{
    Terminal *t = make_term(6, 2, 5, NULL);

    for (int i = 0; i < 12; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), "L%02d\r\n", i);
        feed_str(t, buf);
    }

    /* Cap is 5; oldest retained should be L06 */
    CHECK(terminal_scrollback_count(t) == 5);
    const TerminalLine *oldest = terminal_get_line(t, 5, 0);
    CHECK(oldest != NULL);
    CHECK(oldest->cells[0].codepoint == 'L');
    CHECK(oldest->cells[1].codepoint == '0');
    CHECK(oldest->cells[2].codepoint == '6');

    /* Resize narrower reflows wide char cleanly onto next line on primary screen */
    feed_str(t, "\x1b[2J\x1b[3J\x1b[1;1Haa\xe4\xb8\xad"); /* cols 0,1='a', cols 2,3=中 */
    CHECK(terminal_resize(t, 3, 3) == true);
    CHECK(cell_cp(t, 0, 0) == 'a');
    CHECK(cell_cp(t, 0, 1) == 'a');
    CHECK(cell_cp(t, 0, 2) == 0);
    CHECK(cell_at(t, 0, 2)->width == 1);
    CHECK(terminal_screen(t)->lines[0].wrapped == true);
    CHECK(cell_cp(t, 1, 0) == 0x4E2Du);
    CHECK(cell_at(t, 1, 0)->width == 2);
    CHECK(cell_at(t, 1, 1)->width == 0);

    /* Alternate screen keeps truncate/pad resize (cuts wide char cleanly at boundary) */
    feed_str(t, "\x1b[?1049h\x1b[1;1Ha\xe4\xb8\xad"); /* col 0='a', cols 1,2=中 */
    CHECK(terminal_resize(t, 2, 3) == true);
    CHECK(cell_cp(t, 0, 0) == 'a');
    CHECK(cell_cp(t, 0, 1) == 0);
    CHECK(cell_at(t, 0, 1)->width == 1);
    CHECK(terminal_screen(t)->lines[0].wrapped == false);
    feed_str(t, "\x1b[?1049l");

    /* Resize wider pads cleanly */
    CHECK(terminal_resize(t, 8, 4) == true);
    CHECK(terminal_screen(t)->columns == 8);
    CHECK(terminal_screen(t)->rows == 4);
    CHECK(cell_cp(t, 0, 7) == 0);

    /* Dirty flag clearing */
    terminal_clear_dirty(t);
    for (int r = 0; r < terminal_screen(t)->rows; r++)
        CHECK(terminal_screen(t)->lines[r].dirty == false);

    uint64_t g0 = terminal_generation(t);
    feed_str(t, "x");
    CHECK(terminal_generation(t) > g0);
    CHECK(terminal_screen(t)->lines[0].dirty == true);

    terminal_destroy(t);
}

static bool screens_equal(const Terminal *a, const Terminal *b,
                          const TestSink *sa, const TestSink *sb)
{
    const TerminalScreen *xa = terminal_screen(a);
    const TerminalScreen *xb = terminal_screen(b);
    if (xa->columns != xb->columns || xa->rows != xb->rows) return false;
    if (xa->cursor_row != xb->cursor_row || xa->cursor_col != xb->cursor_col) return false;
    if (xa->cursor_visible != xb->cursor_visible) return false;
    if (xa->app_cursor_keys != xb->app_cursor_keys) return false;
    if (xa->bracketed_paste != xb->bracketed_paste) return false;
    if (xa->alt_screen != xb->alt_screen) return false;
    if (xa->pending_wrap != xb->pending_wrap) return false;
    if (terminal_scrollback_count(a) != terminal_scrollback_count(b)) return false;

    for (int r = 0; r < xa->rows; r++) {
        if (xa->lines[r].wrapped != xb->lines[r].wrapped) return false;
        if (memcmp(xa->lines[r].cells, xb->lines[r].cells,
                   (size_t)xa->columns * sizeof(TerminalCell)) != 0)
            return false;
    }

    if (sa->reply_len != sb->reply_len) return false;
    if (memcmp(sa->reply_buf, sb->reply_buf, sa->reply_len) != 0) return false;
    if (sa->title_calls != sb->title_calls) return false;
    if (strcmp(sa->title_buf, sb->title_buf) != 0) return false;
    return true;
}

static void test_split_byte_determinism(void)
{
    const char *stream =
        "\x1b]0;سلام منوچهر و یوسف\x07"
        "\x1b[1;38:2::10:200:50;44m"
        "Hi e\xcc\x81 \xe4\xb8\xad"
        "\x1b[4h!\x1b[4l"
        "Z\x1b[3b"
        "\x1b(0lqk\x1b(B"
        "\x1b[?2004h\x1b[?1h"
        "\x1b[5n\x1b[6n\x1b[c"
        "\r\n\x1b[2K\x1b]2;Done\x1b\\";
    size_t len = strlen(stream);

    TestSink ref_sink = {0};
    Terminal *ref = make_term(12, 4, 20, &ref_sink);
    terminal_feed(ref, (const uint8_t *)stream, len);

    /* 1 byte at a time */
    TestSink one_sink = {0};
    Terminal *one = make_term(12, 4, 20, &one_sink);
    for (size_t i = 0; i < len; i++)
        terminal_feed(one, (const uint8_t *)stream + i, 1);
    CHECK(screens_equal(ref, one, &ref_sink, &one_sink));
    terminal_destroy(one);

    /* Every 2-part split point */
    for (size_t split = 0; split <= len; split++) {
        TestSink s = {0};
        Terminal *t = make_term(12, 4, 20, &s);
        terminal_feed(t, (const uint8_t *)stream, split);
        terminal_feed(t, (const uint8_t *)stream + split, len - split);
        CHECK(screens_equal(ref, t, &ref_sink, &s));
        terminal_destroy(t);
    }

    terminal_destroy(ref);
}

static void test_v02_protocol_and_modes(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(24, 6, 50, &sink);

    /* DECSCUSR (CSI Ps SP q) */
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BLOCK);
    CHECK(terminal_screen(t)->cursor_style == TERM_CURSOR_BLOCK);
    feed_str(t, "\x1b[0 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BLOCK_BLINK);
    feed_str(t, "\x1b[2 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BLOCK);
    feed_str(t, "\x1b[3 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_UNDERLINE_BLINK);
    feed_str(t, "\x1b[4 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_UNDERLINE);
    feed_str(t, "\x1b[5 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BAR_BLINK);
    feed_str(t, "\x1b[6 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BAR);
    CHECK(terminal_screen(t)->cursor_style == TERM_CURSOR_BAR);
    /* Out-of-range value ignored */
    feed_str(t, "\x1b[99 q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BAR);
    /* Omitted param -> 0 -> block blink */
    feed_str(t, "\x1b[ q");
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BLOCK_BLINK);

    /* SGR extras: dim, italic, blink, hidden, strikethrough & 22..29 off */
    feed_str(t, "\x1b[0m\x1b[1;2;3;4;5;7;8;9mA");
    CHECK(cell_at(t, 0, 0)->attributes ==
          (TERM_ATTR_BOLD | TERM_ATTR_DIM | TERM_ATTR_ITALIC |
           TERM_ATTR_UNDERLINE | TERM_ATTR_BLINK | TERM_ATTR_INVERSE |
           TERM_ATTR_HIDDEN | TERM_ATTR_STRIKETHROUGH));
    feed_str(t, "\x1b[22mB"); /* clears BOTH bold and dim */
    CHECK((cell_at(t, 0, 1)->attributes & (TERM_ATTR_BOLD | TERM_ATTR_DIM)) == 0);
    CHECK((cell_at(t, 0, 1)->attributes & TERM_ATTR_ITALIC) != 0);
    feed_str(t, "\x1b[23;25;28;29mC");
    CHECK(cell_at(t, 0, 2)->attributes == (TERM_ATTR_UNDERLINE | TERM_ATTR_INVERSE));
    feed_str(t, "\x1b[24;27mD");
    CHECK(cell_at(t, 0, 3)->attributes == 0);

    /* Programmable tab stops: TBC 3, HTS, HT, CHT, CBT, TBC 0 */
    int r = -1, c = -1;
    feed_str(t, "\x1b[3g");            /* clear all tabs */
    feed_str(t, "\x1b[1;5H\x1bH");     /* tab stop at col 4 */
    feed_str(t, "\x1b[1;11H\x1bH");    /* tab stop at col 10 */
    feed_str(t, "\x1b[1;1H\t");        /* HT -> col 4 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 4);
    feed_str(t, "\t");                 /* HT -> col 10 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 10);
    feed_str(t, "\x1b[2Z");            /* CBT 2 -> col 4 -> col 0 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 0);
    feed_str(t, "\x1b[2I");            /* CHT 2 -> col 4 -> col 10 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 10);
    feed_str(t, "\x1b[1;5H\x1b[0g");   /* clear tab stop at col 4 */
    feed_str(t, "\x1b[1;1H\t");        /* HT -> skips 4, lands at 10 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 10);

    /* HPA (`), HPR (a), VPR (e) */
    feed_str(t, "\x1b[1;1H\x1b[8`");   /* col 7 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 7);
    feed_str(t, "\x1b[5a");            /* col 12 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 12);
    feed_str(t, "\x1b[3e");            /* row 3 */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 3 && c == 12);

    /* Mouse modes (?9, ?1000, ?1002, ?1003, ?1006), focus (?1004), sync (?2026) */
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_NONE);
    CHECK(terminal_mouse_sgr(t) == false);
    CHECK(terminal_focus_events(t) == false);
    CHECK(terminal_sync_output(t) == false);

    feed_str(t, "\x1b[?9h");
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_X10);
    feed_str(t, "\x1b[?1000h");
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_NORMAL);
    /* Disabling ?9 while ?1000 is active must NOT disable ?1000 */
    feed_str(t, "\x1b[?9l");
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_NORMAL);
    feed_str(t, "\x1b[?1002h");
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_BUTTON);
    feed_str(t, "\x1b[?1003h\x1b[?1006h");
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_ANY);
    CHECK(terminal_mouse_sgr(t) == true);
    CHECK(terminal_screen(t)->mouse_mode == TERM_MOUSE_ANY);
    CHECK(terminal_screen(t)->mouse_sgr == true);
    feed_str(t, "\x1b[?1003l\x1b[?1006l");
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_NONE);
    CHECK(terminal_mouse_sgr(t) == false);

    feed_str(t, "\x1b[?1004h");
    CHECK(terminal_focus_events(t) == true);
    CHECK(terminal_screen(t)->focus_events == true);
    feed_str(t, "\x1b[?1004l");
    CHECK(terminal_focus_events(t) == false);

    feed_str(t, "\x1b[?2026h");
    CHECK(terminal_sync_output(t) == true);
    CHECK(terminal_screen(t)->sync_output == true);
    uint64_t g_bsu = terminal_generation(t);
    feed_str(t, "\x1b[?2026l");
    CHECK(terminal_sync_output(t) == false);
    CHECK(terminal_generation(t) > g_bsu);

    /* Secondary DA (CSI > c) & XTVERSION (CSI > 0 q) */
    sink.reply_len = 0;
    feed_str(t, "\x1b[>c");
    CHECK(strcmp(sink.reply_buf, "\x1b[>0;10;1c") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b[>0c");
    CHECK(strcmp(sink.reply_buf, "\x1b[>0;10;1c") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b[>0q");
    CHECK(strcmp(sink.reply_buf, "\x1bP>|terminal 0.8.0\x1b\\") == 0);

    /* DECALN (ESC # 8) */
    feed_str(t, "\x1b[2;4r\x1b[3;5H\x1b#8");
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 0);
    for (int row = 0; row < 6; row++) {
        for (int col = 0; col < 24; col++)
            CHECK(cell_cp(t, row, col) == 'E');
        CHECK(terminal_screen(t)->lines[row].wrapped == false);
    }

    /* DECSTR (CSI ! p) resets modes/SGR/margins while keeping content */
    feed_str(t, "\x1b[?25l\x1b[?6h\x1b[1;3;31m\x1b[?2026h\x1b[2;5r");
    feed_str(t, "\x1b[!p");
    CHECK(terminal_cursor_visible(t) == true);
    CHECK(terminal_sync_output(t) == false);
    CHECK(cell_cp(t, 0, 0) == 'E'); /* screen preserved */
    feed_str(t, "\x1b[1;1HX");
    CHECK(cell_at(t, 0, 0)->attributes == 0);
    CHECK(cell_at(t, 0, 0)->foreground == TERM_COLOR_DEFAULT);

    /* RIS (ESC c) full reset clears screen, scrollback, modes, cursor style, tab stops */
    feed_str(t, "\x1b[?1003h\x1b[?1006h\x1b[?1004h\x1b[?2026h\x1b[5 q\x1b[3g");
    feed_str(t, "\r\n\r\n\r\n\r\n\r\n\r\n\r\n");
    CHECK(terminal_scrollback_count(t) > 0);
    feed_str(t, "\x1b" "c");
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(terminal_mouse_mode(t) == TERM_MOUSE_NONE);
    CHECK(terminal_mouse_sgr(t) == false);
    CHECK(terminal_focus_events(t) == false);
    CHECK(terminal_sync_output(t) == false);
    CHECK(terminal_cursor_style(t) == TERM_CURSOR_BLOCK);
    CHECK(cell_cp(t, 0, 0) == 0);
    /* Default 8-col tab stop restored */
    feed_str(t, "\t");
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 8);

    terminal_destroy(t);
}

static void test_v04_features(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(24, 6, 50, &sink);

    /* 1. Kitty Keyboard Protocol: push/pop/query/set/OR/AND-NOT + alt isolation */
    CHECK(terminal_kitty_kbd_flags(t) == 0u);
    feed_str(t, "\x1b[>1u");
    CHECK(terminal_kitty_kbd_flags(t) == 1u);
    CHECK(terminal_screen(t)->kitty_kbd_flags == 1u);
    feed_str(t, "\x1b[>3u");
    CHECK(terminal_kitty_kbd_flags(t) == 3u);
    feed_str(t, "\x1b[=4;2u"); /* OR 4 -> 7 */
    CHECK(terminal_kitty_kbd_flags(t) == 7u);
    feed_str(t, "\x1b[=1;3u"); /* AND-NOT 1 -> 6 */
    CHECK(terminal_kitty_kbd_flags(t) == 6u);
    sink.reply_len = 0;
    feed_str(t, "\x1b[?u");
    CHECK(strcmp(sink.reply_buf, "\x1b[?6u") == 0);
    /* Alt screen has independent stack */
    feed_str(t, "\x1b[?1049h");
    CHECK(terminal_kitty_kbd_flags(t) == 0u);
    feed_str(t, "\x1b[>9u");
    CHECK(terminal_kitty_kbd_flags(t) == 9u);
    feed_str(t, "\x1b[?1049l");
    CHECK(terminal_kitty_kbd_flags(t) == 6u);
    feed_str(t, "\x1b[<1u");
    CHECK(terminal_kitty_kbd_flags(t) == 1u);
    /* Stack overflow drops oldest entry */
    for (int i = 10; i < 20; i++) {
        char seq[32];
        snprintf(seq, sizeof(seq), "\x1b[>%du", i);
        feed_str(t, seq);
    }
    CHECK(terminal_kitty_kbd_flags(t) == 19u);
    /* DECSTR clears active screen kbd stack */
    feed_str(t, "\x1b[!p");
    CHECK(terminal_kitty_kbd_flags(t) == 0u);

    /* 2. Undercurl & colored underlines (SGR 4:0..5, 58, 59) */
    feed_str(t, "\x1b[2J\x1b[1;1H\x1b[4:3;58;2;255;0;128mA\x1b[4:2;58:5:42mB\x1b[4:0;59mC\x1b[4:5;58:2::1:2:3mD\x1b[24mE");
    CHECK(cell_at(t, 0, 0)->underline_style == TERM_ULINE_CURLY);
    CHECK(cell_at(t, 0, 0)->underline_color == TERM_COLOR_PACK_RGB(255, 0, 128));
    CHECK((cell_at(t, 0, 0)->attributes & TERM_ATTR_UNDERLINE) != 0);
    CHECK(cell_at(t, 0, 1)->underline_style == TERM_ULINE_DOUBLE);
    CHECK(cell_at(t, 0, 1)->underline_color == TERM_COLOR_PACK_INDEX(42));
    CHECK(cell_at(t, 0, 2)->underline_style == TERM_ULINE_NONE);
    CHECK(cell_at(t, 0, 2)->underline_color == TERM_COLOR_DEFAULT);
    CHECK((cell_at(t, 0, 2)->attributes & TERM_ATTR_UNDERLINE) == 0);
    CHECK(cell_at(t, 0, 3)->underline_style == TERM_ULINE_DASHED);
    CHECK(cell_at(t, 0, 3)->underline_color == TERM_COLOR_PACK_RGB(1, 2, 3));
    CHECK(cell_at(t, 0, 4)->underline_style == TERM_ULINE_NONE);

    /* 3. OSC 8 Hyperlinks (allowlist, dedup, control strip, DECSC/DECRC) */
    feed_str(t, "\x1b[0m\x1b[2;1H\x1b]8;;https://example.com\x07link1\x1b]8;;\x07");
    uint16_t hid = cell_at(t, 1, 0)->hyperlink_id;
    CHECK(hid != 0);
    CHECK(strcmp(terminal_hyperlink_uri(t, hid), "https://example.com") == 0);
    CHECK(cell_at(t, 1, 5)->hyperlink_id == 0);
    /* Dedup */
    feed_str(t, "\x1b]8;;https://example.com\x07link2\x1b]8;;\x07");
    CHECK(cell_at(t, 1, 5)->hyperlink_id == hid);
    /* Reject disallowed scheme */
    feed_str(t, "\x1b]8;;javascript:alert(1)\x07" "bad\x1b]8;;\x07");
    CHECK(cell_at(t, 1, 10)->hyperlink_id == 0);
    /* Valid mailto and file schemes */
    feed_str(t, "\x1b]8;;mailto:a@b.com\x07m\x1b]8;;file:///tmp/x\x07" "f\x1b]8;;\x07");
    CHECK(cell_at(t, 1, 13)->hyperlink_id != 0);
    CHECK(cell_at(t, 1, 14)->hyperlink_id != 0);
    CHECK(terminal_hyperlink_uri(t, 9999) == NULL);

    /* 4. OSC 10/11/12 dynamic color queries */
    terminal_set_default_colors(t, 0x112233u, 0x445566u, 0xABCDEFu);
    sink.reply_len = 0;
    feed_str(t, "\x1b]10;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]10;rgb:1111/2222/3333\x1b\\") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b]11;?\x1b\\");
    CHECK(strcmp(sink.reply_buf, "\x1b]11;rgb:4444/5555/6666\x1b\\") == 0);
    sink.reply_len = 0;
    feed_str(t, "\x1b]12;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]12;rgb:abab/cdcd/efef\x1b\\") == 0);

    /* 5. OSC 52 clipboard write (valid, whitespace, read ignored, malformed rejected) */
    sink.clip_calls = 0;
    feed_str(t, "\x1b]52;c;?\x07"); /* read query ignored */
    CHECK(sink.clip_calls == 0);
    feed_str(t, "\x1b]52;c;not!valid\x07"); /* malformed rejected */
    CHECK(sink.clip_calls == 0);
    feed_str(t, "\x1b]52;c;SGVs bG8=\x07"); /* "Hello" with whitespace */
    CHECK(sink.clip_calls == 1);
    CHECK(sink.clip_len == 5u && strcmp(sink.clip_buf, "Hello") == 0);
    feed_str(t, "\x1b]52;c;\x07"); /* empty clears */
    CHECK(sink.clip_calls == 2 && sink.clip_len == 0u);

    /* 6. OSC 133 shell integration & prompt jumping */
    feed_str(t, "\x1b[2J\x1b[3J\x1b[1;1H");
    feed_str(t, "\x1b]133;A\x07$ \x1b]133;B\x07ls\r\n");
    feed_str(t, "\x1b]133;C\x07");
    CHECK(terminal_command_running(t) == true);
    feed_str(t, "file1.txt\r\nfile2.txt\r\n");
    feed_str(t, "\x1b]133;D;42\x07");
    CHECK(terminal_command_running(t) == false);
    CHECK(terminal_last_exit_code(t) == 42);
    feed_str(t, "\x1b]133;A\x07$ \x1b]133;B\x07" "echo Hi\r\n");
    feed_str(t, "\x1b]133;C\x07Hi\r\n\x1b]133;D;0\x07");
    int p1 = terminal_find_prompt_row(t, 100, -1);
    CHECK(p1 >= 0);
    int p0 = terminal_find_prompt_row(t, p1, -1);
    CHECK(p0 == 0);
    CHECK(terminal_find_prompt_row(t, p0, -1) == -1);
    CHECK(terminal_find_prompt_row(t, p0, 1) == p1);

    /* 7. Scrollback search (case-sensitive & insensitive, wide char, cap) */
    TerminalSearchMatch matches[8];
    size_t n = terminal_search(t, "file", true, matches, 8);
    CHECK(n == 2u);
    CHECK(matches[0].col == 0 && matches[0].len == 4);
    n = terminal_search(t, "FILE", false, matches, 8);
    CHECK(n == 2u);
    n = terminal_search(t, "FILE", true, matches, 8);
    CHECK(n == 0u);
    n = terminal_search(t, "file", true, matches, 1);
    CHECK(n == 2u); /* returns total count */
    CHECK(terminal_search(t, "", true, matches, 8) == 0u);

    /* 8. Kitty Graphics APC wiring (query + RGB transmit/display + RIS reset) */
    const TerminalGraphics *g = terminal_graphics(t);
    CHECK(g != NULL);
    sink.reply_len = 0;
    feed_str(t, "\x1b_Gi=7,a=q,s=1,v=1,f=24;////\x1b\\");
    CHECK(strstr(sink.reply_buf, "Gi=7;OK") != NULL);
    feed_str(t, "\x1b_Gi=7,a=T,s=1,v=1,f=24,C=1;////\x1b\\");
    CHECK(gfx_placement_count(g) == 1u);
    CHECK(gfx_find_image(g, 7u) != NULL);
    feed_str(t, "\x1b" "c"); /* RIS resets graphics & hyperlinks */
    CHECK(gfx_placement_count(g) == 0u);
    CHECK(gfx_find_image(g, 7u) == NULL);
    CHECK(terminal_hyperlink_uri(t, hid) == NULL);

    terminal_destroy(t);
}

static void check_decrqm(Terminal *t, TestSink *sink, const char *query, const char *expected)
{
    sink->reply_len = 0;
    sink->reply_buf[0] = '\0';
    feed_str(t, query);
    if (strcmp(sink->reply_buf, expected) != 0) {
        fprintf(stderr, "DECRQM %s: got '%s', expected '%s'\n",
                query + 2, sink->reply_buf + 2, expected + 2);
        exit(1);
    }
}

static void test_v05_features(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(24, 6, 50, &sink);

    /* 1. Initial states */
    CHECK(strcmp(terminal_cwd(t), "") == 0);
    CHECK(terminal_bell_count(t) == 0u);
    CHECK(terminal_reverse_video(t) == false);
    CHECK(terminal_screen(t)->reverse_video == false);
    CHECK(terminal_cwd(NULL)[0] == '\0');
    CHECK(terminal_bell_count(NULL) == 0u);
    CHECK(terminal_reverse_video(NULL) == false);

    /* 2. DECRQM defaults */
    check_decrqm(t, &sink, "\x1b[?1$p",    "\x1b[?1;2$y");
    check_decrqm(t, &sink, "\x1b[?5$p",    "\x1b[?5;2$y");
    check_decrqm(t, &sink, "\x1b[?6$p",    "\x1b[?6;2$y");
    check_decrqm(t, &sink, "\x1b[?7$p",    "\x1b[?7;1$y");
    check_decrqm(t, &sink, "\x1b[?9$p",    "\x1b[?9;2$y");
    check_decrqm(t, &sink, "\x1b[?25$p",   "\x1b[?25;1$y");
    check_decrqm(t, &sink, "\x1b[?1000$p", "\x1b[?1000;2$y");
    check_decrqm(t, &sink, "\x1b[?1002$p", "\x1b[?1002;2$y");
    check_decrqm(t, &sink, "\x1b[?1003$p", "\x1b[?1003;2$y");
    check_decrqm(t, &sink, "\x1b[?1004$p", "\x1b[?1004;2$y");
    check_decrqm(t, &sink, "\x1b[?1006$p", "\x1b[?1006;2$y");
    check_decrqm(t, &sink, "\x1b[?1049$p", "\x1b[?1049;2$y");
    check_decrqm(t, &sink, "\x1b[?2004$p", "\x1b[?2004;2$y");
    check_decrqm(t, &sink, "\x1b[?2026$p", "\x1b[?2026;2$y");
    check_decrqm(t, &sink, "\x1b[?9999$p", "\x1b[?9999;0$y");
    check_decrqm(t, &sink, "\x1b[4$p",     "\x1b[4;2$y");
    check_decrqm(t, &sink, "\x1b[99$p",    "\x1b[99;0$y");

    /* Toggle all supported modes and re-query */
    feed_str(t, "\x1b[?1h\x1b[?5h\x1b[?6h\x1b[?7l\x1b[?25l"
                "\x1b[?9h\x1b[?1004h\x1b[?1006h\x1b[?1049h\x1b[?6h"
                "\x1b[?2004h\x1b[?2026h\x1b[4h");
    CHECK(terminal_reverse_video(t) == true);
    CHECK(terminal_screen(t)->reverse_video == true);

    check_decrqm(t, &sink, "\x1b[?1$p",    "\x1b[?1;1$y");
    check_decrqm(t, &sink, "\x1b[?5$p",    "\x1b[?5;1$y");
    check_decrqm(t, &sink, "\x1b[?6$p",    "\x1b[?6;1$y");
    check_decrqm(t, &sink, "\x1b[?7$p",    "\x1b[?7;2$y");
    check_decrqm(t, &sink, "\x1b[?9$p",    "\x1b[?9;1$y");
    check_decrqm(t, &sink, "\x1b[?25$p",   "\x1b[?25;2$y");
    check_decrqm(t, &sink, "\x1b[?1000$p", "\x1b[?1000;2$y");
    check_decrqm(t, &sink, "\x1b[?1004$p", "\x1b[?1004;1$y");
    check_decrqm(t, &sink, "\x1b[?1006$p", "\x1b[?1006;1$y");
    check_decrqm(t, &sink, "\x1b[?1049$p", "\x1b[?1049;1$y");
    check_decrqm(t, &sink, "\x1b[?2004$p", "\x1b[?2004;1$y");
    check_decrqm(t, &sink, "\x1b[?2026$p", "\x1b[?2026;1$y");
    check_decrqm(t, &sink, "\x1b[4$p",     "\x1b[4;1$y");

    feed_str(t, "\x1b[?1000h");
    check_decrqm(t, &sink, "\x1b[?1000$p", "\x1b[?1000;1$y");
    check_decrqm(t, &sink, "\x1b[?9$p",    "\x1b[?9;2$y");
    feed_str(t, "\x1b[?1002h");
    check_decrqm(t, &sink, "\x1b[?1002$p", "\x1b[?1002;1$y");
    feed_str(t, "\x1b[?1003h");
    check_decrqm(t, &sink, "\x1b[?1003$p", "\x1b[?1003;1$y");

    feed_str(t, "\x1b[?5l");
    CHECK(terminal_reverse_video(t) == false);
    check_decrqm(t, &sink, "\x1b[?5$p", "\x1b[?5;2$y");

    /* 3. OSC 7 CWD tracking */
    feed_str(t, "\x1b]7;file://myhost/home/user/projects\x07");
    CHECK(strcmp(terminal_cwd(t), "/home/user/projects") == 0);
    /* %20 URL decode + ST terminator */
    feed_str(t, "\x1b]7;file:///tmp/my%20folder/sub%2Fdir\x1b\\");
    CHECK(strcmp(terminal_cwd(t), "/tmp/my folder/sub/dir") == 0);
    /* Percent-encoded Persian UTF-8 path: سلام دنیا */
    feed_str(t, "\x1b]7;file://localhost/home/user/%D8%B3%D9%84%D8%A7%D9%85%20%D8%AF%D9%86%DB%8C%D8%A7\x07");
    CHECK(strcmp(terminal_cwd(t), "/home/user/سلام دنیا") == 0);
    /* Case-insensitive scheme + control char stripping */
    feed_str(t, "\x1b]7;FILE://host/tmp/ok%00%0a%1b%7f%c2%85%c2%9bdir\x07");
    CHECK(strcmp(terminal_cwd(t), "/tmp/okdir") == 0);
    /* Invalid scheme & missing path ignored (previous valid CWD retained) */
    feed_str(t, "\x1b]7;https://example.com/bad\x07");
    CHECK(strcmp(terminal_cwd(t), "/tmp/okdir") == 0);
    feed_str(t, "\x1b]7;file://onlyhost\x07");
    CHECK(strcmp(terminal_cwd(t), "/tmp/okdir") == 0);

    /* Truncated OSC 7 ignored */
    {
        uint8_t huge[4200];
        size_t pos = 0;
        memcpy(huge, "\x1b]7;file://h/", 13);
        pos = 13;
        memset(huge + pos, 'x', 4100);
        pos += 4100;
        huge[pos++] = 0x07;
        terminal_feed(t, huge, pos);
        CHECK(strcmp(terminal_cwd(t), "/tmp/okdir") == 0);
    }

    /* 4. BEL counter (OSC BEL terminator must NOT increment bell_count) */
    uint64_t b0 = terminal_bell_count(t);
    feed_str(t, "\x1b]0;title-with-bel\x07");
    CHECK(terminal_bell_count(t) == b0);
    feed_str(t, "\x07" "hi" "\x07");
    CHECK(terminal_bell_count(t) == b0 + 2u);

    /* 5. CSI 18 t (window text area size query) */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[18t");
    CHECK(strcmp(sink.reply_buf, "\x1b[8;6;24t") == 0);
    CHECK(terminal_resize(t, 80, 25));
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[18t");
    CHECK(strcmp(sink.reply_buf, "\x1b[8;25;80t") == 0);

    /* 6. OSC 4;idx;? palette color queries */
    terminal_set_palette_color(t, 1, 0x112233u);
    terminal_set_palette_color(t, 15, 0xABCDEFu);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;1;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]4;1;rgb:1111/2222/3333\x1b\\") == 0);
    /* Multi-entry query */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;1;?;15;?\x1b\\");
    CHECK(strcmp(sink.reply_buf,
                 "\x1b]4;1;rgb:1111/2222/3333\x1b\\"
                 "\x1b]4;15;rgb:abab/cdcd/efef\x1b\\") == 0);
    /* Xterm 256-cube & grayscale defaults */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;16;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]4;16;rgb:0000/0000/0000\x1b\\") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;196;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]4;196;rgb:ffff/0000/0000\x1b\\") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;232;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]4;232;rgb:0808/0808/0808\x1b\\") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;255;?\x07");
    CHECK(strcmp(sink.reply_buf, "\x1b]4;255;rgb:eeee/eeee/eeee\x1b\\") == 0);
    /* Out-of-range index ignored */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b]4;256;?\x07");
    CHECK(sink.reply_len == 0);
    terminal_set_palette_color(t, -1, 0xFF0000u);
    terminal_set_palette_color(t, 256, 0xFF0000u);

    /* 7. terminal_clear_scrollback & terminal_reset */
    feed_str(t, "\x1b[?1049l\x1b[?5h");
    for (int i = 0; i < 40; i++)
        feed_str(t, "line\r\n");
    feed_str(t, "KEEP");
    CHECK(terminal_scrollback_count(t) > 0);
    uint64_t g0 = terminal_generation(t);
    terminal_clear_scrollback(t);
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(terminal_generation(t) > g0);
    CHECK(cell_cp(t, 24, 0) == 'K'); /* live screen kept */

    /* Leave parser mid-OSC, then call terminal_reset */
    feed_str(t, "\x1b_Gi=9,a=T,s=1,v=1,f=24,C=1;////\x1b\\");
    feed_str(t, "\x1b]8;;https://example.com\x07link\x1b]8;;\x07");
    feed_str(t, "\r\n\r\n\r\n\r\n\r\n\r\n\r\n\r\n\r\n\r\n");
    feed_str(t, "\x1b]0;unfinished");
    uint64_t b_before_reset = terminal_bell_count(t);
    terminal_reset(t);
    CHECK(terminal_reverse_video(t) == false);
    CHECK(terminal_screen(t)->reverse_video == false);
    CHECK(terminal_alt_screen(t) == false);
    CHECK(terminal_scrollback_count(t) == 0);
    CHECK(gfx_placement_count(terminal_graphics(t)) == 0u);
    CHECK(terminal_hyperlink_uri(t, 1) == NULL);
    CHECK(terminal_bell_count(t) == b_before_reset); /* monotonic */
    /* Parser cleanly recovered to GROUND */
    feed_str(t, "OK");
    CHECK(cell_cp(t, 0, 0) == 'O' && cell_cp(t, 0, 1) == 'K');

    terminal_destroy(t);
}

static void test_v06_features(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(24, 6, 50, &sink);

    /* 1. Grapheme cluster mode (?2027) & DECRQM */
    CHECK(terminal_grapheme_mode(t) == false);
    CHECK(terminal_screen(t)->grapheme_mode == false);
    check_decrqm(t, &sink, "\x1b[?2027$p", "\x1b[?2027;2$y");
    feed_str(t, "\x1b[?2027h");
    CHECK(terminal_grapheme_mode(t) == true);
    CHECK(terminal_screen(t)->grapheme_mode == true);
    check_decrqm(t, &sink, "\x1b[?2027$p", "\x1b[?2027;1$y");

    /* ZWJ family emoji 👨‍👩‍👧‍👦 (7 codepoints, 1 2-cell wide cluster) */
    const char *family = "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d"
                         "\xf0\x9f\x91\xa7\xe2\x80\x8d\xf0\x9f\x91\xa6";
    const char *flag_ir = "\xf0\x9f\x87\xae\xf0\x9f\x87\xb7"; /* 🇮🇷 */
    const char *flag_us = "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8"; /* 🇺🇸 */
    const char *thumbs_tone = "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd"; /* 👍🏽 */
    const char *heart_vs16 = "\xe2\x9d\xa4\xef\xb8\x8f"; /* ❤️ */

    feed_str(t, family);
    feed_str(t, flag_ir);
    feed_str(t, flag_us);
    feed_str(t, thumbs_tone);
    feed_str(t, heart_vs16);
    feed_str(t, "Z");

    /* Check widths and grapheme IDs */
    const TerminalCell *c_fam = cell_at(t, 0, 0);
    CHECK(c_fam->grapheme_id != 0 && c_fam->width == 2 && cell_at(t, 0, 1)->width == 0);
    const TerminalCell *c_ir = cell_at(t, 0, 2);
    CHECK(c_ir->grapheme_id != 0 && c_ir->width == 2 && cell_at(t, 0, 3)->width == 0);
    const TerminalCell *c_us = cell_at(t, 0, 4);
    CHECK(c_us->grapheme_id != 0 && c_us->width == 2 && cell_at(t, 0, 5)->width == 0);
    CHECK(c_ir->grapheme_id != c_us->grapheme_id);
    const TerminalCell *c_thumb = cell_at(t, 0, 6);
    CHECK(c_thumb->grapheme_id != 0 && c_thumb->width == 2 && cell_at(t, 0, 7)->width == 0);
    const TerminalCell *c_heart = cell_at(t, 0, 8);
    CHECK(c_heart->grapheme_id != 0 && c_heart->width == 2 && cell_at(t, 0, 9)->width == 0);
    CHECK(cell_cp(t, 0, 10) == 'Z');

    /* terminal_cell_utf8 round-trip + small buffer truncation safety */
    char ubuf[64];
    size_t n = terminal_cell_utf8(t, c_fam, ubuf, sizeof(ubuf));
    CHECK(n == strlen(family) && strcmp(ubuf, family) == 0);
    n = terminal_cell_utf8(t, c_ir, ubuf, sizeof(ubuf));
    CHECK(n == strlen(flag_ir) && strcmp(ubuf, flag_ir) == 0);
    n = terminal_cell_utf8(t, c_thumb, ubuf, sizeof(ubuf));
    CHECK(n == strlen(thumbs_tone) && strcmp(ubuf, thumbs_tone) == 0);
    n = terminal_cell_utf8(t, c_heart, ubuf, sizeof(ubuf));
    CHECK(n == strlen(heart_vs16) && strcmp(ubuf, heart_vs16) == 0);
    /* Truncated buffer keeps valid UTF-8 and NUL-terminates */
    char tiny[6];
    n = terminal_cell_utf8(t, c_fam, tiny, sizeof(tiny));
    CHECK(n == strlen(family) && strlen(tiny) == 4 &&
          memcmp(tiny, "\xf0\x9f\x91\xa8", 4) == 0);

    /* Deduplication: feeding same family again reuses same grapheme_id */
    feed_str(t, family);
    CHECK(cell_at(t, 0, 11)->grapheme_id == c_fam->grapheme_id);

    /* terminal_extract_text round-trips all clusters */
    char *txt = terminal_extract_text(t, 0, 0, 0, 12);
    CHECK(txt != NULL);
    char exp_row[256];
    snprintf(exp_row, sizeof(exp_row), "%s%s%s%s%sZ%s",
             family, flag_ir, flag_us, thumbs_tone, heart_vs16, family);
    CHECK(strcmp(txt, exp_row) == 0);
    free(txt);

    /* Bounded grapheme table stress (>4096 truly distinct clusters triggers eviction + rebuild) */
    for (int i = 0; i < (int)TERM_MAX_GRAPHEMES + 64; i++) {
        char seq[64];
        char c0 = (char)('A' + (i / (26 * 26)) % 26);
        char c1 = (char)('A' + (i / 26) % 26);
        char c2 = (char)('a' + i % 26);
        snprintf(seq, sizeof(seq),
                 "\x1b[2;1H\xf0\x9f\x91\xa8\xe2\x80\x8d%c\xe2\x80\x8d%c\xe2\x80\x8d%c",
                 c0, c1, c2);
        feed_str(t, seq);
    }
    /* Verify table still works after eviction, then clear on RIS */
    feed_str(t, "\x1b[3;1H");
    feed_str(t, family);
    CHECK(cell_at(t, 2, 0)->grapheme_id != 0);
    n = terminal_cell_utf8(t, cell_at(t, 2, 0), ubuf, sizeof(ubuf));
    CHECK(n == strlen(family) && strcmp(ubuf, family) == 0);
    feed_str(t, "\x1b" "c");
    CHECK(terminal_grapheme_mode(t) == false);

    /* 2. XTGETTCAP (DCS + q) */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    /* Query TN (544e), RGB (524742), Tc (5463), colors (636f6c6f7273), unknown ZZ (5a5a) */
    feed_str(t, "\x1bP+q544e;524742;5463;636f6c6f7273;5a5a\x1b\\");
    CHECK(strstr(sink.reply_buf, "\x1bP1+r544e=787465726d2d323536636f6c6f72\x1b\\") != NULL); /* xterm-256color */
    CHECK(strstr(sink.reply_buf, "\x1bP1+r524742=31\x1b\\") != NULL); /* 1 */
    CHECK(strstr(sink.reply_buf, "\x1bP1+r5463=31\x1b\\") != NULL);   /* 1 */
    CHECK(strstr(sink.reply_buf, "\x1bP1+r636f6c6f7273=323536\x1b\\") != NULL); /* 256 */
    CHECK(strstr(sink.reply_buf, "\x1bP0+r5a5a\x1b\\") != NULL); /* unknown */

    /* Query Smulx, Setulc, Sync, Su */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1bP+q536d756c78;536574756c63;53796e63;5375\x1b\\");
    CHECK(strstr(sink.reply_buf, "\x1bP1+r536d756c78=1b5b343a25703125646d\x1b\\") != NULL);
    /* Verify Setulc decodes to exact terminfo string */
    CHECK(strstr(sink.reply_buf,
                 "\x1bP1+r536574756c63="
                 "1b5b35383a323a3a257031257b36353533367d252f25643a"
                 "257031257b3235367d252f257b3235357d252625643a"
                 "257031257b3235357d25262564253b6d\x1b\\") != NULL);
    CHECK(strstr(sink.reply_buf, "\x1bP1+r53796e63=1b5b3f3230323668\x1b\\") != NULL);
    CHECK(strstr(sink.reply_buf, "\x1bP1+r5375=31\x1b\\") != NULL);

    /* 3. DECSLRM (?69) vs SCOSC (CSI s) */
    CHECK(terminal_screen(t)->declrm_mode == false);
    check_decrqm(t, &sink, "\x1b[?69$p", "\x1b[?69;2$y");
    /* With ?69 off, CSI s saves cursor */
    feed_str(t, "\x1b[3;8H\x1b[s\x1b[1;1H\x1b[u");
    int r = -1, c = -1;
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 2 && c == 7);

    /* Enable ?69, set margins cols 3..7 (0-based 2..6), test wrap, CR, scrolling, ICH/DCH, DECOM */
    feed_str(t, "\x1b[2J\x1b[1;1H");
    feed_str(t, "XX12345YY\r\nXXabcdeYY\r\nXXfghijYY\r\n");
    feed_str(t, "\x1b[?69h");
    CHECK(terminal_screen(t)->declrm_mode == true);
    check_decrqm(t, &sink, "\x1b[?69$p", "\x1b[?69;1$y");
    feed_str(t, "\x1b[3;7s"); /* cols 3..7 (0-based 2..6) */
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 0);

    /* DECOM homes to (scroll_top, margin_left) */
    feed_str(t, "\x1b[?6h");
    terminal_cursor_pos(t, &r, &c);
    CHECK(r == 0 && c == 2);
    feed_str(t, "MNOPQR"); /* wraps at col 6 back to col 2 on row 1 */
    CHECK(cell_cp(t, 0, 0) == 'X' && cell_cp(t, 0, 1) == 'X');
    CHECK(cell_cp(t, 0, 2) == 'M' && cell_cp(t, 0, 6) == 'Q');
    CHECK(cell_cp(t, 0, 7) == 'Y' && cell_cp(t, 0, 8) == 'Y');
    CHECK(cell_cp(t, 1, 2) == 'R');

    /* CR returns to margin_left (col 2) */
    feed_str(t, "\r");
    terminal_cursor_pos(t, &r, &c);
    CHECK(c == 2);

    /* ICH/DCH respect right margin */
    feed_str(t, "\x1b[1;1H\x1b[1@"); /* insert blank at col 2 */
    CHECK(cell_cp(t, 0, 2) == 0 && cell_cp(t, 0, 3) == 'M' && cell_cp(t, 0, 6) == 'P');
    CHECK(cell_cp(t, 0, 7) == 'Y'); /* outside margin untouched */
    feed_str(t, "\x1b[1P"); /* delete at col 2 */
    CHECK(cell_cp(t, 0, 2) == 'M' && cell_cp(t, 0, 6) == 0 && cell_cp(t, 0, 7) == 'Y');

    /* SU inside horizontal margins leaves outside cols untouched */
    feed_str(t, "\x1b[1S");
    CHECK(cell_cp(t, 0, 0) == 'X' && cell_cp(t, 0, 7) == 'Y');
    CHECK(cell_cp(t, 0, 2) == 'R'); /* scrolled up from row 1 col 2 */

    /* DSR 6 with DECOM + DECSLRM reports margin-relative row & col */
    feed_str(t, "\x1b[1;2H"); /* margin-relative (1,2) -> abs (0,3) */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[6n");
    CHECK(strcmp(sink.reply_buf, "\x1b[1;2R") == 0);

    /* Disabling ?69 resets margins */
    feed_str(t, "\x1b[?6l\x1b[?69l");
    CHECK(terminal_screen(t)->declrm_mode == false);
    check_decrqm(t, &sink, "\x1b[?69$p", "\x1b[?69;2$y");

    /* 4. OSC 9 / OSC 777 notifications (with control strip & caps) */
    sink.notify_calls = 0;
    feed_str(t, "\x1b]9;Build\x07"); /* BEL terminator */
    CHECK(sink.notify_calls == 1);
    CHECK(strcmp(sink.notify_title, "") == 0);
    CHECK(strcmp(sink.notify_body, "Build") == 0);

    feed_str(t, "\x1b]777;notify;My\x01Title\xc2\x85;Hello\x7fWorld\x1b\\");
    CHECK(sink.notify_calls == 2);
    CHECK(strcmp(sink.notify_title, "MyTitle") == 0);
    CHECK(strcmp(sink.notify_body, "HelloWorld") == 0);

    /* Title capped at 256B, body capped at 512B */
    {
        char big[1024];
        size_t pos = 0;
        memcpy(big, "\x1b]777;notify;", 13);
        pos = 13;
        memset(big + pos, 'T', 300); pos += 300;
        big[pos++] = ';';
        memset(big + pos, 'B', 600); pos += 600;
        big[pos++] = 0x07;
        terminal_feed(t, (const uint8_t *)big, pos);
        CHECK(sink.notify_calls == 3);
        CHECK(strlen(sink.notify_title) == 256u);
        CHECK(strlen(sink.notify_body) == 512u);
    }

    /* 5. OSC 9;4 progress bar (state/pct clamping & state 0 clear) */
    uint8_t pstate = 99, ppct = 99;
    terminal_progress(t, &pstate, &ppct);
    CHECK(pstate == TERM_PROGRESS_NONE && ppct == 0);

    feed_str(t, "\x1b]9;4;1;65\x07");
    terminal_progress(t, &pstate, &ppct);
    CHECK(pstate == TERM_PROGRESS_NORMAL && ppct == 65);
    CHECK(terminal_screen(t)->progress_state == TERM_PROGRESS_NORMAL);
    CHECK(terminal_screen(t)->progress_pct == 65);

    feed_str(t, "\x1b]9;4;99;250\x1b\\"); /* clamped to 4, 100 */
    terminal_progress(t, &pstate, &ppct);
    CHECK(pstate == TERM_PROGRESS_PAUSED && ppct == 100);

    feed_str(t, "\x1b]9;4;0;80\x07"); /* state 0 clears pct to 0 */
    terminal_progress(t, &pstate, &ppct);
    CHECK(pstate == TERM_PROGRESS_NONE && ppct == 0);

    /* 6. terminal_extract_rect (block selection across lines + emoji + reversed endpoints) */
    feed_str(t, "\x1b" "c");
    feed_str(t, "0123456789\r\n");
    feed_str(t, "ab" "\xf0\x9f\x87\xae\xf0\x9f\x87\xb7" "efgh\r\n"); /* ab🇮🇷efgh */
    feed_str(t, "AB\r\n"); /* shorter row: trailing empty cells trimmed */
    feed_str(t, "wxyz012345");
    char *rect = terminal_extract_rect(t, 3, 5, 0, 2); /* reversed rows & cols -> cols 2..5, rows 0..3 */
    CHECK(rect != NULL);
    char exp_rect[128];
    snprintf(exp_rect, sizeof(exp_rect), "2345\n%sef\n\nyz01", flag_ir);
    CHECK(strcmp(rect, exp_rect) == 0);
    free(rect);

    terminal_destroy(t);
}

static void test_v07_features(void)
{
    TestSink sink = {0};
    Terminal *t = make_term(24, 6, 50, &sink);

    /* 1. XTVERSION 0.8.0 */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[>0q");
    CHECK(strcmp(sink.reply_buf, "\x1bP>|terminal 0.8.0\x1b\\") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[>q");
    CHECK(strcmp(sink.reply_buf, "\x1bP>|terminal 0.8.0\x1b\\") == 0);

    /* 2. CSI 14 t & CSI 16 t default cell size (8 x 16) */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[16t");
    CHECK(strcmp(sink.reply_buf, "\x1b[6;16;8t") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[14t");
    CHECK(strcmp(sink.reply_buf, "\x1b[4;96;192t") == 0);

    /* 3. Custom cell size (10 x 22) and after resize */
    terminal_set_cell_size(t, 10, 22);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[16t");
    CHECK(strcmp(sink.reply_buf, "\x1b[6;22;10t") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[14t");
    CHECK(strcmp(sink.reply_buf, "\x1b[4;132;240t") == 0);

    CHECK(terminal_resize(t, 80, 25));
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[14t");
    CHECK(strcmp(sink.reply_buf, "\x1b[4;550;800t") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[16t");
    CHECK(strcmp(sink.reply_buf, "\x1b[6;22;10t") == 0);

    /* Survives DECSTR and RIS */
    feed_str(t, "\x1b[!p\x1b" "c");
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[16t");
    CHECK(strcmp(sink.reply_buf, "\x1b[6;22;10t") == 0);

    /* Extra params safely ignored */
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[14;2t\x1b[16;2t");
    CHECK(sink.reply_len == 0);

    /* 4. Unset/invalid values fall back to 8 x 16; oversized clamp to 512 */
    terminal_set_cell_size(NULL, 12, 24);
    terminal_set_cell_size(t, 0, -5);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[16t");
    CHECK(strcmp(sink.reply_buf, "\x1b[6;16;8t") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[14t");
    CHECK(strcmp(sink.reply_buf, "\x1b[4;400;640t") == 0);

    terminal_set_cell_size(t, 9999, 9999);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[16t");
    CHECK(strcmp(sink.reply_buf, "\x1b[6;512;512t") == 0);
    sink.reply_len = 0;
    sink.reply_buf[0] = '\0';
    feed_str(t, "\x1b[14t");
    CHECK(strcmp(sink.reply_buf, "\x1b[4;12800;40960t") == 0);

    terminal_destroy(t);
}

int main(void)
{
    setlocale(LC_CTYPE, "");

    test_controls_and_cursor();
    test_erase_edit_rep_irm_bce();
    test_scrolling_and_decstbm();
    test_sgr_colors_and_attrs();
    test_modes_alt_screen_charsets_replies();
    test_osc_titles_and_sanitization();
    test_wide_combining_and_selection();
    test_scrollback_ring_and_resize();
    test_split_byte_determinism();
    test_v02_protocol_and_modes();
    test_v04_features();
    test_v05_features();
    test_v06_features();
    test_v07_features();

    printf("test_screen: all tests passed\n");
    return 0;
}
