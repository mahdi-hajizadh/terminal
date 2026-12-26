#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "terminal/terminal.h"

/* Saved cursor state (DECSC/DECRC and CSI s/u). */
typedef struct {
    int row;
    int col;
    bool pending_wrap;
    uint32_t fg;
    uint32_t bg;
    uint32_t underline_color;
    uint16_t attrs;
    uint16_t hyperlink_id;
    uint8_t underline_style;
    bool origin_mode;
    uint8_t charset_g0; /* 0 = ASCII, 1 = DEC Special Graphics */
    uint8_t charset_g1;
    uint8_t active_gl;  /* 0 = G0, 1 = G1 */
} ScreenSavedCursor;

#define TERM_GRAPHEME_BUCKETS (TERM_MAX_GRAPHEMES * 2u)

typedef struct {
    uint32_t cps[TERM_MAX_GRAPHEME_CPS];
    uint8_t  len;
} GraphemeEntry;

typedef struct {
    GraphemeEntry entries[TERM_MAX_GRAPHEMES];
    uint16_t      buckets[TERM_GRAPHEME_BUCKETS]; /* 0 = empty, else entry_idx + 1 */
    uint16_t      count;
    uint16_t      next_evict;
} GraphemeTable;

/* One screen buffer (primary or alternate).
 * Primary optionally owns a circular scrollback ring; alternate has none. */
typedef struct {
    int cols;
    int rows;
    int cursor_row;
    int cursor_col;
    bool pending_wrap;
    bool has_base_cell; /* true immediately after writing a base cell */
    bool pending_zwj;   /* true after U+200D ZWJ attached to preceding base cell */
    int scroll_top;     /* 0-based inclusive */
    int scroll_bottom;  /* 0-based inclusive */
    int margin_left;    /* 0-based inclusive (DECSLRM ?69) */
    int margin_right;   /* 0-based inclusive (DECSLRM ?69) */
    TerminalLine *lines;

    /* Shared grapheme cluster table owned by Terminal (may be NULL until used). */
    GraphemeTable **graphemes_ptr;

    /* Scrollback ring (only used on primary screen; cap == 0 on alt) */
    TerminalLine *sb_lines;
    int sb_cap;
    int sb_head;        /* ring index of oldest stored line */
    int sb_count;       /* number of valid lines in ring */
    uint64_t sb_dropped; /* monotonic count of evicted/dropped scrollback lines */

    /* Kitty keyboard protocol per-screen flag stack */
    uint32_t kbd_stack[TERM_KITTY_KBD_STACK];
    uint8_t kbd_stack_len;

    ScreenSavedCursor saved;     /* DECSC / DECRC */
    ScreenSavedCursor csi_saved; /* CSI s / CSI u */
} ScreenBuffer;

/* Returns display column width of a Unicode codepoint:
 *   -1 for non-printable / control / unassigned (caller MUST handle < 0),
 *    0 for combining / zero-width marks,
 *    1 for normal characters,
 *    2 for wide (CJK/fullwidth) characters. */
int terminal_char_width(uint32_t codepoint);

/* Screen buffer lifecycle */
bool screen_init(ScreenBuffer *sb, int cols, int rows, int scrollback_cap);
void screen_destroy(ScreenBuffer *sb);
bool screen_resize(ScreenBuffer *sb, int new_cols, int new_rows);
bool screen_resize_reflow(ScreenBuffer *sb, int new_cols, int new_rows);
void screen_clear_dirty(ScreenBuffer *sb);
void screen_mark_all_dirty(ScreenBuffer *sb);

/* Cell / line helpers */
void screen_fill_line(TerminalLine *line, int cols, uint32_t bg);
void screen_clear_scrollback(ScreenBuffer *sb);
void screen_erase_display(ScreenBuffer *sb, int mode, uint32_t bg);
void screen_erase_line(ScreenBuffer *sb, int mode, uint32_t bg);
void screen_erase_chars(ScreenBuffer *sb, int count, uint32_t bg);
void screen_insert_chars(ScreenBuffer *sb, int count, uint32_t bg);
void screen_delete_chars(ScreenBuffer *sb, int count, uint32_t bg);
void screen_insert_lines(ScreenBuffer *sb, int count, uint32_t bg);
void screen_delete_lines(ScreenBuffer *sb, int count, uint32_t bg);
void screen_scroll_up(ScreenBuffer *sb, int top, int bottom, int count,
                      bool save_to_scrollback, uint32_t bg);
void screen_scroll_down(ScreenBuffer *sb, int top, int bottom, int count,
                        uint32_t bg);

/* Character placement */
void screen_put_codepoint(ScreenBuffer *sb, uint32_t cp,
                          uint32_t fg, uint32_t bg, uint16_t attrs,
                          uint32_t ul_color, uint8_t ul_style,
                          uint16_t hyperlink_id,
                          bool auto_wrap, bool insert_mode,
                          bool save_to_scrollback, uint32_t erase_bg);

/* Read-only line lookup by absolute index [0, sb_count + rows - 1]. */
const TerminalLine *screen_get_abs_line(const ScreenBuffer *sb, int abs_row);

/* Grapheme table lifecycle */
void grapheme_table_destroy(GraphemeTable *gt);
void grapheme_table_clear(GraphemeTable *gt);

/* Encodes a cell's full UTF-8 text (grapheme cluster or codepoint + combining[2]). */
size_t screen_cell_utf8(const GraphemeTable *gt, const TerminalCell *cell,
                        char *out, size_t cap);

/* Selection text extraction helper. */
char *screen_extract_text(const ScreenBuffer *sb,
                          int start_row, int start_col,
                          int end_row, int end_col);

/* Rectangular/block selection extraction helper. */
char *screen_extract_rect(const ScreenBuffer *sb,
                          int start_abs_row, int start_col,
                          int end_abs_row, int end_col);

/* Scrollback + live screen search helper. */
size_t screen_search(const ScreenBuffer *sb,
                     const char *utf8_needle,
                     bool case_sensitive,
                     TerminalSearchMatch *out,
                     size_t max_matches);
