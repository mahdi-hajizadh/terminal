#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Color encoding (uint32_t):
 *   bits 24..31: kind (0 = default, 1 = palette index, 2 = 24-bit RGB)
 *   for kind == 1: bits 0..7 = palette index (0..255)
 *   for kind == 2: bits 16..23 = R, bits 8..15 = G, bits 0..7 = B */
#define TERM_COLOR_DEFAULT 0u
#define TERM_COLOR_INDEX   1u
#define TERM_COLOR_RGB     2u

#define TERM_COLOR_TYPE(c)       (((uint32_t)(c) >> 24) & 0xFFu)
#define TERM_COLOR_PACK_INDEX(i) ((TERM_COLOR_INDEX << 24) | ((uint32_t)(i) & 0xFFu))
#define TERM_COLOR_PACK_RGB(r, g, b) \
    ((TERM_COLOR_RGB << 24) | (((uint32_t)(r) & 0xFFu) << 16) | \
     (((uint32_t)(g) & 0xFFu) << 8) | ((uint32_t)(b) & 0xFFu))
#define TERM_COLOR_INDEX_VAL(c)  ((uint8_t)((uint32_t)(c) & 0xFFu))
#define TERM_COLOR_R(c)          ((uint8_t)(((uint32_t)(c) >> 16) & 0xFFu))
#define TERM_COLOR_G(c)          ((uint8_t)(((uint32_t)(c) >> 8) & 0xFFu))
#define TERM_COLOR_B(c)          ((uint8_t)((uint32_t)(c) & 0xFFu))

/* Cell attribute flags (TerminalCell.attributes) */
#define TERM_ATTR_BOLD          (1u << 0)
#define TERM_ATTR_UNDERLINE     (1u << 1)
#define TERM_ATTR_INVERSE       (1u << 2)
#define TERM_ATTR_DIM           (1u << 3)
#define TERM_ATTR_ITALIC        (1u << 4)
#define TERM_ATTR_STRIKETHROUGH (1u << 5)
#define TERM_ATTR_BLINK         (1u << 6)
#define TERM_ATTR_HIDDEN        (1u << 7)

/* Cursor style (DECSCUSR: CSI Ps SP q) */
typedef enum {
    TERM_CURSOR_BLOCK_BLINK     = 1, /* Ps = 0 or 1 */
    TERM_CURSOR_BLOCK           = 2, /* Ps = 2 */
    TERM_CURSOR_UNDERLINE_BLINK = 3, /* Ps = 3 */
    TERM_CURSOR_UNDERLINE       = 4, /* Ps = 4 */
    TERM_CURSOR_BAR_BLINK       = 5, /* Ps = 5 */
    TERM_CURSOR_BAR             = 6  /* Ps = 6 */
} TermCursorStyle;

/* Mouse tracking mode (DECSET ?9 / ?1000 / ?1002 / ?1003) */
typedef enum {
    TERM_MOUSE_NONE   = 0,
    TERM_MOUSE_X10    = 1, /* ?9 */
    TERM_MOUSE_NORMAL = 2, /* ?1000 */
    TERM_MOUSE_BUTTON = 3, /* ?1002 */
    TERM_MOUSE_ANY    = 4  /* ?1003 */
} TermMouseMode;

#define TERM_DEFAULT_SCROLLBACK 10000
#define TERM_MAX_TITLE_BYTES    512

/* color: top byte = 0 default, 1 palette index, 2 RGB */
typedef struct {
    uint32_t codepoint;    /* 0 = empty/erased cell, 0x20 = explicit space */
    uint32_t combining[2]; /* up to 2 combining codepoints, 0 = unused */
    uint32_t foreground;
    uint32_t background;
    uint16_t attributes;
    uint8_t  width;        /* 1, 2, or 0 for the second half of a wide cell */
} TerminalCell;

typedef struct {
    TerminalCell *cells;
    bool wrapped;          /* true if line soft-wrapped onto the next line */
    bool dirty;            /* set on mutation, cleared by renderer */
} TerminalLine;

/* Read-only view of the active screen and frontend-relevant modes.
 * Remains valid until the next terminal_feed() or terminal_resize(). */
typedef struct {
    int columns;
    int rows;
    int cursor_row;        /* 0-based on active screen */
    int cursor_col;        /* 0-based on active screen */
    bool cursor_visible;   /* DECTCEM (?25) */
    bool app_cursor_keys;  /* DECCKM (?1) */
    bool bracketed_paste;  /* ?2004 */
    bool alt_screen;       /* ?1049 active */
    bool pending_wrap;     /* deferred auto-wrap at right margin */
    TermCursorStyle cursor_style; /* DECSCUSR cursor shape/blink */
    TermMouseMode mouse_mode;     /* ?9 / ?1000 / ?1002 / ?1003 */
    bool mouse_sgr;        /* ?1006 SGR extended mouse encoding */
    bool focus_events;     /* ?1004 focus in/out reporting */
    bool sync_output;      /* ?2026 synchronized output (BSU/ESU) */
    uint64_t generation;   /* incremented whenever visible state changes */
    const TerminalLine *lines; /* array of `rows` live lines */
} TerminalScreen;

typedef struct Terminal Terminal;

/* Fixed-format replies to DSR/DA written back to the PTY.
 * Never echoes untrusted PTY output. */
typedef void (*TerminalReplyFn)(void *user, const uint8_t *data, size_t len);

/* Sanitized UTF-8 window title callback (C0/DEL/C1 stripped, <= 512 bytes). */
typedef void (*TerminalTitleFn)(void *user, const char *utf8_title);

typedef struct {
    int columns;
    int rows;
    int scrollback_lines;  /* 0 uses TERM_DEFAULT_SCROLLBACK (10,000) */
    TerminalReplyFn reply; /* may be NULL */
    TerminalTitleFn title; /* may be NULL */
    void *user;
} TerminalConfig;

Terminal *terminal_create(const TerminalConfig *config);
void terminal_feed(Terminal *t, const uint8_t *data, size_t len);
bool terminal_resize(Terminal *t, int columns, int rows);
const TerminalScreen *terminal_screen(const Terminal *t);
void terminal_destroy(Terminal *t);

/* Clears `dirty` on all live screen lines and stored scrollback lines. */
void terminal_clear_dirty(Terminal *t);

/* Mode, cursor, and dirty/generation getters */
uint64_t terminal_generation(const Terminal *t);
void terminal_cursor_pos(const Terminal *t, int *row, int *col);
bool terminal_cursor_visible(const Terminal *t);
bool terminal_app_cursor_keys(const Terminal *t);
bool terminal_bracketed_paste(const Terminal *t);
bool terminal_alt_screen(const Terminal *t);
bool terminal_sync_output(const Terminal *t);
TermMouseMode terminal_mouse_mode(const Terminal *t);
bool terminal_mouse_sgr(const Terminal *t);
bool terminal_focus_events(const Terminal *t);
TermCursorStyle terminal_cursor_style(const Terminal *t);

/* Scrollback access:
 *   terminal_scrollback_count() returns 0 while the alternate screen is active.
 *   scrollback_offset is lines scrolled up from bottom (0 = live screen);
 *   it is clamped to [0, terminal_scrollback_count(t)].
 *   row is 0-based within the viewport [0, rows - 1].
 *   Returns NULL if t is NULL or row is out of range. */
int terminal_scrollback_count(const Terminal *t);
const TerminalLine *terminal_get_line(const Terminal *t, int scrollback_offset, int row);

/* Selection text extraction in absolute scrollback+screen coordinates.
 *   abs_row = 0 is the oldest line in scrollback;
 *   abs_row = terminal_scrollback_count(t) is live row 0.
 *   From a viewport row at `scrollback_offset`:
 *     abs_row = (terminal_scrollback_count(t) - scrollback_offset) + view_row.
 * Endpoints are inclusive, automatically ordered (swapped if start > end),
 * and clamped to valid bounds.
 * Trailing empty (codepoint == 0) cells are trimmed per logical line,
 * explicit spaces (0x20) are preserved, soft-wrapped lines are joined without
 * inserting '\n', wide-char continuation cells (width == 0) are skipped, and
 * combining marks are emitted in UTF-8 after their base codepoint.
 * Returns a malloc'd NUL-terminated UTF-8 string (caller calls free()),
 * or NULL if t is NULL or allocation fails. */
char *terminal_extract_text(const Terminal *t,
                            int start_row, int start_col,
                            int end_row, int end_col);

#ifdef __cplusplus
}
#endif
