#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "terminal/terminal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration matching <harfbuzz/hb-common.h> so callers that only
 * need layout/ordering do not need HarfBuzz include paths. */
typedef struct hb_font_t hb_font_t;

/* Contiguous visual run of cells on a terminal line sharing embedding parity
 * (is_rtl), shaping requirement (needs_shaping), ligature status (is_ligature),
 * and visual cell style. */
typedef struct {
    int      vis_start;     /* first visual column (0-based, inclusive) */
    int      vis_len;       /* number of visual columns (> 0) */
    bool     is_rtl;        /* true if odd FriBidi embedding level */
    bool     needs_shaping; /* true if run requires HarfBuzz shaping (RTL script or LTR ligature) */
    bool     is_ligature;   /* true for LTR programming operator ligature runs (len 2..8) */
    uint32_t foreground;    /* packed TerminalCell foreground color */
    uint32_t background;    /* packed TerminalCell background color */
    uint16_t attributes;    /* TerminalCell attribute bitmask */
} BidiRun;

/* Per-line BiDi reordering and run-segmentation result.
 * Always initialize with bidi_layout_init() and release with bidi_layout_free().
 * A single BidiLineLayout may be reused across multiple bidi_analyze_line()
 * calls without reallocating once its internal capacity has grown. */
typedef struct {
    int      cols;       /* logical/visual column count of last analyzed line */
    bool     has_bidi;   /* false on fast path (disabled or pure LTR/ASCII line) */
    int     *v2l;        /* visual col -> logical col (length cols) */
    int     *l2v;        /* logical col -> visual col (length cols) */
    uint8_t *levels;     /* FriBidi embedding levels indexed by logical col (length cols) */
    BidiRun *runs;       /* visual runs partitioning [0, cols) in visual order */
    int      run_count;  /* number of valid entries in runs */
    int      cell_cap;   /* internal allocated capacity for v2l/l2v/levels */
    int      run_cap;    /* internal allocated capacity for runs */
} BidiLineLayout;

/* One shaped glyph produced by HarfBuzz via bidi_hb_shape_utf8(). */
typedef struct {
    uint32_t glyph_id;  /* font glyph index (post-GSUB shaping), NOT Unicode codepoint */
    uint32_t cluster;   /* byte offset in the input UTF-8 string */
    int32_t  x_advance; /* HarfBuzz position units (26.6 fixed-point by default) */
    int32_t  y_advance;
    int32_t  x_offset;
    int32_t  y_offset;
} BidiHbGlyph;

/* Initialize an empty BidiLineLayout (safe to pass to bidi_layout_free()). */
void bidi_layout_init(BidiLineLayout *layout);

/* Free all heap allocations owned by layout and reset it to empty. */
void bidi_layout_free(BidiLineLayout *layout);

/* Returns true if codepoint belongs to a script requiring contextual shaping
 * (Arabic/Persian, Syriac, NKo, Mandaic, Mongolian, Arabic presentation/ext). */
bool bidi_codepoint_needs_shaping(uint32_t codepoint);

/* Returns true if codepoint is in the standard programming ligature operator set:
 * ! # $ % & * + - . / : ; < = > ? @ \ ^ | ~ */
bool bidi_codepoint_is_ligature_op(uint32_t cp);

/* Analyze one terminal line with ECMA-48 / standard terminal LTR base direction
 * (FRIBIDI_PAR_LTR).
 *
 * - bidi_analyze_line_ex() additionally detects contiguous LTR programming
 *   operator ligature runs (length 2..8, matching fg/bg/attributes/hyperlink/
 *   underline style, no wide chars or combining marks) when ligatures_enabled
 *   is true, emitting them with is_rtl = false, needs_shaping = true,
 *   is_ligature = true while keeping normal ASCII/code cells unshaped.
 * - bidi_analyze_line() calls bidi_analyze_line_ex(..., false, out) for
 *   backwards compatibility.
 * - If bidi_enabled is false, or if the line contains no RTL/shaping codepoints,
 *   skips FriBidi: sets out->has_bidi = false, fills identity v2l/l2v, zeroes
 *   levels, and emits LTR runs (still detecting ligatures if ligatures_enabled).
 * - Wide character pairs (width == 2 followed by width == 0 continuation cell)
 *   are reordered as atomic units so pairs are never split or reversed.
 * - Empty cells (codepoint == 0) are treated as neutral spaces (0x20).
 *
 * Returns true on success (out is populated), or false on invalid args / OOM.
 * Note: out->has_bidi indicates whether BiDi/RTL shaping is actually present. */
bool bidi_analyze_line_ex(const TerminalCell *cells,
                          int cols,
                          bool bidi_enabled,
                          bool ligatures_enabled,
                          BidiLineLayout *out);

bool bidi_analyze_line(const TerminalCell *cells,
                       int cols,
                       bool enabled,
                       BidiLineLayout *out);

/* Map a visual column [0, cols) to its logical column [0, cols).
 * Out-of-range values are returned unchanged. */
int bidi_visual_to_logical(const BidiLineLayout *layout, int vis_col);

/* Map a logical column [0, cols) to its visual column [0, cols).
 * Out-of-range values are returned unchanged. */
int bidi_logical_to_visual(const BidiLineLayout *layout, int log_col);

/* Extract the run's text as NUL-terminated UTF-8 in LOGICAL order, suitable
 * for passing directly to HarfBuzz / SDL3_ttf (with TTF_DIRECTION_RTL for RTL
 * runs). Preserves combining marks (combining[0..1], including ZWNJ U+200C),
 * skips wide-char continuation cells (width == 0), and converts empty cells
 * (codepoint == 0) to ASCII space (0x20).
 *
 * Returns the full required UTF-8 byte length (excluding the trailing NUL).
 * Never splits a multi-byte UTF-8 sequence when truncating to out_cap. */
size_t bidi_shape_run_utf8(const TerminalCell *cells,
                           const BidiLineLayout *layout,
                           const BidiRun *run,
                           char *out_utf8,
                           size_t out_cap);

/* Shape a UTF-8 string using HarfBuzz (hb_buffer_create / hb_buffer_add_utf8 /
 * hb_buffer_guess_segment_properties / hb_shape).
 * When is_rtl is true, forces HB_DIRECTION_RTL before shaping so Persian/Arabic
 * runs (including leading neutral punctuation) shape right-to-left cleanly.
 *
 * Writes up to out_cap glyphs into out_glyphs (may be NULL when out_cap == 0 to
 * query the glyph count). Returns the total number of shaped glyphs produced,
 * or 0 on error / empty input. */
size_t bidi_hb_shape_utf8(hb_font_t *font,
                          const char *utf8,
                          size_t utf8_len,
                          bool is_rtl,
                          BidiHbGlyph *out_glyphs,
                          size_t out_cap);

#ifdef __cplusplus
}
#endif
