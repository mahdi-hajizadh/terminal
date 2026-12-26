#include "terminal/bidi.h"
#include "terminal/utf8.h"

/* Ensure test assertions remain active in Release (-DNDEBUG) builds. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <hb.h>

#define NOTO_NASKH_PATH "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Regular.ttf"
#define DEJAVU_MONO_PATH "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

static TerminalCell make_cell(uint32_t cp, uint8_t width)
{
    TerminalCell c;
    memset(&c, 0, sizeof(c));
    c.codepoint = cp;
    c.width = width;
    c.foreground = TERM_COLOR_DEFAULT;
    c.background = TERM_COLOR_DEFAULT;
    return c;
}

/* Decode UTF-8 string into cells (simple test helper handling width=2 for CJK/emoji). */
static int fill_cells_utf8(TerminalCell *cells, int max_cols, const char *utf8)
{
    Utf8Decoder dec;
    utf8_decoder_reset(&dec);
    int col = 0;

    for (const uint8_t *p = (const uint8_t *)utf8; *p != '\0' && col < max_cols; p++) {
        uint32_t cps[2];
        size_t n = utf8_decoder_feed(&dec, *p, cps);
        for (size_t i = 0; i < n && col < max_cols; i++) {
            uint32_t cp = cps[i];
            if (cp == 0x200Cu || (cp >= 0x064Bu && cp <= 0x065Fu)) {
                /* Combining mark / ZWNJ: attach to previous base cell. */
                int base = col - 1;
                if (base >= 0 && cells[base].width == 0 && base > 0) {
                    base--;
                }
                if (base >= 0) {
                    if (cells[base].combining[0] == 0) {
                        cells[base].combining[0] = cp;
                    } else if (cells[base].combining[1] == 0) {
                        cells[base].combining[1] = cp;
                    }
                }
                continue;
            }
            int w = 1;
            if ((cp >= 0x4E00u && cp <= 0x9FFFu) ||
                (cp >= 0x3040u && cp <= 0x30FFu) ||
                (cp >= 0x1F300u && cp <= 0x1FAFFu)) {
                w = 2;
            }
            if (w == 2 && col + 1 >= max_cols) {
                return col;
            }
            cells[col] = make_cell(cp, (uint8_t)w);
            col++;
            if (w == 2) {
                cells[col] = make_cell(0, 0);
                col++;
            }
        }
    }
    for (int i = col; i < max_cols; i++) {
        cells[i] = make_cell(0, 1);
    }
    return col;
}

static void assert_bijection_and_partition(const BidiLineLayout *layout)
{
    assert(layout->cols >= 0);
    for (int i = 0; i < layout->cols; i++) {
        int l = layout->v2l[i];
        int v = layout->l2v[i];
        assert(l >= 0 && l < layout->cols);
        assert(v >= 0 && v < layout->cols);
        assert(layout->l2v[l] == i);
        assert(layout->v2l[v] == i);
        assert(bidi_visual_to_logical(layout, i) == l);
        assert(bidi_logical_to_visual(layout, i) == v);
    }

    int expected_start = 0;
    for (int r = 0; r < layout->run_count; r++) {
        const BidiRun *run = &layout->runs[r];
        assert(run->vis_start == expected_start);
        assert(run->vis_len > 0);
        expected_start += run->vis_len;
    }
    assert(expected_start == layout->cols);
}

static void assert_wide_pairs_intact(const TerminalCell *cells, const BidiLineLayout *layout)
{
    for (int lc = 0; lc < layout->cols; lc++) {
        if (cells[lc].width == 2 && lc + 1 < layout->cols && cells[lc + 1].width == 0) {
            int v_base = layout->l2v[lc];
            int v_cont = layout->l2v[lc + 1];
            assert(v_cont == v_base + 1);
            assert(layout->levels[lc] == layout->levels[lc + 1]);
        }
    }
}

static void test_fast_path_and_disabled(void)
{
    TerminalCell cells[40];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    /* Pure ASCII */
    fill_cells_utf8(cells, 40, "Hello, terminal 12345!");
    assert(bidi_analyze_line(cells, 40, true, &layout));
    assert(!layout.has_bidi);
    assert(layout.run_count == 1);
    assert(!layout.runs[0].is_rtl);
    assert(!layout.runs[0].needs_shaping);
    assert_bijection_and_partition(&layout);

    /* Pure CJK + box drawing should also stay on fast path */
    fill_cells_utf8(cells, 40, "中文测试");
    assert(bidi_analyze_line(cells, 40, true, &layout));
    assert(!layout.has_bidi);
    assert_bijection_and_partition(&layout);
    assert_wide_pairs_intact(cells, &layout);

    /* Empty line */
    fill_cells_utf8(cells, 40, "");
    assert(bidi_analyze_line(cells, 40, true, &layout));
    assert(!layout.has_bidi);
    assert_bijection_and_partition(&layout);

    /* BiDi disabled on Persian line */
    fill_cells_utf8(cells, 40, "سلام دنیا");
    assert(bidi_analyze_line(cells, 40, false, &layout));
    assert(!layout.has_bidi);
    assert_bijection_and_partition(&layout);
    for (int i = 0; i < 40; i++) {
        assert(layout.v2l[i] == i);
        assert(layout.l2v[i] == i);
        assert(layout.levels[i] == 0);
    }

    /* Zero columns & invalid args */
    assert(bidi_analyze_line(NULL, 0, true, &layout));
    assert(layout.cols == 0 && !layout.has_bidi && layout.run_count == 0);
    assert(!bidi_analyze_line(NULL, 5, true, &layout));
    assert(!bidi_analyze_line(cells, -1, true, &layout));
    assert(!bidi_analyze_line(cells, 5, true, NULL));
    assert(bidi_visual_to_logical(&layout, -3) == -3);
    assert(bidi_logical_to_visual(&layout, 99) == 99);

    bidi_layout_free(&layout);
}

static void test_pure_persian_and_letters(void)
{
    TerminalCell cells[32];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    int n = fill_cells_utf8(cells, 32, "سلام دنیا");
    assert(n == 9);
    assert(bidi_analyze_line(cells, 32, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    /* First run should be the RTL Persian phrase spanning visual [0, 9). */
    assert(layout.run_count == 2);
    assert(layout.runs[0].vis_start == 0);
    assert(layout.runs[0].vis_len == 9);
    assert(layout.runs[0].is_rtl);
    assert(layout.runs[0].needs_shaping);

    /* Trailing empty cells remain LTR at [9, 32). */
    assert(layout.runs[1].vis_start == 9);
    assert(layout.runs[1].vis_len == 23);
    assert(!layout.runs[1].is_rtl);
    assert(!layout.runs[1].needs_shaping);

    /* Check visual order: 'دنیا' on left, space, 'سلام' on right. */
    assert(cells[layout.v2l[0]].codepoint == 0x0627u); /* ا (end of دنیا) */
    assert(cells[layout.v2l[1]].codepoint == 0x06CCu); /* ی */
    assert(cells[layout.v2l[2]].codepoint == 0x0646u); /* ن */
    assert(cells[layout.v2l[3]].codepoint == 0x062Fu); /* د */
    assert(cells[layout.v2l[4]].codepoint == 0x0020u); /* space */
    assert(cells[layout.v2l[5]].codepoint == 0x0645u); /* م */
    assert(cells[layout.v2l[6]].codepoint == 0x0627u); /* ا */
    assert(cells[layout.v2l[7]].codepoint == 0x0644u); /* ل */
    assert(cells[layout.v2l[8]].codepoint == 0x0633u); /* س */

    /* bidi_shape_run_utf8 returns logical-order UTF-8 for HarfBuzz/SDL3_ttf. */
    char buf[128];
    size_t len = bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf));
    assert(len == strlen("سلام دنیا"));
    assert(strcmp(buf, "سلام دنیا") == 0);

    /* All Persian-specific letters: پ چ ژ گ ک ی */
    const char *persian = "پ چ ژ گ ک ی";
    int pn = fill_cells_utf8(cells, 32, persian);
    assert(pn == 11);
    assert(bidi_analyze_line(cells, 32, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);
    assert(layout.runs[0].is_rtl);
    assert(layout.runs[0].needs_shaping);
    assert(bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf)) == strlen(persian));
    assert(strcmp(buf, persian) == 0);

    /* Verify individual Persian codepoints flagged for shaping. */
    assert(bidi_codepoint_needs_shaping(0x067Eu)); /* پ */
    assert(bidi_codepoint_needs_shaping(0x0686u)); /* چ */
    assert(bidi_codepoint_needs_shaping(0x0698u)); /* ژ */
    assert(bidi_codepoint_needs_shaping(0x06AFu)); /* گ */
    assert(bidi_codepoint_needs_shaping(0x06A9u)); /* ک */
    assert(bidi_codepoint_needs_shaping(0x06CCu)); /* ی */
    assert(!bidi_codepoint_needs_shaping('A'));
    assert(!bidi_codepoint_needs_shaping(0x05E9u)); /* Hebrew ש does not need Arabic shaping */

    bidi_layout_free(&layout);
}

static void test_mixed_prompt_and_english_numbers(void)
{
    TerminalCell cells[48];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    /* Shell prompt + Persian: prompt stays on the left! */
    const char *prompt_line = "mehdi@ubuntu:~$ سلام";
    fill_cells_utf8(cells, 48, prompt_line);
    assert(bidi_analyze_line(cells, 48, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    const char *prompt = "mehdi@ubuntu:~$ ";
    int plen = (int)strlen(prompt);
    for (int i = 0; i < plen; i++) {
        assert(layout.v2l[i] == i);
        assert(layout.l2v[i] == i);
        assert(layout.levels[i] == 0);
    }
    /* سلام sits at visual cols [16..19] in visual RTL order م ا ل س. */
    assert(cells[layout.v2l[16]].codepoint == 0x0645u);
    assert(cells[layout.v2l[17]].codepoint == 0x0627u);
    assert(cells[layout.v2l[18]].codepoint == 0x0644u);
    assert(cells[layout.v2l[19]].codepoint == 0x0633u);
    /* Trailing empty cells stay at [20..47] with level 0. */
    for (int i = 20; i < 48; i++) {
        assert(layout.v2l[i] == i);
        assert(layout.levels[i] == 0);
    }

    /* Mixed Persian + English + numbers: ls فایل_123.txt */
    fill_cells_utf8(cells, 48, "ls فایل_123.txt");
    assert(bidi_analyze_line(cells, 48, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    /* "ls " stays at [0..2] */
    assert(cells[layout.v2l[0]].codepoint == 'l');
    assert(cells[layout.v2l[1]].codepoint == 's');
    assert(cells[layout.v2l[2]].codepoint == ' ');

    /* Digits "123" must stay in LTR order '1','2','3' visually. */
    int pos1 = layout.l2v[8];
    int pos2 = layout.l2v[9];
    int pos3 = layout.l2v[10];
    assert(cells[8].codepoint == '1');
    assert(cells[9].codepoint == '2');
    assert(cells[10].codepoint == '3');
    assert(pos2 == pos1 + 1 && pos3 == pos2 + 1);

    /* ".txt" stays in LTR order visually. */
    int p_t1 = layout.l2v[12];
    int p_x  = layout.l2v[13];
    int p_t2 = layout.l2v[14];
    assert(p_x == p_t1 + 1 && p_t2 == p_x + 1);

    /* UAX #9 in LTR paragraph: outer matching (سلام) keeps '(' and ')' at level 0
     * around the RTL run 'سلام' at [1..4]. */
    fill_cells_utf8(cells, 48, "(سلام)");
    assert(bidi_analyze_line(cells, 48, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);
    char buf[64];
    assert(!layout.runs[0].is_rtl && layout.runs[0].vis_len == 1);
    assert(layout.runs[1].is_rtl && layout.runs[1].needs_shaping && layout.runs[1].vis_len == 4);
    assert(bidi_shape_run_utf8(cells, &layout, &layout.runs[1], buf, sizeof(buf)) == strlen("سلام"));
    assert(strcmp(buf, "سلام") == 0);
    assert(!layout.runs[2].is_rtl && cells[layout.v2l[5]].codepoint == ')');

    /* Inner parentheses surrounded by Persian resolve to RTL (level 1) and stay
     * grouped in one RTL shaping run so HarfBuzz shapes + mirrors in one pass. */
    const char *rtl_parens = "سلام (دنیا) خوب";
    fill_cells_utf8(cells, 48, rtl_parens);
    assert(bidi_analyze_line(cells, 48, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);
    assert(layout.runs[0].is_rtl);
    assert(layout.runs[0].needs_shaping);
    assert(layout.runs[0].vis_len == 15);
    assert(bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf)) == strlen(rtl_parens));
    assert(strcmp(buf, rtl_parens) == 0);

    /* Hebrew: RTL but needs_shaping == false. */
    fill_cells_utf8(cells, 48, "שלום");
    assert(bidi_analyze_line(cells, 48, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);
    assert(layout.runs[0].is_rtl);
    assert(!layout.runs[0].needs_shaping);
    assert(bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf)) == strlen("שלום"));
    assert(strcmp(buf, "שלום") == 0);

    bidi_layout_free(&layout);
}

static void test_style_splitting(void)
{
    TerminalCell cells[16];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    fill_cells_utf8(cells, 16, "سلام");
    /* Logical cols 0,1 = red; cols 2,3 = green+bold. */
    cells[0].foreground = TERM_COLOR_PACK_RGB(255, 0, 0);
    cells[1].foreground = TERM_COLOR_PACK_RGB(255, 0, 0);
    cells[2].foreground = TERM_COLOR_PACK_RGB(0, 255, 0);
    cells[2].attributes = TERM_ATTR_BOLD;
    cells[3].foreground = TERM_COLOR_PACK_RGB(0, 255, 0);
    cells[3].attributes = TERM_ATTR_BOLD;

    assert(bidi_analyze_line(cells, 16, true, &layout));
    assert_bijection_and_partition(&layout);

    /* Visual order of RTL "سلام": [0,1] = cols 3,2 (green+bold), [2,3] = cols 1,0 (red). */
    assert(layout.run_count == 3);
    assert(layout.runs[0].vis_start == 0 && layout.runs[0].vis_len == 2);
    assert(layout.runs[0].is_rtl && layout.runs[0].needs_shaping);
    assert(layout.runs[0].foreground == TERM_COLOR_PACK_RGB(0, 255, 0));
    assert(layout.runs[0].attributes == TERM_ATTR_BOLD);

    assert(layout.runs[1].vis_start == 2 && layout.runs[1].vis_len == 2);
    assert(layout.runs[1].is_rtl && layout.runs[1].needs_shaping);
    assert(layout.runs[1].foreground == TERM_COLOR_PACK_RGB(255, 0, 0));

    char buf[32];
    bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf));
    assert(strcmp(buf, "ام") == 0);
    bidi_shape_run_utf8(cells, &layout, &layout.runs[1], buf, sizeof(buf));
    assert(strcmp(buf, "سل") == 0);

    bidi_layout_free(&layout);
}

static void test_wide_cjk_and_emoji_mixed_with_persian(void)
{
    TerminalCell cells[40];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    /* CJK (strong L, width 2) + Persian */
    fill_cells_utf8(cells, 40, "中文 سلام 世界");
    assert(bidi_analyze_line(cells, 40, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);
    assert_wide_pairs_intact(cells, &layout);

    /* Emoji (neutral ON, width 2) surrounded by Persian -> MUST NOT split/reverse! */
    const char *emoji_line = "سلام 😀 دنیا";
    fill_cells_utf8(cells, 40, emoji_line);
    assert(bidi_analyze_line(cells, 40, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);
    assert_wide_pairs_intact(cells, &layout);

    /* Extract RTL run UTF-8 and verify logical round-trip (no duplicate/lost wide char). */
    char buf[128];
    size_t len = bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf));
    assert(len == strlen(emoji_line));
    assert(strcmp(buf, emoji_line) == 0);

    bidi_layout_free(&layout);
}

static void test_combining_zwnj_and_truncation(void)
{
    TerminalCell cells[32];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    /* Persian ZWNJ: می‌روم */
    const char *zwnj = "می\xE2\x80\x8Cروم";
    int n = fill_cells_utf8(cells, 32, zwnj);
    assert(n == 5);
    assert(cells[1].combining[0] == 0x200Cu);

    assert(bidi_analyze_line(cells, 32, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    char buf[64];
    size_t full_len = bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf));
    assert(full_len == strlen(zwnj));
    assert(strcmp(buf, zwnj) == 0);

    /* Truncation: out_cap = 4 bytes holds at most 1 two-byte Persian char + NUL (never splits UTF-8). */
    char small[4];
    size_t req = bidi_shape_run_utf8(cells, &layout, &layout.runs[0], small, sizeof(small));
    assert(req == full_len);
    assert(strcmp(small, "م") == 0);

    /* Truncation with out_cap = 1 only writes NUL. */
    char tiny[1];
    req = bidi_shape_run_utf8(cells, &layout, &layout.runs[0], tiny, sizeof(tiny));
    assert(req == full_len);
    assert(tiny[0] == '\0');

    /* Combining diacritic (fathah U+064E) on Persian letter. */
    const char *fathah = "س\xD9\x8Eلام";
    fill_cells_utf8(cells, 32, fathah);
    assert(cells[0].combining[0] == 0x064Eu);
    assert(bidi_analyze_line(cells, 32, true, &layout));
    assert(bidi_shape_run_utf8(cells, &layout, &layout.runs[0], buf, sizeof(buf)) == strlen(fathah));
    assert(strcmp(buf, fathah) == 0);

    bidi_layout_free(&layout);
}

static void test_wide_line_heap_scratch_and_reuse(void)
{
    enum { WIDE_COLS = 400 };
    TerminalCell *cells = calloc(WIDE_COLS, sizeof(*cells));
    assert(cells != NULL);
    fill_cells_utf8(cells, WIDE_COLS, "user@host:~$ سلام دنیا 12345");

    BidiLineLayout layout;
    bidi_layout_init(&layout);
    assert(bidi_analyze_line(cells, WIDE_COLS, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    /* Reuse same layout on a shorter line. */
    assert(bidi_analyze_line(cells, 40, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    bidi_layout_free(&layout);
    free(cells);
}

static void test_harfbuzz_persian_shaping(void)
{
    hb_blob_t *blob = hb_blob_create_from_file(NOTO_NASKH_PATH);
    assert(blob != NULL);
    assert(hb_blob_get_length(blob) > 0);

    hb_face_t *face = hb_face_create(blob, 0);
    hb_font_t *font = hb_font_create(face);
    assert(font != NULL);

    /* Query glyph count with NULL output buffer. */
    const char *salam = "سلام";
    size_t salam_count = bidi_hb_shape_utf8(font, salam, strlen(salam), true, NULL, 0);
    assert(salam_count > 0);

    BidiHbGlyph salam_glyphs[16];
    size_t got = bidi_hb_shape_utf8(font, salam, strlen(salam), true, salam_glyphs, 16);
    assert(got == salam_count);

    /* Shape isolated lettersس, ل, ا, م individually to prove contextual joining / ligature! */
    const char *iso_chars[4] = { "س", "ل", "ا", "م" };
    uint32_t iso_ids[4];
    for (int i = 0; i < 4; i++) {
        BidiHbGlyph g[4];
        size_t n = bidi_hb_shape_utf8(font, iso_chars[i], strlen(iso_chars[i]), true, g, 4);
        assert(n == 1);
        iso_ids[i] = g[0].glyph_id;
    }

    /* "سلام" MUST either form the 'لا' ligature (< 4 glyphs) or use connected
     * contextual glyph IDs different from the 4 isolated glyphs. */
    bool connected_or_ligated = (salam_count < 4);
    if (!connected_or_ligated) {
        /* In RTL visual order, glyphs are [م, ا, ل, س]. */
        for (size_t i = 0; i < 4; i++) {
            if (salam_glyphs[i].glyph_id != iso_ids[3 - i]) {
                connected_or_ligated = true;
                break;
            }
        }
    }
    assert(connected_or_ligated);

    /* Verify Persian-specific letters پ چ ژ گ ک ی connect contextually. */
    const char *persian = "پچگکی";
    BidiHbGlyph p_glyphs[16];
    size_t p_count = bidi_hb_shape_utf8(font, persian, strlen(persian), true, p_glyphs, 16);
    assert(p_count == 5);
    const char *p_iso[5] = { "پ", "چ", "گ", "ک", "ی" };
    int differed = 0;
    for (int i = 0; i < 5; i++) {
        BidiHbGlyph g[4];
        assert(bidi_hb_shape_utf8(font, p_iso[i], strlen(p_iso[i]), true, g, 4) == 1);
        if (p_glyphs[4 - i].glyph_id != g[0].glyph_id) {
            differed++;
        }
    }
    assert(differed >= 4);

    /* Verify ZWNJ breaks joining between می‌روم and میروم. */
    const char *with_zwnj = "می\xE2\x80\x8Cروم";
    const char *no_zwnj   = "میروم";
    BidiHbGlyph gz[16], gn[16];
    size_t nz = bidi_hb_shape_utf8(font, with_zwnj, strlen(with_zwnj), true, gz, 16);
    size_t nn = bidi_hb_shape_utf8(font, no_zwnj, strlen(no_zwnj), true, gn, 16);
    assert(nz > 0 && nn > 0);
    bool zwnj_diff = (nz != nn);
    if (!zwnj_diff) {
        for (size_t i = 0; i < nz; i++) {
            if (gz[i].glyph_id != gn[i].glyph_id) {
                zwnj_diff = true;
                break;
            }
        }
    }
    assert(zwnj_diff);

    /* Edge cases. */
    assert(bidi_hb_shape_utf8(NULL, salam, strlen(salam), true, gz, 16) == 0);
    assert(bidi_hb_shape_utf8(font, "", 0, true, gz, 16) == 0);

    hb_font_destroy(font);
    hb_face_destroy(face);
    hb_blob_destroy(blob);

    printf("HarfBuzz shaping OK (سلام -> %zu glyphs, ligature/contextual verified)\n", salam_count);
}

static void test_programming_ligatures(void)
{
    /* Verify operator character set. */
    const char *ops = "!#$%&*+-./:;<=>?@\\^|~";
    for (const char *p = ops; *p != '\0'; p++) {
        assert(bidi_codepoint_is_ligature_op((uint32_t)(unsigned char)*p));
    }
    const char *non_ops = "abcXYZ0123456789 ()[]{},\"'`_";
    for (const char *p = non_ops; *p != '\0'; p++) {
        assert(!bidi_codepoint_is_ligature_op((uint32_t)(unsigned char)*p));
    }
    assert(!bidi_codepoint_is_ligature_op(0x0633u)); /* Persian س */

    TerminalCell cells[64];
    BidiLineLayout layout;
    bidi_layout_init(&layout);

    /* Disabled ligatures fast path & backwards-compatible wrapper. */
    const char *expr = "a->b !== c => d";
    fill_cells_utf8(cells, 32, expr);
    assert(bidi_analyze_line(cells, 32, true, &layout));
    assert(!layout.has_bidi);
    assert(layout.run_count == 1);
    assert(!layout.runs[0].is_ligature && !layout.runs[0].needs_shaping);

    assert(bidi_analyze_line_ex(cells, 32, true, false, &layout));
    assert(!layout.has_bidi);
    assert(layout.run_count == 1);
    assert(!layout.runs[0].is_ligature);

    /* Enabled ligatures on pure ASCII code line (no FriBidi needed, has_bidi=false). */
    assert(bidi_analyze_line_ex(cells, 32, true, true, &layout));
    assert(!layout.has_bidi);
    assert_bijection_and_partition(&layout);

    /* Collect ligature run strings and verify exact operator slices. */
    int lig_count = 0;
    const char *expected_ligs[3] = { "->", "!==", "=>" };
    char buf[32];
    for (int r = 0; r < layout.run_count; r++) {
        const BidiRun *run = &layout.runs[r];
        if (run->is_ligature) {
            assert(!run->is_rtl);
            assert(run->needs_shaping);
            assert(run->vis_len >= 2 && run->vis_len <= 8);
            assert(lig_count < 3);
            bidi_shape_run_utf8(cells, &layout, run, buf, sizeof(buf));
            assert(strcmp(buf, expected_ligs[lig_count]) == 0);
            lig_count++;
        } else {
            assert(!run->needs_shaping);
        }
    }
    assert(lig_count == 3);

    /* Length bounds: len=1 and len>8 stay unshaped; len=8 is a ligature. */
    fill_cells_utf8(cells, 64, "a + b ================ <<<<<<<< <<<<<<<<<");
    assert(bidi_analyze_line_ex(cells, 64, true, true, &layout));
    lig_count = 0;
    for (int r = 0; r < layout.run_count; r++) {
        if (layout.runs[r].is_ligature) {
            bidi_shape_run_utf8(cells, &layout, &layout.runs[r], buf, sizeof(buf));
            assert(strcmp(buf, "<<<<<<<<") == 0);
            lig_count++;
        }
    }
    assert(lig_count == 1);

    /* Common operator tokens: <= >= :: |> <!-- --> != && || ... */
    fill_cells_utf8(cells, 64, "<= >= :: |> <!-- --> != && || ...");
    assert(bidi_analyze_line_ex(cells, 64, true, true, &layout));
    const char *common[10] = { "<=", ">=", "::", "|>", "<!--", "-->", "!=", "&&", "||", "..." };
    lig_count = 0;
    for (int r = 0; r < layout.run_count; r++) {
        if (layout.runs[r].is_ligature) {
            bidi_shape_run_utf8(cells, &layout, &layout.runs[r], buf, sizeof(buf));
            assert(lig_count < 10 && strcmp(buf, common[lig_count]) == 0);
            lig_count++;
        }
    }
    assert(lig_count == 10);

    /* Style/hyperlink/underline splits mid-operator prevent ligature merging. */
    fill_cells_utf8(cells, 16, "a->b");
    cells[1].foreground = TERM_COLOR_PACK_RGB(255, 0, 0);
    cells[2].foreground = TERM_COLOR_PACK_RGB(0, 255, 0);
    assert(bidi_analyze_line_ex(cells, 16, true, true, &layout));
    for (int r = 0; r < layout.run_count; r++) {
        assert(!layout.runs[r].is_ligature);
    }

    fill_cells_utf8(cells, 16, "a=>b");
    cells[1].hyperlink_id = 1;
    cells[2].hyperlink_id = 0;
    assert(bidi_analyze_line_ex(cells, 16, true, true, &layout));
    for (int r = 0; r < layout.run_count; r++) {
        assert(!layout.runs[r].is_ligature);
    }

    fill_cells_utf8(cells, 16, "a!=b");
    cells[1].underline_style = TERM_ULINE_SINGLE;
    cells[2].underline_style = TERM_ULINE_CURLY;
    assert(bidi_analyze_line_ex(cells, 16, true, true, &layout));
    for (int r = 0; r < layout.run_count; r++) {
        assert(!layout.runs[r].is_ligature);
    }

    fill_cells_utf8(cells, 16, "a!=b");
    cells[1].underline_color = TERM_COLOR_PACK_RGB(255, 0, 0);
    cells[2].underline_color = TERM_COLOR_PACK_RGB(0, 0, 255);
    assert(bidi_analyze_line_ex(cells, 16, true, true, &layout));
    for (int r = 0; r < layout.run_count; r++) {
        assert(!layout.runs[r].is_ligature);
    }

    /* Matching non-default hyperlink_id + underline_style still forms ligature. */
    fill_cells_utf8(cells, 16, "a=>b");
    cells[1].hyperlink_id = 7;
    cells[2].hyperlink_id = 7;
    cells[1].underline_style = TERM_ULINE_CURLY;
    cells[2].underline_style = TERM_ULINE_CURLY;
    cells[1].underline_color = TERM_COLOR_PACK_RGB(10, 200, 100);
    cells[2].underline_color = TERM_COLOR_PACK_RGB(10, 200, 100);
    assert(bidi_analyze_line_ex(cells, 16, true, true, &layout));
    lig_count = 0;
    for (int r = 0; r < layout.run_count; r++) {
        if (layout.runs[r].is_ligature) {
            bidi_shape_run_utf8(cells, &layout, &layout.runs[r], buf, sizeof(buf));
            assert(strcmp(buf, "=>") == 0);
            lig_count++;
        }
    }
    assert(lig_count == 1);

    /* Combining mark on an operator blocks ligature run. */
    fill_cells_utf8(cells, 16, "a->b");
    cells[1].combining[0] = 0x0301u;
    assert(bidi_analyze_line_ex(cells, 16, true, true, &layout));
    for (int r = 0; r < layout.run_count; r++) {
        assert(!layout.runs[r].is_ligature);
    }

    /* Wide char adjacent to ligature keeps both valid and intact. */
    fill_cells_utf8(cells, 24, "中->文");
    assert(bidi_analyze_line_ex(cells, 24, true, true, &layout));
    assert_wide_pairs_intact(cells, &layout);
    lig_count = 0;
    for (int r = 0; r < layout.run_count; r++) {
        if (layout.runs[r].is_ligature) {
            bidi_shape_run_utf8(cells, &layout, &layout.runs[r], buf, sizeof(buf));
            assert(strcmp(buf, "->") == 0);
            lig_count++;
        }
    }
    assert(lig_count == 1);

    /* Mixed Persian + code ligatures on the same line. */
    fill_cells_utf8(cells, 40, "x->y سلام z!==w");
    assert(bidi_analyze_line_ex(cells, 40, true, true, &layout));
    assert(layout.has_bidi);
    assert_bijection_and_partition(&layout);

    bool saw_rtl = false;
    int saw_arrow = 0, saw_neq = 0;
    for (int r = 0; r < layout.run_count; r++) {
        const BidiRun *run = &layout.runs[r];
        bidi_shape_run_utf8(cells, &layout, run, buf, sizeof(buf));
        if (run->is_rtl) {
            assert(!run->is_ligature && run->needs_shaping);
            assert(strcmp(buf, "سلام") == 0);
            saw_rtl = true;
        } else if (run->is_ligature) {
            assert(run->needs_shaping);
            if (strcmp(buf, "->") == 0) {
                saw_arrow++;
            } else if (strcmp(buf, "!==") == 0) {
                saw_neq++;
            } else {
                assert(false && "unexpected ligature run");
            }
        } else {
            assert(!run->needs_shaping);
        }
    }
    assert(saw_rtl && saw_arrow == 1 && saw_neq == 1);

    /* HarfBuzz LTR shaping check with DejaVu Sans Mono. */
    hb_blob_t *blob = hb_blob_create_from_file(DEJAVU_MONO_PATH);
    assert(blob != NULL && hb_blob_get_length(blob) > 0);
    hb_face_t *face = hb_face_create(blob, 0);
    hb_font_t *font = hb_font_create(face);
    assert(font != NULL);

    BidiHbGlyph g[8];
    const char *neq = "!==";
    size_t n = bidi_hb_shape_utf8(font, neq, strlen(neq), false, g, 8);
    assert(n == 3);
    for (size_t i = 0; i < n; i++) {
        assert(g[i].glyph_id != 0);
        assert(g[i].x_advance > 0);
        if (i > 0) {
            assert(g[i].cluster >= g[i - 1].cluster);
        }
    }

    hb_font_destroy(font);
    hb_face_destroy(face);
    hb_blob_destroy(blob);

    bidi_layout_free(&layout);
}

int main(void)
{
    test_fast_path_and_disabled();
    test_pure_persian_and_letters();
    test_mixed_prompt_and_english_numbers();
    test_style_splitting();
    test_wide_cjk_and_emoji_mixed_with_persian();
    test_combining_zwnj_and_truncation();
    test_wide_line_heap_scratch_and_reuse();
    test_harfbuzz_persian_shaping();
    test_programming_ligatures();
    printf("ALL BIDI TESTS PASSED\n");
    return 0;
}
