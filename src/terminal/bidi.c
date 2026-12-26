#include "terminal/bidi.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <fribidi.h>
#include <hb.h>

#include "terminal/utf8.h"

#define BIDI_STACK_COLS 256

static inline bool is_rtl_or_bidi_codepoint(uint32_t cp)
{
    if (cp < 0x0590u) {
        return false;
    }
    /* Hebrew, Arabic, Syriac, Thaana, NKo, Samaritan, Mandaic, Arabic Ext-A/B */
    if (cp <= 0x08FFu) {
        return true;
    }
    /* Mongolian (contextual joining) */
    if (cp >= 0x1800u && cp <= 0x18AFu) {
        return true;
    }
    /* LRM, RLM */
    if (cp >= 0x200Eu && cp <= 0x200Fu) {
        return true;
    }
    /* LRE, RLE, PDF, LRO, RLO */
    if (cp >= 0x202Au && cp <= 0x202Eu) {
        return true;
    }
    /* LRI, RLI, FSI, PDI */
    if (cp >= 0x2066u && cp <= 0x2069u) {
        return true;
    }
    /* Hebrew & Arabic Presentation Forms-A */
    if (cp >= 0xFB1Du && cp <= 0xFDFFu) {
        return true;
    }
    /* Arabic Presentation Forms-B */
    if (cp >= 0xFE70u && cp <= 0xFEFFu) {
        return true;
    }
    /* SMP RTL scripts (incl. Arabic Ext-C U+10EC0..U+10EFF) */
    if (cp >= 0x10800u && cp <= 0x10FFFu) {
        return true;
    }
    /* Mende Kikakui, Adlam, Arabic Mathematical Alphabetic Symbols */
    if (cp >= 0x1E800u && cp <= 0x1EEFFu) {
        return true;
    }
    return false;
}

bool bidi_codepoint_needs_shaping(uint32_t cp)
{
    if (cp < 0x0600u) {
        return false;
    }
    /* Arabic (includes Persian پ چ ژ گ ک ی), Syriac, Arabic Supplement */
    if (cp <= 0x077Fu) {
        return true;
    }
    /* NKo */
    if (cp >= 0x07C0u && cp <= 0x07FFu) {
        return true;
    }
    /* Mandaic, Syriac Supplement, Arabic Extended-B, Arabic Extended-A */
    if (cp >= 0x0840u && cp <= 0x08FFu) {
        return true;
    }
    /* Mongolian */
    if (cp >= 0x1800u && cp <= 0x18AFu) {
        return true;
    }
    /* Arabic Presentation Forms-A */
    if (cp >= 0xFB50u && cp <= 0xFDFFu) {
        return true;
    }
    /* Arabic Presentation Forms-B */
    if (cp >= 0xFE70u && cp <= 0xFEFFu) {
        return true;
    }
    /* Arabic Extended-C */
    if (cp >= 0x10EC0u && cp <= 0x10EFFu) {
        return true;
    }
    return false;
}

bool bidi_codepoint_is_ligature_op(uint32_t cp)
{
    switch (cp) {
    case '!':
    case '#':
    case '$':
    case '%':
    case '&':
    case '*':
    case '+':
    case '-':
    case '.':
    case '/':
    case ':':
    case ';':
    case '<':
    case '=':
    case '>':
    case '?':
    case '@':
    case '\\':
    case '^':
    case '|':
    case '~':
        return true;
    default:
        return false;
    }
}

static inline bool cell_may_trigger_bidi(const TerminalCell *cell)
{
    return is_rtl_or_bidi_codepoint(cell->codepoint) ||
           is_rtl_or_bidi_codepoint(cell->combining[0]) ||
           is_rtl_or_bidi_codepoint(cell->combining[1]);
}

static inline bool cell_needs_shaping(const TerminalCell *cell)
{
    return bidi_codepoint_needs_shaping(cell->codepoint) ||
           bidi_codepoint_needs_shaping(cell->combining[0]) ||
           bidi_codepoint_needs_shaping(cell->combining[1]);
}

static inline bool cell_same_style(const TerminalCell *a, const TerminalCell *b)
{
    return a->foreground == b->foreground &&
           a->background == b->background &&
           a->attributes == b->attributes;
}

static inline bool cell_same_ligature_style(const TerminalCell *a, const TerminalCell *b)
{
    return a->foreground == b->foreground &&
           a->background == b->background &&
           a->attributes == b->attributes &&
           a->hyperlink_id == b->hyperlink_id &&
           a->underline_style == b->underline_style &&
           a->underline_color == b->underline_color;
}

static inline bool cell_is_ligature_op(const TerminalCell *cell)
{
    return cell->width == 1 &&
           cell->combining[0] == 0 &&
           cell->combining[1] == 0 &&
           bidi_codepoint_is_ligature_op(cell->codepoint);
}

static inline int style_cell_index(const TerminalCell *cells, int lc)
{
    /* Keep wide-char continuation cells bound to their base cell's style. */
    if (cells[lc].width == 0 && lc > 0 && cells[lc - 1].width == 2) {
        return lc - 1;
    }
    return lc;
}

void bidi_layout_init(BidiLineLayout *layout)
{
    if (!layout) {
        return;
    }
    memset(layout, 0, sizeof(*layout));
}

void bidi_layout_free(BidiLineLayout *layout)
{
    if (!layout) {
        return;
    }
    free(layout->v2l);
    free(layout->l2v);
    free(layout->levels);
    free(layout->runs);
    memset(layout, 0, sizeof(*layout));
}

static bool ensure_cell_capacity(BidiLineLayout *layout, int cols)
{
    if (cols <= layout->cell_cap) {
        return true;
    }
    int *new_v2l = realloc(layout->v2l, (size_t)cols * sizeof(*new_v2l));
    if (!new_v2l) {
        return false;
    }
    layout->v2l = new_v2l;

    int *new_l2v = realloc(layout->l2v, (size_t)cols * sizeof(*new_l2v));
    if (!new_l2v) {
        return false;
    }
    layout->l2v = new_l2v;

    uint8_t *new_levels = realloc(layout->levels, (size_t)cols * sizeof(*new_levels));
    if (!new_levels) {
        return false;
    }
    layout->levels = new_levels;
    layout->cell_cap = cols;
    return true;
}

static bool ensure_run_capacity(BidiLineLayout *layout, int needed)
{
    if (needed <= layout->run_cap) {
        return true;
    }
    int new_cap = layout->run_cap > 0 ? layout->run_cap : 8;
    while (new_cap < needed) {
        if (new_cap > INT_MAX / 2) {
            new_cap = needed;
            break;
        }
        new_cap *= 2;
    }
    BidiRun *new_runs = realloc(layout->runs, (size_t)new_cap * sizeof(*new_runs));
    if (!new_runs) {
        return false;
    }
    layout->runs = new_runs;
    layout->run_cap = new_cap;
    return true;
}

static bool push_run(BidiLineLayout *layout,
                     int vis_start,
                     int vis_len,
                     bool is_rtl,
                     bool needs_shaping,
                     bool is_ligature,
                     const TerminalCell *style_cell)
{
    if (!ensure_run_capacity(layout, layout->run_count + 1)) {
        return false;
    }
    BidiRun *run = &layout->runs[layout->run_count++];
    run->vis_start = vis_start;
    run->vis_len = vis_len;
    run->is_rtl = is_rtl;
    run->needs_shaping = needs_shaping;
    run->is_ligature = is_ligature;
    run->foreground = style_cell->foreground;
    run->background = style_cell->background;
    run->attributes = style_cell->attributes;
    return true;
}

static bool emit_ltr_span_with_ligatures(const TerminalCell *cells,
                                         BidiLineLayout *layout,
                                         int span_start,
                                         int span_end,
                                         bool base_needs_shaping,
                                         const TerminalCell *style_cell)
{
    int seg_start = span_start;
    bool seg_shaping = base_needs_shaping;
    int k = span_start;

    while (k < span_end) {
        int lc = layout->v2l[k];
        if (!cell_is_ligature_op(&cells[lc])) {
            if (cell_needs_shaping(&cells[lc])) {
                seg_shaping = true;
            }
            k++;
            continue;
        }

        /* Measure maximal contiguous operator run with matching full style
         * (fg/bg/attrs/hyperlink_id/underline_style/underline_color). */
        const TerminalCell *op_style = &cells[lc];
        int op_end = k + 1;
        while (op_end < span_end) {
            int olc = layout->v2l[op_end];
            if (!cell_is_ligature_op(&cells[olc]) ||
                !cell_same_ligature_style(&cells[olc], op_style)) {
                break;
            }
            op_end++;
        }

        int op_len = op_end - k;
        if (op_len >= 2 && op_len <= 8) {
            if (k > seg_start) {
                if (!push_run(layout, seg_start, k - seg_start,
                              false, seg_shaping, false, style_cell)) {
                    return false;
                }
            }
            if (!push_run(layout, k, op_len,
                          false, true, true, op_style)) {
                return false;
            }
            seg_start = op_end;
            seg_shaping = false;
        }
        k = op_end;
    }

    if (span_end > seg_start) {
        if (!push_run(layout, seg_start, span_end - seg_start,
                      false, seg_shaping, false, style_cell)) {
            return false;
        }
    }
    return true;
}

static bool build_runs(const TerminalCell *cells,
                       BidiLineLayout *layout,
                       bool ligatures_enabled)
{
    int cols = layout->cols;
    layout->run_count = 0;
    if (cols <= 0) {
        return true;
    }

    int i = 0;
    while (i < cols) {
        int start_lc = layout->v2l[i];
        int start_style_lc = style_cell_index(cells, start_lc);
        const TerminalCell *style_cell = &cells[start_style_lc];
        bool is_rtl = (layout->levels[start_lc] & 1u) != 0;
        bool needs_shaping = cell_needs_shaping(&cells[start_lc]);

        int j = i + 1;
        while (j < cols) {
            int lc = layout->v2l[j];
            bool j_rtl = (layout->levels[lc] & 1u) != 0;
            if (j_rtl != is_rtl) {
                break;
            }
            int slc = style_cell_index(cells, lc);
            if (!cell_same_style(&cells[slc], style_cell)) {
                break;
            }
            if (cell_needs_shaping(&cells[lc])) {
                needs_shaping = true;
            }
            j++;
        }

        if (!is_rtl && ligatures_enabled) {
            if (!emit_ltr_span_with_ligatures(cells, layout, i, j,
                                              false, style_cell)) {
                return false;
            }
        } else {
            if (!push_run(layout, i, j - i, is_rtl, needs_shaping, false, style_cell)) {
                return false;
            }
        }

        i = j;
    }

    return true;
}

static void fill_identity(BidiLineLayout *layout, int cols)
{
    for (int i = 0; i < cols; i++) {
        layout->v2l[i] = i;
        layout->l2v[i] = i;
        layout->levels[i] = 0;
    }
    layout->has_bidi = false;
}

bool bidi_analyze_line_ex(const TerminalCell *cells,
                          int cols,
                          bool bidi_enabled,
                          bool ligatures_enabled,
                          BidiLineLayout *out)
{
    if (!out || cols < 0 || (cols > 0 && !cells)) {
        return false;
    }

    if (cols == 0) {
        out->cols = 0;
        out->has_bidi = false;
        out->run_count = 0;
        return true;
    }

    if (!ensure_cell_capacity(out, cols)) {
        return false;
    }
    out->cols = cols;

    bool maybe_bidi = false;
    if (bidi_enabled) {
        for (int i = 0; i < cols; i++) {
            if (cell_may_trigger_bidi(&cells[i])) {
                maybe_bidi = true;
                break;
            }
        }
    }

    /* Fast path: disabled or pure LTR/ASCII/CJK line. */
    if (!bidi_enabled || !maybe_bidi) {
        fill_identity(out, cols);
        return build_runs(cells, out, ligatures_enabled);
    }

    /* Scratch arrays (stack for normal widths, heap for very wide lines). */
    FriBidiChar     s_chars[BIDI_STACK_COLS];
    FriBidiStrIndex s_unit_v2l[BIDI_STACK_COLS];
    FriBidiLevel    s_unit_levels[BIDI_STACK_COLS];
    int             s_unit_col[BIDI_STACK_COLS];
    uint8_t         s_unit_width[BIDI_STACK_COLS];

    FriBidiChar     *chars       = s_chars;
    FriBidiStrIndex *unit_v2l    = s_unit_v2l;
    FriBidiLevel    *unit_levels = s_unit_levels;
    int             *unit_col    = s_unit_col;
    uint8_t         *unit_width  = s_unit_width;
    bool             heap_scratch = (cols > BIDI_STACK_COLS);

    if (heap_scratch) {
        chars       = malloc((size_t)cols * sizeof(*chars));
        unit_v2l    = malloc((size_t)cols * sizeof(*unit_v2l));
        unit_levels = malloc((size_t)cols * sizeof(*unit_levels));
        unit_col    = malloc((size_t)cols * sizeof(*unit_col));
        unit_width  = malloc((size_t)cols * sizeof(*unit_width));
        if (!chars || !unit_v2l || !unit_levels || !unit_col || !unit_width) {
            free(chars);
            free(unit_v2l);
            free(unit_levels);
            free(unit_col);
            free(unit_width);
            return false;
        }
    }

    /* Collapse wide char pairs (width == 2 + width == 0) into atomic units
     * so FriBidi can never split or reverse a wide character pair. */
    int unit_count = 0;
    for (int col = 0; col < cols; ) {
        uint32_t cp = cells[col].codepoint;
        uint8_t w = 1;
        if (cells[col].width == 2 && col + 1 < cols && cells[col + 1].width == 0) {
            w = 2;
        }
        chars[unit_count] = (cp == 0) ? (FriBidiChar)0x20u : (FriBidiChar)cp;
        unit_col[unit_count] = col;
        unit_width[unit_count] = w;
        unit_count++;
        col += w;
    }

    FriBidiParType base_dir = FRIBIDI_PAR_LTR;
    FriBidiLevel max_level_plus_1 = fribidi_log2vis(
        chars,
        (FriBidiStrIndex)unit_count,
        &base_dir,
        NULL,         /* visual_str not needed */
        NULL,         /* l2v derived directly after wide expansion */
        unit_v2l,
        unit_levels
    );

    if (max_level_plus_1 == 0) {
        if (heap_scratch) {
            free(chars);
            free(unit_v2l);
            free(unit_levels);
            free(unit_col);
            free(unit_width);
        }
        fill_identity(out, cols);
        return build_runs(cells, out, ligatures_enabled);
    }

    /* Expand unit reordering back to column-level v2l, l2v, and levels. */
    bool any_rtl_or_reordered = false;
    bool any_shaping = false;
    int vis = 0;
    for (int vu = 0; vu < unit_count; vu++) {
        int lu = (int)unit_v2l[vu];
        int base_col = unit_col[lu];
        uint8_t w = unit_width[lu];
        FriBidiLevel raw_lvl = unit_levels[lu];
        uint8_t lvl = raw_lvl > 0 ? (uint8_t)raw_lvl : 0u;

        if ((lvl & 1u) != 0) {
            any_rtl_or_reordered = true;
        }

        out->v2l[vis] = base_col;
        out->levels[base_col] = lvl;
        if (vis != base_col) {
            any_rtl_or_reordered = true;
        }
        if (cell_needs_shaping(&cells[base_col])) {
            any_shaping = true;
        }
        vis++;

        if (w == 2) {
            int cont_col = base_col + 1;
            out->v2l[vis] = cont_col;
            out->levels[cont_col] = lvl;
            if (vis != cont_col) {
                any_rtl_or_reordered = true;
            }
            vis++;
        }
    }

    for (int v = 0; v < cols; v++) {
        out->l2v[out->v2l[v]] = v;
    }

    out->has_bidi = any_rtl_or_reordered || any_shaping;

    if (heap_scratch) {
        free(chars);
        free(unit_v2l);
        free(unit_levels);
        free(unit_col);
        free(unit_width);
    }

    return build_runs(cells, out, ligatures_enabled);
}

bool bidi_analyze_line(const TerminalCell *cells,
                       int cols,
                       bool enabled,
                       BidiLineLayout *out)
{
    return bidi_analyze_line_ex(cells, cols, enabled, false, out);
}

int bidi_visual_to_logical(const BidiLineLayout *layout, int vis_col)
{
    if (!layout || vis_col < 0 || vis_col >= layout->cols) {
        return vis_col;
    }
    if (!layout->has_bidi || !layout->v2l) {
        return vis_col;
    }
    return layout->v2l[vis_col];
}

int bidi_logical_to_visual(const BidiLineLayout *layout, int log_col)
{
    if (!layout || log_col < 0 || log_col >= layout->cols) {
        return log_col;
    }
    if (!layout->has_bidi || !layout->l2v) {
        return log_col;
    }
    return layout->l2v[log_col];
}

static void emit_cp_utf8(uint32_t cp,
                         char *out_utf8,
                         size_t out_cap,
                         size_t *pos,
                         size_t *total,
                         bool *truncated)
{
    char tmp[4];
    size_t n = utf8_encode(cp, tmp);
    *total += n;
    if (!(*truncated) && out_utf8 && out_cap > 0) {
        if (*pos + n < out_cap) {
            memcpy(out_utf8 + *pos, tmp, n);
            *pos += n;
        } else {
            *truncated = true;
        }
    }
}

size_t bidi_shape_run_utf8(const TerminalCell *cells,
                           const BidiLineLayout *layout,
                           const BidiRun *run,
                           char *out_utf8,
                           size_t out_cap)
{
    if (out_utf8 && out_cap > 0) {
        out_utf8[0] = '\0';
    }
    if (!cells || !layout || !run || !layout->v2l) {
        return 0;
    }
    if (run->vis_start < 0 || run->vis_len <= 0 ||
        run->vis_start > layout->cols - run->vis_len) {
        return 0;
    }

    size_t pos = 0;
    size_t total = 0;
    bool truncated = false;

    for (int step = 0; step < run->vis_len; step++) {
        /* For RTL runs, visual order runs right-to-left relative to logical
         * order, so walking vis_start + vis_len - 1 down to vis_start emits
         * the exact logical-order Unicode sequence expected by HarfBuzz. */
        int vis = run->is_rtl
            ? (run->vis_start + run->vis_len - 1 - step)
            : (run->vis_start + step);
        int lc = layout->v2l[vis];
        const TerminalCell *cell = &cells[lc];

        if (cell->width == 0) {
            continue;
        }

        uint32_t base_cp = (cell->codepoint == 0) ? 0x20u : cell->codepoint;
        emit_cp_utf8(base_cp, out_utf8, out_cap, &pos, &total, &truncated);

        for (int m = 0; m < 2; m++) {
            if (cell->combining[m] != 0) {
                emit_cp_utf8(cell->combining[m], out_utf8, out_cap,
                             &pos, &total, &truncated);
            }
        }
    }

    if (out_utf8 && out_cap > 0) {
        out_utf8[pos] = '\0';
    }
    return total;
}

size_t bidi_hb_shape_utf8(hb_font_t *font,
                          const char *utf8,
                          size_t utf8_len,
                          bool is_rtl,
                          BidiHbGlyph *out_glyphs,
                          size_t out_cap)
{
    if (!font || !utf8 || utf8_len == 0 || utf8_len > (size_t)INT_MAX) {
        return 0;
    }

    hb_buffer_t *buf = hb_buffer_create();
    if (!buf || !hb_buffer_allocation_successful(buf)) {
        if (buf) {
            hb_buffer_destroy(buf);
        }
        return 0;
    }

    hb_buffer_add_utf8(buf, utf8, (int)utf8_len, 0, (int)utf8_len);
    hb_buffer_guess_segment_properties(buf);
    if (is_rtl) {
        hb_buffer_set_direction(buf, HB_DIRECTION_RTL);
    }

    hb_shape(font, buf, NULL, 0);

    unsigned int glyph_count = 0;
    hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &glyph_count);
    hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &glyph_count);

    if (out_glyphs && out_cap > 0 && info && pos) {
        size_t copy_n = glyph_count < out_cap ? (size_t)glyph_count : out_cap;
        for (size_t i = 0; i < copy_n; i++) {
            out_glyphs[i].glyph_id = info[i].codepoint;
            out_glyphs[i].cluster = info[i].cluster;
            out_glyphs[i].x_advance = pos[i].x_advance;
            out_glyphs[i].y_advance = pos[i].y_advance;
            out_glyphs[i].x_offset = pos[i].x_offset;
            out_glyphs[i].y_offset = pos[i].y_offset;
        }
    }

    hb_buffer_destroy(buf);
    return (size_t)glyph_count;
}
