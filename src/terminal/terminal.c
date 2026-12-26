#include "terminal/terminal.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/graphics.h"
#include "terminal/parser.h"
#include "terminal/screen.h"

#define CHARSET_ASCII    0u
#define CHARSET_DEC_SPEC 1u

struct Terminal {
    TerminalConfig config;
    TerminalParser parser;

    ScreenBuffer primary;
    ScreenBuffer alt;
    ScreenBuffer *active;
    bool alt_active;

    /* Current SGR state */
    uint32_t fg;
    uint32_t bg;
    uint32_t underline_color;
    uint16_t attrs;
    uint16_t active_hyperlink_id;
    uint8_t underline_style;

    /* OSC 8 hyperlink table (index i holds ID i+1; ID 0 = none) */
    char **hyperlink_uris;
    size_t hyperlink_count;
    size_t hyperlink_cap;

    /* OSC 133 shell integration state */
    bool command_running;
    int last_exit_code;

    /* OSC 10/11/12 dynamic default colors (0x00RRGGBB) */
    uint32_t default_fg_rgb;
    uint32_t default_bg_rgb;
    uint32_t default_cursor_rgb;

    /* OSC 4 256-color palette (0x00RRGGBB) */
    uint32_t palette_rgb[256];

    /* Cell pixel dimensions for XTWINOPS CSI 14 t / CSI 16 t */
    int cell_w_px;
    int cell_h_px;

    /* OSC 7 working directory (sanitized UTF-8, NUL-terminated) */
    char cwd[TERM_MAX_CWD_BYTES + 1];

    /* Monotonic BEL (0x07) counter */
    uint64_t bell_count;

    /* Kitty Graphics Protocol state */
    TerminalGraphics *gfx;
    uint64_t last_gfx_sb_dropped;

    /* Shared grapheme cluster store (lazily allocated on first cluster) */
    GraphemeTable *graphemes;

    /* OSC 9;4 progress bar state */
    uint8_t progress_state;
    uint8_t progress_pct;

    /* XTGETTCAP (DCS + q) buffer */
    char   dcs_buf[TERM_PARSER_MAX_STRING_LEN + 1];
    size_t dcs_len;
    bool   dcs_xtgettcap;
    bool   dcs_overflow;

    /* Modes */
    bool app_cursor_keys; /* DECCKM (?1) */
    bool reverse_video;   /* DECSCNM (?5) */
    bool origin_mode;     /* DECOM (?6) */
    bool auto_wrap;       /* DECAWM (?7) */
    bool cursor_visible;  /* DECTCEM (?25) */
    bool declrm_mode;     /* DECSLRM (?69) */
    bool bracketed_paste; /* ?2004 */
    bool grapheme_mode;   /* ?2027 */
    bool insert_mode;     /* IRM (4) */
    TermCursorStyle cursor_style; /* DECSCUSR */
    TermMouseMode mouse_mode;     /* ?9 / ?1000 / ?1002 / ?1003 */
    bool mouse_sgr;       /* ?1006 */
    bool focus_events;    /* ?1004 */
    bool sync_output;     /* ?2026 */

    /* Programmable tab stops (length = tab_stop_cols) */
    bool *tab_stops;
    int tab_stop_cols;

    /* Character sets */
    uint8_t charset_g0;
    uint8_t charset_g1;
    uint8_t active_gl;

    /* REP (CSI Ps b) state */
    uint32_t last_printed_cp;

    uint64_t generation;
    TerminalScreen view;
};

static uint32_t active_kbd_flags(const ScreenBuffer *sb)
{
    if (!sb || sb->kbd_stack_len == 0)
        return 0u;
    return sb->kbd_stack[sb->kbd_stack_len - 1];
}

static void sync_gfx_prune(Terminal *t)
{
    if (!t || !t->gfx)
        return;
    if (t->primary.sb_dropped > t->last_gfx_sb_dropped) {
        uint64_t delta = t->primary.sb_dropped - t->last_gfx_sb_dropped;
        t->last_gfx_sb_dropped = t->primary.sb_dropped;
        int prune = (delta > (uint64_t)INT_MAX) ? INT_MAX : (int)delta;
        gfx_on_scrollback_prune(t->gfx, prune);
    }
}

static void clear_hyperlinks(Terminal *t)
{
    if (!t)
        return;
    for (size_t i = 0; i < t->hyperlink_count; i++)
        free(t->hyperlink_uris[i]);
    free(t->hyperlink_uris);
    t->hyperlink_uris = NULL;
    t->hyperlink_count = 0;
    t->hyperlink_cap = 0;
    t->active_hyperlink_id = 0;
}

static void sync_view(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    t->view.columns = sb->cols;
    t->view.rows = sb->rows;
    t->view.cursor_row = sb->cursor_row;
    t->view.cursor_col = sb->cursor_col;
    t->view.cursor_visible = t->cursor_visible;
    t->view.app_cursor_keys = t->app_cursor_keys;
    t->view.bracketed_paste = t->bracketed_paste;
    t->view.alt_screen = t->alt_active;
    t->view.pending_wrap = sb->pending_wrap;
    t->view.cursor_style = t->cursor_style;
    t->view.mouse_mode = t->mouse_mode;
    t->view.mouse_sgr = t->mouse_sgr;
    t->view.focus_events = t->focus_events;
    t->view.sync_output = t->sync_output;
    t->view.reverse_video = t->reverse_video;
    t->view.grapheme_mode = t->grapheme_mode;
    t->view.declrm_mode = t->declrm_mode;
    t->view.progress_state = t->progress_state;
    t->view.progress_pct = t->progress_pct;
    t->view.kitty_kbd_flags = active_kbd_flags(sb);
    t->view.command_running = t->command_running;
    t->view.last_exit_code = t->last_exit_code;
    t->view.generation = t->generation;
    t->view.lines = sb->lines;
}

static uint32_t map_dec_special(uint32_t cp)
{
    switch (cp) {
    case '_': return 0x0020u;
    case '`': return 0x25C6u; /* ◆ */
    case 'a': return 0x2592u; /* ▒ */
    case 'b': return 0x2409u; /* ␉ */
    case 'c': return 0x240Cu; /* ␌ */
    case 'd': return 0x240Du; /* ␍ */
    case 'e': return 0x240Au; /* ␊ */
    case 'f': return 0x00B0u; /* ° */
    case 'g': return 0x00B1u; /* ± */
    case 'h': return 0x2424u; /* ␤ */
    case 'i': return 0x240Bu; /* ␋ */
    case 'j': return 0x2518u; /* ┘ */
    case 'k': return 0x2510u; /* ┐ */
    case 'l': return 0x250Cu; /* ┌ */
    case 'm': return 0x2514u; /* └ */
    case 'n': return 0x253Cu; /* ┼ */
    case 'o': return 0x23BAu; /* ⎺ */
    case 'p': return 0x23BBu; /* ⎻ */
    case 'q': return 0x2500u; /* ─ */
    case 'r': return 0x23BCu; /* ⎼ */
    case 's': return 0x23BDu; /* ⎽ */
    case 't': return 0x251Cu; /* ├ */
    case 'u': return 0x2524u; /* ┤ */
    case 'v': return 0x2534u; /* ┴ */
    case 'w': return 0x252Cu; /* ┬ */
    case 'x': return 0x2502u; /* │ */
    case 'y': return 0x2264u; /* ≤ */
    case 'z': return 0x2265u; /* ≥ */
    case '{': return 0x03C0u; /* π */
    case '|': return 0x2260u; /* ≠ */
    case '}': return 0x00A3u; /* £ */
    case '~': return 0x00B7u; /* · */
    default:  return cp;
    }
}

static void save_cursor_full(const Terminal *t, const ScreenBuffer *sb,
                             ScreenSavedCursor *dst)
{
    dst->row = sb->cursor_row;
    dst->col = sb->cursor_col;
    dst->pending_wrap = sb->pending_wrap;
    dst->fg = t->fg;
    dst->bg = t->bg;
    dst->underline_color = t->underline_color;
    dst->attrs = t->attrs;
    dst->hyperlink_id = t->active_hyperlink_id;
    dst->underline_style = t->underline_style;
    dst->origin_mode = t->origin_mode;
    dst->charset_g0 = t->charset_g0;
    dst->charset_g1 = t->charset_g1;
    dst->active_gl = t->active_gl;
}

static void restore_cursor_full(Terminal *t, ScreenBuffer *sb,
                                const ScreenSavedCursor *src)
{
    sb->cursor_row = src->row;
    sb->cursor_col = src->col;
    if (sb->cursor_row < 0) sb->cursor_row = 0;
    if (sb->cursor_row >= sb->rows) sb->cursor_row = sb->rows - 1;
    if (sb->cursor_col < 0) sb->cursor_col = 0;
    if (sb->cursor_col >= sb->cols) sb->cursor_col = sb->cols - 1;
    sb->pending_wrap = src->pending_wrap;
    sb->has_base_cell = false;
    sb->pending_zwj = false;

    t->fg = src->fg;
    t->bg = src->bg;
    t->underline_color = src->underline_color;
    t->attrs = src->attrs;
    t->active_hyperlink_id = src->hyperlink_id;
    t->underline_style = src->underline_style;
    t->origin_mode = src->origin_mode;
    t->charset_g0 = src->charset_g0;
    t->charset_g1 = src->charset_g1;
    t->active_gl = src->active_gl;
}

static void init_default_palette(Terminal *t)
{
    static const uint32_t ansi16[16] = {
        0x000000u, 0xCD0000u, 0x00CD00u, 0xCDCD00u,
        0x0000EEu, 0xCD00CDu, 0x00CDCDu, 0xE5E5E5u,
        0x7F7F7Fu, 0xFF0000u, 0x00FF00u, 0xFFFF00u,
        0x5C5CFFu, 0xFF00FFu, 0x00FFFFu, 0xFFFFFFu,
    };
    static const uint8_t cube_levels[6] = {0u, 95u, 135u, 175u, 215u, 255u};

    for (int i = 0; i < 16; i++)
        t->palette_rgb[i] = ansi16[i];

    for (int i = 16; i < 232; i++) {
        int v = i - 16;
        uint32_t r = cube_levels[v / 36];
        uint32_t g = cube_levels[(v / 6) % 6];
        uint32_t b = cube_levels[v % 6];
        t->palette_rgb[i] = (r << 16) | (g << 8) | b;
    }

    for (int i = 232; i < 256; i++) {
        uint32_t gray = (uint32_t)(8 + 10 * (i - 232));
        t->palette_rgb[i] = (gray << 16) | (gray << 8) | gray;
    }
}

static void send_reply(Terminal *t, const char *str, size_t len)
{
    if (t->config.reply && len > 0)
        t->config.reply(t->config.user, (const uint8_t *)str, len);
}

static void reset_tab_stops(Terminal *t)
{
    if (!t->tab_stops)
        return;
    for (int c = 0; c < t->tab_stop_cols; c++)
        t->tab_stops[c] = (c > 0 && (c % 8) == 0);
}

static bool *alloc_resized_tab_stops(const Terminal *t, int new_cols)
{
    if (new_cols < 1)
        return NULL;
    bool *nt = calloc((size_t)new_cols, sizeof(bool));
    if (!nt)
        return NULL;
    int copy = (t->tab_stop_cols < new_cols) ? t->tab_stop_cols : new_cols;
    if (t->tab_stops && copy > 0)
        memcpy(nt, t->tab_stops, (size_t)copy * sizeof(bool));
    for (int c = copy; c < new_cols; c++)
        nt[c] = (c > 0 && (c % 8) == 0);
    return nt;
}

static bool resize_tab_stops(Terminal *t, int new_cols)
{
    bool *nt = alloc_resized_tab_stops(t, new_cols);
    if (!nt)
        return false;
    free(t->tab_stops);
    t->tab_stops = nt;
    t->tab_stop_cols = new_cols;
    return true;
}

static void tab_forward(Terminal *t, int count)
{
    ScreenBuffer *sb = t->active;
    if (count <= 0)
        return;
    int col = sb->cursor_col;
    for (int step = 0; step < count; step++) {
        if (col >= sb->cols - 1)
            break;
        int next = sb->cols - 1;
        for (int c = col + 1; c < sb->cols; c++) {
            if (t->tab_stops && c < t->tab_stop_cols && t->tab_stops[c]) {
                next = c;
                break;
            }
        }
        col = next;
    }
    sb->cursor_col = col;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;
    t->generation++;
}

static void tab_backward(Terminal *t, int count)
{
    ScreenBuffer *sb = t->active;
    if (count <= 0)
        return;
    int col = sb->cursor_col;
    for (int step = 0; step < count; step++) {
        if (col <= 0)
            break;
        int prev = 0;
        for (int c = col - 1; c >= 0; c--) {
            if (t->tab_stops && c < t->tab_stop_cols && t->tab_stops[c]) {
                prev = c;
                break;
            }
        }
        col = prev;
    }
    sb->cursor_col = col;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;
    t->generation++;
}

static void move_cursor_home(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    sb->cursor_row = t->origin_mode ? sb->scroll_top : 0;
    sb->cursor_col = t->origin_mode ? sb->margin_left : 0;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;
}

static void do_index(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;

    bool in_hmargin = (sb->cursor_col >= sb->margin_left &&
                       sb->cursor_col <= sb->margin_right);
    if (sb->cursor_row == sb->scroll_bottom && in_hmargin) {
        screen_scroll_up(sb, sb->scroll_top, sb->scroll_bottom, 1,
                         !t->alt_active, t->bg);
    } else if (sb->cursor_row < sb->rows - 1) {
        sb->cursor_row++;
    }
    t->generation++;
}

static void do_reverse_index(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;

    bool in_hmargin = (sb->cursor_col >= sb->margin_left &&
                       sb->cursor_col <= sb->margin_right);
    if (sb->cursor_row == sb->scroll_top && in_hmargin) {
        screen_scroll_down(sb, sb->scroll_top, sb->scroll_bottom, 1, t->bg);
    } else if (sb->cursor_row > 0) {
        sb->cursor_row--;
    }
    t->generation++;
}

static void print_one(Terminal *t, uint32_t cp, bool record_rep)
{
    uint8_t active_cs = (t->active_gl == 0) ? t->charset_g0 : t->charset_g1;
    if (active_cs == CHARSET_DEC_SPEC && cp >= 0x5Fu && cp <= 0x7Eu)
        cp = map_dec_special(cp);

    screen_put_codepoint(t->active, cp,
                         t->fg, t->bg, t->attrs,
                         t->underline_color, t->underline_style,
                         t->active_hyperlink_id,
                         t->auto_wrap, t->insert_mode,
                         !t->alt_active, t->bg);
    if (record_rep) {
        int w = terminal_char_width(cp);
        if (w > 0)
            t->last_printed_cp = cp;
    }
    t->generation++;
}

static void on_print(void *user, uint32_t codepoint)
{
    Terminal *t = user;
    print_one(t, codepoint, true);
}

static void on_execute(void *user, uint8_t ctrl)
{
    Terminal *t = user;
    ScreenBuffer *sb = t->active;

    switch (ctrl) {
    case 0x07: /* BEL */
        t->bell_count++;
        break;
    case 0x08: /* BS */
        sb->pending_wrap = false;
        sb->has_base_cell = false;
        sb->pending_zwj = false;
        t->last_printed_cp = 0;
        if (sb->cursor_col > sb->margin_left)
            sb->cursor_col--;
        else if (sb->cursor_col < sb->margin_left && sb->cursor_col > 0)
            sb->cursor_col--;
        t->generation++;
        break;
    case 0x09: /* HT (programmable tab stops) */
        t->last_printed_cp = 0;
        tab_forward(t, 1);
        break;
    case 0x0A: /* LF */
    case 0x0B: /* VT */
    case 0x0C: /* FF */
        t->last_printed_cp = 0;
        do_index(t);
        break;
    case 0x0D: /* CR */
        sb->pending_wrap = false;
        sb->has_base_cell = false;
        sb->pending_zwj = false;
        t->last_printed_cp = 0;
        sb->cursor_col = (sb->cursor_col >= sb->margin_left) ? sb->margin_left : 0;
        t->generation++;
        break;
    case 0x0E: /* SO: invoke G1 into GL */
        t->active_gl = 1;
        break;
    case 0x0F: /* SI: invoke G0 into GL */
        t->active_gl = 0;
        break;
    default:
        break;
    }
}

static void full_reset(Terminal *t)
{
    t->fg = TERM_COLOR_DEFAULT;
    t->bg = TERM_COLOR_DEFAULT;
    t->underline_color = TERM_COLOR_DEFAULT;
    t->underline_style = TERM_ULINE_NONE;
    t->attrs = 0;
    clear_hyperlinks(t);
    grapheme_table_clear(t->graphemes);
    t->progress_state = TERM_PROGRESS_NONE;
    t->progress_pct = 0;
    t->dcs_len = 0;
    t->dcs_xtgettcap = false;
    t->dcs_overflow = false;
    t->command_running = false;
    t->last_exit_code = 0;
    t->app_cursor_keys = false;
    t->reverse_video = false;
    t->origin_mode = false;
    t->auto_wrap = true;
    t->cursor_visible = true;
    t->declrm_mode = false;
    t->bracketed_paste = false;
    t->grapheme_mode = false;
    t->insert_mode = false;
    t->cursor_style = TERM_CURSOR_BLOCK;
    t->mouse_mode = TERM_MOUSE_NONE;
    t->mouse_sgr = false;
    t->focus_events = false;
    t->sync_output = false;
    t->charset_g0 = CHARSET_ASCII;
    t->charset_g1 = CHARSET_ASCII;
    t->active_gl = 0;
    t->last_printed_cp = 0;
    reset_tab_stops(t);

    t->alt_active = false;
    t->active = &t->primary;
    t->primary.scroll_top = 0;
    t->primary.scroll_bottom = t->primary.rows - 1;
    t->primary.margin_left = 0;
    t->primary.margin_right = t->primary.cols - 1;
    t->primary.cursor_row = 0;
    t->primary.cursor_col = 0;
    t->primary.pending_wrap = false;
    t->primary.has_base_cell = false;
    t->primary.pending_zwj = false;
    screen_erase_display(&t->primary, 2, TERM_COLOR_DEFAULT);
    screen_clear_scrollback(&t->primary);
    memset(&t->primary.saved, 0, sizeof(t->primary.saved));
    memset(&t->primary.csi_saved, 0, sizeof(t->primary.csi_saved));
    t->primary.kbd_stack_len = 0;

    t->alt.scroll_top = 0;
    t->alt.scroll_bottom = t->alt.rows - 1;
    t->alt.margin_left = 0;
    t->alt.margin_right = t->alt.cols - 1;
    t->alt.cursor_row = 0;
    t->alt.cursor_col = 0;
    t->alt.pending_wrap = false;
    t->alt.has_base_cell = false;
    t->alt.pending_zwj = false;
    screen_erase_display(&t->alt, 2, TERM_COLOR_DEFAULT);
    memset(&t->alt.saved, 0, sizeof(t->alt.saved));
    memset(&t->alt.csi_saved, 0, sizeof(t->alt.csi_saved));
    t->alt.kbd_stack_len = 0;

    if (t->gfx)
        gfx_reset(t->gfx);
    t->last_gfx_sb_dropped = t->primary.sb_dropped;

    t->generation++;
}

static void soft_reset(Terminal *t)
{
    t->fg = TERM_COLOR_DEFAULT;
    t->bg = TERM_COLOR_DEFAULT;
    t->underline_color = TERM_COLOR_DEFAULT;
    t->underline_style = TERM_ULINE_NONE;
    t->active_hyperlink_id = 0;
    t->attrs = 0;
    t->progress_state = TERM_PROGRESS_NONE;
    t->progress_pct = 0;
    t->app_cursor_keys = false;
    t->reverse_video = false;
    t->origin_mode = false;
    t->auto_wrap = true;
    t->cursor_visible = true;
    t->declrm_mode = false;
    t->grapheme_mode = false;
    t->insert_mode = false;
    t->sync_output = false;
    t->charset_g0 = CHARSET_ASCII;
    t->charset_g1 = CHARSET_ASCII;
    t->active_gl = 0;
    t->last_printed_cp = 0;

    ScreenBuffer *sb = t->active;
    sb->scroll_top = 0;
    sb->scroll_bottom = sb->rows - 1;
    sb->margin_left = 0;
    sb->margin_right = sb->cols - 1;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;
    sb->kbd_stack_len = 0;
    memset(&sb->saved, 0, sizeof(sb->saved));
    memset(&sb->csi_saved, 0, sizeof(sb->csi_saved));
    t->generation++;
}

static void screen_alignment_test(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    for (int r = 0; r < sb->rows; r++) {
        TerminalLine *line = &sb->lines[r];
        for (int c = 0; c < sb->cols; c++) {
            TerminalCell *cell = &line->cells[c];
            cell->codepoint = 'E';
            cell->combining[0] = 0;
            cell->combining[1] = 0;
            cell->foreground = TERM_COLOR_DEFAULT;
            cell->background = TERM_COLOR_DEFAULT;
            cell->underline_color = TERM_COLOR_DEFAULT;
            cell->attributes = 0;
            cell->hyperlink_id = 0;
            cell->grapheme_id = 0;
            cell->underline_style = TERM_ULINE_NONE;
            cell->width = 1;
        }
        line->wrapped = false;
        line->dirty = true;
        line->prompt_mark = TERM_PROMPT_NONE;
    }
    sb->scroll_top = 0;
    sb->scroll_bottom = sb->rows - 1;
    sb->margin_left = 0;
    sb->margin_right = sb->cols - 1;
    sb->cursor_row = 0;
    sb->cursor_col = 0;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
    sb->pending_zwj = false;
    t->generation++;
}

static void on_esc_dispatch(void *user,
                            const uint8_t *intermediates,
                            size_t intermediate_count,
                            uint8_t final_byte)
{
    Terminal *t = user;

    if (intermediate_count == 0) {
        switch (final_byte) {
        case '7': /* DECSC */
            save_cursor_full(t, t->active, &t->active->saved);
            break;
        case '8': /* DECRC */
            restore_cursor_full(t, t->active, &t->active->saved);
            t->generation++;
            break;
        case 'D': /* IND */
            t->last_printed_cp = 0;
            do_index(t);
            break;
        case 'E': /* NEL */
            t->last_printed_cp = 0;
            t->active->cursor_col =
                (t->active->cursor_col >= t->active->margin_left)
                    ? t->active->margin_left : 0;
            do_index(t);
            break;
        case 'H': /* HTS */
            if (t->tab_stops && t->active->cursor_col >= 0 &&
                t->active->cursor_col < t->tab_stop_cols) {
                t->tab_stops[t->active->cursor_col] = true;
            }
            break;
        case 'M': /* RI */
            t->last_printed_cp = 0;
            do_reverse_index(t);
            break;
        case '=': /* DECKPAM */
        case '>': /* DECKPNM */
            break;
        case 'c': /* RIS */
            full_reset(t);
            break;
        default:
            break;
        }
    } else if (intermediate_count == 1) {
        uint8_t im = intermediates[0];
        if (im == '(') {
            if (final_byte == 'B')
                t->charset_g0 = CHARSET_ASCII;
            else if (final_byte == '0')
                t->charset_g0 = CHARSET_DEC_SPEC;
        } else if (im == ')') {
            if (final_byte == 'B')
                t->charset_g1 = CHARSET_ASCII;
            else if (final_byte == '0')
                t->charset_g1 = CHARSET_DEC_SPEC;
        } else if (im == '#' && final_byte == '8') {
            /* DECALN: screen alignment pattern */
            screen_alignment_test(t);
        }
    }
}

static int csi_param_default(const TerminalCsi *csi, size_t idx, int def_val, bool zero_is_def)
{
    if (idx >= csi->param_count || !csi->params[idx].present)
        return def_val;
    int v = (int)csi->params[idx].value;
    if (zero_is_def && v == 0)
        return def_val;
    return v;
}

static void handle_sgr_extended(const TerminalCsi *csi, size_t *pi, uint32_t *target)
{
    size_t i = *pi;
    const TerminalCsiParam *p = &csi->params[i];

    /* Colon sub-parameter form: 38:5:idx or 38:2:cs:r:g:b or 38:2:r:g:b */
    if (p->subparam_count > 0) {
        uint16_t mode = p->subparams[0];
        if (mode == 5 && p->subparam_count >= 2) {
            uint16_t idx = p->subparams[1];
            if (idx <= 255)
                *target = TERM_COLOR_PACK_INDEX(idx);
        } else if (mode == 2) {
            if (p->subparam_count >= 5) {
                uint16_t r = p->subparams[2];
                uint16_t g = p->subparams[3];
                uint16_t b = p->subparams[4];
                if (r <= 255 && g <= 255 && b <= 255)
                    *target = TERM_COLOR_PACK_RGB(r, g, b);
            } else if (p->subparam_count == 4) {
                uint16_t r = p->subparams[1];
                uint16_t g = p->subparams[2];
                uint16_t b = p->subparams[3];
                if (r <= 255 && g <= 255 && b <= 255)
                    *target = TERM_COLOR_PACK_RGB(r, g, b);
            }
        }
        return;
    }

    /* Semicolon form: 38;5;idx or 38;2;r;g;b */
    if (i + 1 >= csi->param_count)
        return;

    uint16_t mode = csi->params[i + 1].value;
    if (mode == 5) {
        if (i + 2 < csi->param_count) {
            uint16_t idx = csi->params[i + 2].value;
            if (idx <= 255)
                *target = TERM_COLOR_PACK_INDEX(idx);
            *pi = i + 2;
        } else {
            *pi = i + 1;
        }
    } else if (mode == 2) {
        if (i + 4 < csi->param_count) {
            uint16_t r = csi->params[i + 2].value;
            uint16_t g = csi->params[i + 3].value;
            uint16_t b = csi->params[i + 4].value;
            if (r <= 255 && g <= 255 && b <= 255)
                *target = TERM_COLOR_PACK_RGB(r, g, b);
            *pi = i + 4;
        } else {
            *pi = csi->param_count - 1;
        }
    }
}

static void handle_sgr(Terminal *t, const TerminalCsi *csi)
{
    if (csi->param_count == 0) {
        t->fg = TERM_COLOR_DEFAULT;
        t->bg = TERM_COLOR_DEFAULT;
        t->underline_color = TERM_COLOR_DEFAULT;
        t->underline_style = TERM_ULINE_NONE;
        t->attrs = 0;
        return;
    }

    for (size_t i = 0; i < csi->param_count; i++) {
        uint16_t code = csi->params[i].present ? csi->params[i].value : 0u;
        switch (code) {
        case 0:
            t->fg = TERM_COLOR_DEFAULT;
            t->bg = TERM_COLOR_DEFAULT;
            t->underline_color = TERM_COLOR_DEFAULT;
            t->underline_style = TERM_ULINE_NONE;
            t->attrs = 0;
            break;
        case 1:
            t->attrs |= TERM_ATTR_BOLD;
            break;
        case 2:
            t->attrs |= TERM_ATTR_DIM;
            break;
        case 3:
            t->attrs |= TERM_ATTR_ITALIC;
            break;
        case 4:
            if (csi->params[i].subparam_count > 0) {
                uint16_t sub = csi->params[i].subparams[0];
                if (sub == 0) {
                    t->attrs &= (uint16_t)~TERM_ATTR_UNDERLINE;
                    t->underline_style = TERM_ULINE_NONE;
                } else if (sub <= 5) {
                    t->attrs |= TERM_ATTR_UNDERLINE;
                    t->underline_style = (uint8_t)sub;
                }
            } else {
                t->attrs |= TERM_ATTR_UNDERLINE;
                t->underline_style = TERM_ULINE_SINGLE;
            }
            break;
        case 5:
            t->attrs |= TERM_ATTR_BLINK;
            break;
        case 7:
            t->attrs |= TERM_ATTR_INVERSE;
            break;
        case 8:
            t->attrs |= TERM_ATTR_HIDDEN;
            break;
        case 9:
            t->attrs |= TERM_ATTR_STRIKETHROUGH;
            break;
        case 22:
            t->attrs &= (uint16_t)~(TERM_ATTR_BOLD | TERM_ATTR_DIM);
            break;
        case 23:
            t->attrs &= (uint16_t)~TERM_ATTR_ITALIC;
            break;
        case 24:
            t->attrs &= (uint16_t)~TERM_ATTR_UNDERLINE;
            t->underline_style = TERM_ULINE_NONE;
            break;
        case 25:
            t->attrs &= (uint16_t)~TERM_ATTR_BLINK;
            break;
        case 27:
            t->attrs &= (uint16_t)~TERM_ATTR_INVERSE;
            break;
        case 28:
            t->attrs &= (uint16_t)~TERM_ATTR_HIDDEN;
            break;
        case 29:
            t->attrs &= (uint16_t)~TERM_ATTR_STRIKETHROUGH;
            break;
        case 38:
            handle_sgr_extended(csi, &i, &t->fg);
            break;
        case 39:
            t->fg = TERM_COLOR_DEFAULT;
            break;
        case 48:
            handle_sgr_extended(csi, &i, &t->bg);
            break;
        case 49:
            t->bg = TERM_COLOR_DEFAULT;
            break;
        case 58:
            handle_sgr_extended(csi, &i, &t->underline_color);
            break;
        case 59:
            t->underline_color = TERM_COLOR_DEFAULT;
            break;
        default:
            if (code >= 30 && code <= 37)
                t->fg = TERM_COLOR_PACK_INDEX(code - 30);
            else if (code >= 40 && code <= 47)
                t->bg = TERM_COLOR_PACK_INDEX(code - 40);
            else if (code >= 90 && code <= 97)
                t->fg = TERM_COLOR_PACK_INDEX(8 + (code - 90));
            else if (code >= 100 && code <= 107)
                t->bg = TERM_COLOR_PACK_INDEX(8 + (code - 100));
            break;
        }
    }
}

static void enter_alt_screen(Terminal *t)
{
    if (t->alt_active)
        return;

    save_cursor_full(t, &t->primary, &t->primary.saved);
    t->alt_active = true;
    t->active = &t->alt;
    t->origin_mode = false;

    t->alt.scroll_top = 0;
    t->alt.scroll_bottom = t->alt.rows - 1;
    t->alt.margin_left = 0;
    t->alt.margin_right = t->alt.cols - 1;
    t->alt.cursor_row = 0;
    t->alt.cursor_col = 0;
    t->alt.pending_wrap = false;
    t->alt.has_base_cell = false;
    t->alt.pending_zwj = false;
    screen_erase_display(&t->alt, 2, TERM_COLOR_DEFAULT);
    t->generation++;
}

static void leave_alt_screen(Terminal *t)
{
    if (!t->alt_active)
        return;

    t->alt_active = false;
    t->active = &t->primary;
    restore_cursor_full(t, &t->primary, &t->primary.saved);
    screen_mark_all_dirty(&t->primary);
    t->generation++;
}

static void handle_mode(Terminal *t, const TerminalCsi *csi, bool enable)
{
    bool is_private = (csi->private_marker == '?');

    for (size_t i = 0; i < csi->param_count; i++) {
        if (!csi->params[i].present)
            continue;
        uint16_t mode = csi->params[i].value;
        if (is_private) {
            switch (mode) {
            case 1: /* DECCKM */
                t->app_cursor_keys = enable;
                break;
            case 5: /* DECSCNM */
                if (t->reverse_video != enable) {
                    t->reverse_video = enable;
                    t->generation++;
                }
                break;
            case 6: /* DECOM */
                t->origin_mode = enable;
                move_cursor_home(t);
                t->generation++;
                break;
            case 7: /* DECAWM */
                t->auto_wrap = enable;
                break;
            case 9: /* X10 mouse */
                if (enable)
                    t->mouse_mode = TERM_MOUSE_X10;
                else if (t->mouse_mode == TERM_MOUSE_X10)
                    t->mouse_mode = TERM_MOUSE_NONE;
                break;
            case 25: /* DECTCEM */
                t->cursor_visible = enable;
                t->generation++;
                break;
            case 69: /* DECSLRM left/right margin mode */
                t->declrm_mode = enable;
                if (!enable) {
                    t->primary.margin_left = 0;
                    t->primary.margin_right = t->primary.cols - 1;
                    t->alt.margin_left = 0;
                    t->alt.margin_right = t->alt.cols - 1;
                }
                t->generation++;
                break;
            case 1000: /* Normal mouse tracking */
                if (enable)
                    t->mouse_mode = TERM_MOUSE_NORMAL;
                else if (t->mouse_mode == TERM_MOUSE_NORMAL)
                    t->mouse_mode = TERM_MOUSE_NONE;
                break;
            case 1002: /* Button-event mouse tracking */
                if (enable)
                    t->mouse_mode = TERM_MOUSE_BUTTON;
                else if (t->mouse_mode == TERM_MOUSE_BUTTON)
                    t->mouse_mode = TERM_MOUSE_NONE;
                break;
            case 1003: /* Any-event mouse tracking */
                if (enable)
                    t->mouse_mode = TERM_MOUSE_ANY;
                else if (t->mouse_mode == TERM_MOUSE_ANY)
                    t->mouse_mode = TERM_MOUSE_NONE;
                break;
            case 1004: /* Focus in/out events */
                t->focus_events = enable;
                break;
            case 1006: /* SGR extended mouse encoding */
                t->mouse_sgr = enable;
                break;
            case 1049: /* Alt screen with save/restore cursor */
                if (enable)
                    enter_alt_screen(t);
                else
                    leave_alt_screen(t);
                break;
            case 2004: /* Bracketed paste */
                t->bracketed_paste = enable;
                break;
            case 2026: /* Synchronized output (BSU/ESU) */
                if (t->sync_output != enable) {
                    t->sync_output = enable;
                    if (!enable)
                        t->generation++;
                }
                break;
            case 2027: /* Grapheme cluster mode */
                if (t->grapheme_mode != enable) {
                    t->grapheme_mode = enable;
                    t->generation++;
                }
                break;
            default:
                break;
            }
        } else if (csi->private_marker == 0) {
            if (mode == 4) /* IRM */
                t->insert_mode = enable;
        }
    }
}

static void handle_decrqm(Terminal *t, const TerminalCsi *csi)
{
    bool is_private = (csi->private_marker == '?');
    if (!is_private && csi->private_marker != 0)
        return;

    int ps = csi_param_default(csi, 0, 0, false);
    int pm = 0; /* 0 = unrecognized, 1 = set, 2 = reset */

    if (is_private) {
        switch (ps) {
        case 1:    pm = t->app_cursor_keys ? 1 : 2; break;
        case 5:    pm = t->reverse_video ? 1 : 2; break;
        case 6:    pm = t->origin_mode ? 1 : 2; break;
        case 7:    pm = t->auto_wrap ? 1 : 2; break;
        case 9:    pm = (t->mouse_mode == TERM_MOUSE_X10) ? 1 : 2; break;
        case 25:   pm = t->cursor_visible ? 1 : 2; break;
        case 69:   pm = t->declrm_mode ? 1 : 2; break;
        case 1000: pm = (t->mouse_mode == TERM_MOUSE_NORMAL) ? 1 : 2; break;
        case 1002: pm = (t->mouse_mode == TERM_MOUSE_BUTTON) ? 1 : 2; break;
        case 1003: pm = (t->mouse_mode == TERM_MOUSE_ANY) ? 1 : 2; break;
        case 1004: pm = t->focus_events ? 1 : 2; break;
        case 1006: pm = t->mouse_sgr ? 1 : 2; break;
        case 1049: pm = t->alt_active ? 1 : 2; break;
        case 2004: pm = t->bracketed_paste ? 1 : 2; break;
        case 2026: pm = t->sync_output ? 1 : 2; break;
        case 2027: pm = t->grapheme_mode ? 1 : 2; break;
        default:   pm = 0; break;
        }
    } else {
        switch (ps) {
        case 4:    pm = t->insert_mode ? 1 : 2; break;
        default:   pm = 0; break;
        }
    }

    char buf[32];
    int n = snprintf(buf, sizeof(buf),
                     is_private ? "\x1b[?%d;%d$y" : "\x1b[%d;%d$y", ps, pm);
    if (n > 0 && (size_t)n < sizeof(buf))
        send_reply(t, buf, (size_t)n);
}

static void on_csi_dispatch(void *user, const TerminalCsi *csi)
{
    Terminal *t = user;
    ScreenBuffer *sb = t->active;

    /* Handle supported single-intermediate CSI sequences. */
    if (csi->intermediate_count == 1) {
        if (csi->intermediates[0] == '$' && csi->final_byte == 'p') {
            /* DECRQM: CSI ? Ps $ p  /  CSI Ps $ p */
            handle_decrqm(t, csi);
            return;
        }
        if (csi->private_marker == 0) {
            if (csi->intermediates[0] == ' ' && csi->final_byte == 'q') {
                /* DECSCUSR: CSI Ps SP q */
                int ps = csi_param_default(csi, 0, 0, false);
                TermCursorStyle style = t->cursor_style;
                switch (ps) {
                case 0:
                case 1: style = TERM_CURSOR_BLOCK_BLINK; break;
                case 2: style = TERM_CURSOR_BLOCK; break;
                case 3: style = TERM_CURSOR_UNDERLINE_BLINK; break;
                case 4: style = TERM_CURSOR_UNDERLINE; break;
                case 5: style = TERM_CURSOR_BAR_BLINK; break;
                case 6: style = TERM_CURSOR_BAR; break;
                default: break;
                }
                if (t->cursor_style != style) {
                    t->cursor_style = style;
                    t->generation++;
                }
            } else if (csi->intermediates[0] == '!' && csi->final_byte == 'p') {
                /* DECSTR: CSI ! p */
                soft_reset(t);
            }
        }
        return;
    }

    if (csi->intermediate_count != 0)
        return;

    /* Private-marker CSI sequences */
    if (csi->private_marker != 0) {
        if (csi->private_marker == '?' &&
            (csi->final_byte == 'h' || csi->final_byte == 'l')) {
            handle_mode(t, csi, csi->final_byte == 'h');
        } else if (csi->final_byte == 'u') {
            /* Kitty Keyboard Protocol */
            if (csi->private_marker == '>') {
                uint32_t flags = (uint32_t)csi_param_default(csi, 0, 0, false);
                if (sb->kbd_stack_len == TERM_KITTY_KBD_STACK) {
                    memmove(sb->kbd_stack, sb->kbd_stack + 1,
                            (TERM_KITTY_KBD_STACK - 1u) * sizeof(uint32_t));
                    sb->kbd_stack[TERM_KITTY_KBD_STACK - 1u] = flags;
                } else {
                    sb->kbd_stack[sb->kbd_stack_len++] = flags;
                }
            } else if (csi->private_marker == '<') {
                int n = csi_param_default(csi, 0, 1, true);
                if (n >= (int)sb->kbd_stack_len)
                    sb->kbd_stack_len = 0;
                else
                    sb->kbd_stack_len = (uint8_t)(sb->kbd_stack_len - n);
            } else if (csi->private_marker == '?') {
                uint32_t flags = active_kbd_flags(sb);
                char buf[32];
                int n = snprintf(buf, sizeof(buf), "\x1b[?%uu", (unsigned)flags);
                if (n > 0 && (size_t)n < sizeof(buf))
                    send_reply(t, buf, (size_t)n);
            } else if (csi->private_marker == '=') {
                uint32_t flags = (uint32_t)csi_param_default(csi, 0, 0, false);
                int mode = csi_param_default(csi, 1, 1, true);
                if (sb->kbd_stack_len == 0)
                    sb->kbd_stack[sb->kbd_stack_len++] = 0u;
                uint32_t *top = &sb->kbd_stack[sb->kbd_stack_len - 1];
                if (mode == 1)
                    *top = flags;
                else if (mode == 2)
                    *top |= flags;
                else if (mode == 3)
                    *top &= ~flags;
            }
        } else if (csi->private_marker == '>') {
            if (csi->final_byte == 'c') {
                /* Secondary DA */
                if (csi->param_count == 0 ||
                    !csi->params[0].present ||
                    csi->params[0].value == 0) {
                    static const char da2[] = "\x1b[>0;10;1c";
                    send_reply(t, da2, sizeof(da2) - 1);
                }
            } else if (csi->final_byte == 'q') {
                /* XTVERSION */
                if (csi->param_count == 0 ||
                    !csi->params[0].present ||
                    csi->params[0].value == 0) {
                    static const char xtv[] = "\x1bP>|terminal 0.8.0\x1b\\";
                    send_reply(t, xtv, sizeof(xtv) - 1);
                }
            }
        }
        return;
    }

    uint8_t fin = csi->final_byte;
    if (fin != 'm' && fin != 'b')
        t->last_printed_cp = 0;

    switch (fin) {
    case '@': /* ICH */
        screen_insert_chars(sb, csi_param_default(csi, 0, 1, true), t->bg);
        t->generation++;
        break;
    case 'A': /* CUU */
        {
            int n = csi_param_default(csi, 0, 1, true);
            int min_row = (sb->cursor_row >= sb->scroll_top) ? sb->scroll_top : 0;
            sb->cursor_row -= n;
            if (sb->cursor_row < min_row)
                sb->cursor_row = min_row;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'B': /* CUD */
    case 'e': /* VPR */
        {
            int n = csi_param_default(csi, 0, 1, true);
            int max_row = (sb->cursor_row <= sb->scroll_bottom)
                              ? sb->scroll_bottom : (sb->rows - 1);
            sb->cursor_row += n;
            if (sb->cursor_row > max_row)
                sb->cursor_row = max_row;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'C': /* CUF */
    case 'a': /* HPR */
        {
            int n = csi_param_default(csi, 0, 1, true);
            int max_col = (sb->cursor_col <= sb->margin_right)
                              ? sb->margin_right : (sb->cols - 1);
            sb->cursor_col += n;
            if (sb->cursor_col > max_col)
                sb->cursor_col = max_col;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'D': /* CUB */
        {
            int n = csi_param_default(csi, 0, 1, true);
            int min_col = (sb->cursor_col >= sb->margin_left)
                              ? sb->margin_left : 0;
            sb->cursor_col -= n;
            if (sb->cursor_col < min_col)
                sb->cursor_col = min_col;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'E': /* CNL */
        {
            int n = csi_param_default(csi, 0, 1, true);
            int max_row = (sb->cursor_row <= sb->scroll_bottom)
                              ? sb->scroll_bottom : (sb->rows - 1);
            sb->cursor_row += n;
            if (sb->cursor_row > max_row)
                sb->cursor_row = max_row;
            sb->cursor_col = (sb->cursor_col >= sb->margin_left) ? sb->margin_left : 0;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'F': /* CPL */
        {
            int n = csi_param_default(csi, 0, 1, true);
            int min_row = (sb->cursor_row >= sb->scroll_top) ? sb->scroll_top : 0;
            sb->cursor_row -= n;
            if (sb->cursor_row < min_row)
                sb->cursor_row = min_row;
            sb->cursor_col = (sb->cursor_col >= sb->margin_left) ? sb->margin_left : 0;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'G': /* CHA */
    case '`': /* HPA */
        {
            int col = csi_param_default(csi, 0, 1, true) - 1;
            if (t->origin_mode) {
                col += sb->margin_left;
                if (col < sb->margin_left) col = sb->margin_left;
                if (col > sb->margin_right) col = sb->margin_right;
            } else {
                if (col < 0) col = 0;
                if (col >= sb->cols) col = sb->cols - 1;
            }
            sb->cursor_col = col;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'I': /* CHT */
        tab_forward(t, csi_param_default(csi, 0, 1, true));
        break;
    case 'Z': /* CBT */
        tab_backward(t, csi_param_default(csi, 0, 1, true));
        break;
    case 'g': /* TBC */
        {
            int mode = csi_param_default(csi, 0, 0, false);
            if (mode == 0) {
                if (t->tab_stops && sb->cursor_col >= 0 && sb->cursor_col < t->tab_stop_cols)
                    t->tab_stops[sb->cursor_col] = false;
            } else if (mode == 3) {
                if (t->tab_stops && t->tab_stop_cols > 0)
                    memset(t->tab_stops, 0, (size_t)t->tab_stop_cols * sizeof(bool));
            }
        }
        break;
    case 'H': /* CUP */
    case 'f': /* HVP */
        {
            int r = csi_param_default(csi, 0, 1, true) - 1;
            int c = csi_param_default(csi, 1, 1, true) - 1;
            if (t->origin_mode) {
                r += sb->scroll_top;
                if (r < sb->scroll_top) r = sb->scroll_top;
                if (r > sb->scroll_bottom) r = sb->scroll_bottom;
                c += sb->margin_left;
                if (c < sb->margin_left) c = sb->margin_left;
                if (c > sb->margin_right) c = sb->margin_right;
            } else {
                if (r < 0) r = 0;
                if (r >= sb->rows) r = sb->rows - 1;
                if (c < 0) c = 0;
                if (c >= sb->cols) c = sb->cols - 1;
            }
            sb->cursor_row = r;
            sb->cursor_col = c;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    case 'J': /* ED */
        {
            int mode = csi_param_default(csi, 0, 0, false);
            int old_sb = t->primary.sb_count;
            screen_erase_display(sb, mode, t->bg);
            if (sb == &t->primary && mode == 3 && t->gfx && old_sb > 0)
                gfx_on_scrollback_prune(t->gfx, old_sb);
            t->generation++;
        }
        break;
    case 'K': /* EL */
        screen_erase_line(sb, csi_param_default(csi, 0, 0, false), t->bg);
        t->generation++;
        break;
    case 'L': /* IL */
        screen_insert_lines(sb, csi_param_default(csi, 0, 1, true), t->bg);
        t->generation++;
        break;
    case 'M': /* DL */
        screen_delete_lines(sb, csi_param_default(csi, 0, 1, true), t->bg);
        t->generation++;
        break;
    case 'P': /* DCH */
        screen_delete_chars(sb, csi_param_default(csi, 0, 1, true), t->bg);
        t->generation++;
        break;
    case 'S': /* SU */
        screen_scroll_up(sb, sb->scroll_top, sb->scroll_bottom,
                         csi_param_default(csi, 0, 1, true),
                         !t->alt_active, t->bg);
        t->generation++;
        break;
    case 'T': /* SD */
        screen_scroll_down(sb, sb->scroll_top, sb->scroll_bottom,
                           csi_param_default(csi, 0, 1, true), t->bg);
        t->generation++;
        break;
    case 'X': /* ECH */
        screen_erase_chars(sb, csi_param_default(csi, 0, 1, true), t->bg);
        t->generation++;
        break;
    case 'b': /* REP */
        if (t->last_printed_cp != 0) {
            int n = csi_param_default(csi, 0, 1, true);
            for (int i = 0; i < n; i++)
                print_one(t, t->last_printed_cp, false);
        }
        break;
    case 'c': /* Primary DA */
        if (csi->param_count == 0 ||
            !csi->params[0].present ||
            csi->params[0].value == 0) {
            static const char da[] = "\x1b[?62;c";
            send_reply(t, da, sizeof(da) - 1);
        }
        break;
    case 'd': /* VPA */
        {
            int r = csi_param_default(csi, 0, 1, true) - 1;
            if (t->origin_mode) {
                r += sb->scroll_top;
                if (r < sb->scroll_top) r = sb->scroll_top;
                if (r > sb->scroll_bottom) r = sb->scroll_bottom;
            } else {
                if (r < 0) r = 0;
                if (r >= sb->rows) r = sb->rows - 1;
            }
            sb->cursor_row = r;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            t->generation++;
        }
        break;
    case 'h': /* SM */
        handle_mode(t, csi, true);
        break;
    case 'l': /* RM */
        handle_mode(t, csi, false);
        break;
    case 'm': /* SGR */
        handle_sgr(t, csi);
        break;
    case 'n': /* DSR */
        {
            int code = csi_param_default(csi, 0, 0, false);
            if (code == 5) {
                static const char ok[] = "\x1b[0n";
                send_reply(t, ok, sizeof(ok) - 1);
            } else if (code == 6) {
                int r = t->origin_mode
                            ? (sb->cursor_row - sb->scroll_top + 1)
                            : (sb->cursor_row + 1);
                int c = t->origin_mode
                            ? (sb->cursor_col - sb->margin_left + 1)
                            : (sb->cursor_col + 1);
                if (r < 1) r = 1;
                if (c < 1) c = 1;
                char buf[32];
                int n = snprintf(buf, sizeof(buf), "\x1b[%d;%dR", r, c);
                if (n > 0 && (size_t)n < sizeof(buf))
                    send_reply(t, buf, (size_t)n);
            }
        }
        break;
    case 'r': /* DECSTBM */
        {
            int top = csi_param_default(csi, 0, 1, true);
            int bot = csi_param_default(csi, 1, sb->rows, true);
            if (top < 1) top = 1;
            if (bot > sb->rows) bot = sb->rows;
            if (top < bot) {
                sb->scroll_top = top - 1;
                sb->scroll_bottom = bot - 1;
                move_cursor_home(t);
                t->generation++;
            }
        }
        break;
    case 's': /* DECSLRM (when ?69 set) or SCOSC save cursor */
        if (t->declrm_mode) {
            int left = csi_param_default(csi, 0, 1, true);
            int right = csi_param_default(csi, 1, sb->cols, true);
            if (left < 1) left = 1;
            if (right > sb->cols) right = sb->cols;
            if (left < right) {
                sb->margin_left = left - 1;
                sb->margin_right = right - 1;
                move_cursor_home(t);
                t->generation++;
            }
        } else if (csi->param_count == 0) {
            sb->csi_saved.row = sb->cursor_row;
            sb->csi_saved.col = sb->cursor_col;
            sb->csi_saved.pending_wrap = sb->pending_wrap;
        }
        break;
    case 't': /* Window ops (XTWINOPS) */
        {
            int op = csi_param_default(csi, 0, 0, false);
            if (csi->param_count == 1) {
                char buf[64];
                int n = 0;
                int cw = (t->cell_w_px > 0) ? t->cell_w_px : 8;
                int ch = (t->cell_h_px > 0) ? t->cell_h_px : 16;
                if (op == 14) {
                    n = snprintf(buf, sizeof(buf), "\x1b[4;%ld;%ldt",
                                 (long)sb->rows * (long)ch,
                                 (long)sb->cols * (long)cw);
                } else if (op == 16) {
                    n = snprintf(buf, sizeof(buf), "\x1b[6;%d;%dt", ch, cw);
                } else if (op == 18) {
                    n = snprintf(buf, sizeof(buf), "\x1b[8;%d;%dt",
                                 sb->rows, sb->cols);
                }
                if (n > 0 && (size_t)n < sizeof(buf))
                    send_reply(t, buf, (size_t)n);
            }
        }
        break;
    case 'u': /* Restore cursor position (RCP) */
        if (csi->param_count == 0) {
            sb->cursor_row = sb->csi_saved.row;
            sb->cursor_col = sb->csi_saved.col;
            if (sb->cursor_row < 0) sb->cursor_row = 0;
            if (sb->cursor_row >= sb->rows) sb->cursor_row = sb->rows - 1;
            if (sb->cursor_col < 0) sb->cursor_col = 0;
            if (sb->cursor_col >= sb->cols) sb->cursor_col = sb->cols - 1;
            sb->pending_wrap = sb->csi_saved.pending_wrap;
            sb->has_base_cell = false;
            sb->pending_zwj = false;
            t->generation++;
        }
        break;
    default:
        break;
    }
}

static size_t utf8_seq_len(uint8_t lead)
{
    if (lead < 0x80u) return 1;
    if ((lead & 0xE0u) == 0xC0u) return 2;
    if ((lead & 0xF0u) == 0xE0u) return 3;
    if ((lead & 0xF8u) == 0xF0u) return 4;
    return 0;
}

static bool ascii_ieq_prefix(const char *s, size_t len, const char *prefix)
{
    size_t plen = strlen(prefix);
    if (len < plen)
        return false;
    for (size_t i = 0; i < plen; i++) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b)
            return false;
    }
    return true;
}

static uint16_t intern_hyperlink(Terminal *t, const char *uri, size_t len)
{
    if (!uri || len == 0)
        return 0;

    /* Strict scheme allowlist (case-insensitive). */
    if (!ascii_ieq_prefix(uri, len, "http://") &&
        !ascii_ieq_prefix(uri, len, "https://") &&
        !ascii_ieq_prefix(uri, len, "file://") &&
        !ascii_ieq_prefix(uri, len, "mailto:")) {
        return 0;
    }

    /* Strip control bytes & cap at TERM_MAX_URI_BYTES without splitting UTF-8. */
    char clean[TERM_MAX_URI_BYTES + 1];
    size_t clen = 0;
    size_t pos = 0;
    while (pos < len) {
        uint8_t b = (uint8_t)uri[pos];
        if (b < 0x20u || b == 0x7Fu) {
            pos++;
            continue;
        }
        if (b == 0xC2u && pos + 1 < len &&
            (uint8_t)uri[pos + 1] >= 0x80u && (uint8_t)uri[pos + 1] <= 0x9Fu) {
            pos += 2;
            continue;
        }
        size_t slen = utf8_seq_len(b);
        if (slen == 0 || pos + slen > len) {
            pos++;
            continue;
        }
        bool valid = true;
        for (size_t k = 1; k < slen; k++) {
            if (((uint8_t)uri[pos + k] & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            pos++;
            continue;
        }
        if (clen + slen > TERM_MAX_URI_BYTES)
            break;
        memcpy(clean + clen, uri + pos, slen);
        clen += slen;
        pos += slen;
    }
    clean[clen] = '\0';
    if (clen == 0)
        return 0;

    /* Deduplicate existing entry. */
    for (size_t i = 0; i < t->hyperlink_count; i++) {
        if (strcmp(t->hyperlink_uris[i], clean) == 0)
            return (uint16_t)(i + 1u);
    }

    if (t->hyperlink_count >= TERM_MAX_HYPERLINKS)
        return 0;

    if (t->hyperlink_count == t->hyperlink_cap) {
        size_t ncap = t->hyperlink_cap ? t->hyperlink_cap * 2u : 32u;
        if (ncap > TERM_MAX_HYPERLINKS)
            ncap = TERM_MAX_HYPERLINKS;
        char **nt = realloc(t->hyperlink_uris, ncap * sizeof(char *));
        if (!nt)
            return 0;
        t->hyperlink_uris = nt;
        t->hyperlink_cap = ncap;
    }

    char *copy = malloc(clen + 1u);
    if (!copy)
        return 0;
    memcpy(copy, clean, clen + 1u);
    t->hyperlink_uris[t->hyperlink_count++] = copy;
    return (uint16_t)t->hyperlink_count;
}

static int b64_val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool base64_decode_strict(const uint8_t *in, size_t in_len,
                                 char **out_buf, size_t *out_len)
{
    size_t max_out = (in_len / 4u + 1u) * 3u;
    if (max_out > TERM_MAX_OSC52_BYTES + 3u)
        max_out = TERM_MAX_OSC52_BYTES + 3u;

    char *dst = malloc(max_out + 1u);
    if (!dst)
        return false;

    uint32_t acc = 0;
    int bits = 0;
    int pad = 0;
    size_t dlen = 0;

    for (size_t i = 0; i < in_len; i++) {
        uint8_t c = in[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        if (c == '=') {
            pad++;
            if (pad > 2) {
                free(dst);
                return false;
            }
            continue;
        }
        if (pad > 0) {
            /* Data byte after padding is invalid. */
            free(dst);
            return false;
        }
        int v = b64_val(c);
        if (v < 0) {
            free(dst);
            return false;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (dlen >= TERM_MAX_OSC52_BYTES) {
                free(dst);
                return false;
            }
            dst[dlen++] = (char)((acc >> bits) & 0xFFu);
        }
    }

    if ((bits == 6) || (pad == 1 && bits != 2) || (pad == 2 && bits != 4)) {
        free(dst);
        return false;
    }

    dst[dlen] = '\0';
    *out_buf = dst;
    *out_len = dlen;
    return true;
}

static int hex_val(uint8_t c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static size_t sanitize_utf8_text(const uint8_t *src, size_t src_len,
                                 char *dst, size_t max_bytes)
{
    size_t pos = 0;
    size_t out_len = 0;
    while (pos < src_len) {
        uint8_t b = src[pos];
        if (b < 0x20u || b == 0x7Fu) {
            pos++;
            continue;
        }
        /* Strip UTF-8 encoded C1 controls: U+0080..U+009F -> 0xC2 0x80..0x9F */
        if (b == 0xC2u && pos + 1 < src_len &&
            src[pos + 1] >= 0x80u && src[pos + 1] <= 0x9Fu) {
            pos += 2;
            continue;
        }
        size_t slen = utf8_seq_len(b);
        if (slen == 0 || pos + slen > src_len) {
            pos++;
            continue;
        }
        bool valid = true;
        for (size_t k = 1; k < slen; k++) {
            if ((src[pos + k] & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            pos++;
            continue;
        }
        if (out_len + slen > max_bytes)
            break;
        memcpy(dst + out_len, src + pos, slen);
        out_len += slen;
        pos += slen;
    }
    dst[out_len] = '\0';
    return out_len;
}

static void handle_osc4(Terminal *t, const uint8_t *payload, size_t plen)
{
    size_t pos = 0;
    while (pos < plen) {
        unsigned idx = 0;
        bool has_digit = false;
        while (pos < plen && payload[pos] >= '0' && payload[pos] <= '9') {
            has_digit = true;
            if (idx < 1000u)
                idx = idx * 10u + (unsigned)(payload[pos] - '0');
            pos++;
        }
        if (!has_digit || pos >= plen || payload[pos] != ';')
            return;
        pos++; /* skip ';' */

        size_t spec_start = pos;
        while (pos < plen && payload[pos] != ';')
            pos++;
        size_t spec_len = pos - spec_start;
        if (pos < plen && payload[pos] == ';')
            pos++;

        if (idx < 256u && spec_len == 1u && payload[spec_start] == '?') {
            uint32_t rgb = t->palette_rgb[idx];
            unsigned r = (unsigned)((rgb >> 16) & 0xFFu) * 0x0101u;
            unsigned g = (unsigned)((rgb >> 8) & 0xFFu) * 0x0101u;
            unsigned b = (unsigned)(rgb & 0xFFu) * 0x0101u;
            char reply[64];
            int n = snprintf(reply, sizeof(reply),
                             "\x1b]4;%u;rgb:%04x/%04x/%04x\x1b\\", idx, r, g, b);
            if (n > 0 && (size_t)n < sizeof(reply))
                send_reply(t, reply, (size_t)n);
        }
    }
}

static void handle_osc7(Terminal *t, const uint8_t *payload, size_t plen, bool truncated)
{
    if (truncated || plen < 8u)
        return;
    if (!ascii_ieq_prefix((const char *)payload, plen, "file://"))
        return;

    /* Find first '/' after host (file://<host>/<path>). */
    const uint8_t *path_start = memchr(payload + 7u, '/', plen - 7u);
    if (!path_start)
        return;

    size_t enc_len = (size_t)((payload + plen) - path_start);
    uint8_t decoded[TERM_MAX_CWD_BYTES];
    size_t dlen = 0;

    for (size_t i = 0; i < enc_len && dlen < TERM_MAX_CWD_BYTES; i++) {
        uint8_t b = path_start[i];
        if (b == '%' && i + 2 < enc_len) {
            int hi = hex_val(path_start[i + 1]);
            int lo = hex_val(path_start[i + 2]);
            if (hi >= 0 && lo >= 0) {
                decoded[dlen++] = (uint8_t)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        decoded[dlen++] = b;
    }

    char clean[TERM_MAX_CWD_BYTES + 1];
    size_t clen = sanitize_utf8_text(decoded, dlen, clean, TERM_MAX_CWD_BYTES);
    if (clen > 0 && clean[0] == '/') {
        memcpy(t->cwd, clean, clen + 1u);
    }
}

static void handle_osc_color_query(Terminal *t, unsigned cmd, uint32_t rgb)
{
    unsigned r = (unsigned)((rgb >> 16) & 0xFFu) * 0x0101u;
    unsigned g = (unsigned)((rgb >> 8) & 0xFFu) * 0x0101u;
    unsigned b = (unsigned)(rgb & 0xFFu) * 0x0101u;
    char reply[64];
    int n = snprintf(reply, sizeof(reply),
                     "\x1b]%u;rgb:%04x/%04x/%04x\x1b\\", cmd, r, g, b);
    if (n > 0 && (size_t)n < sizeof(reply))
        send_reply(t, reply, (size_t)n);
}

static void handle_osc133(Terminal *t, const uint8_t *payload, size_t len)
{
    if (len == 0)
        return;
    ScreenBuffer *sb = t->active;
    TerminalLine *line = &sb->lines[sb->cursor_row];
    uint8_t kind = payload[0];

    switch (kind) {
    case 'A':
        line->prompt_mark = TERM_PROMPT_A;
        t->command_running = false;
        t->generation++;
        break;
    case 'B':
        if (line->prompt_mark == TERM_PROMPT_NONE)
            line->prompt_mark = TERM_PROMPT_B;
        t->command_running = false;
        t->generation++;
        break;
    case 'C':
        if (line->prompt_mark == TERM_PROMPT_NONE)
            line->prompt_mark = TERM_PROMPT_C;
        t->command_running = true;
        t->generation++;
        break;
    case 'D':
        if (line->prompt_mark == TERM_PROMPT_NONE)
            line->prompt_mark = TERM_PROMPT_D;
        t->command_running = false;
        if (len >= 2 && payload[1] == ';') {
            size_t p = 2;
            bool neg = false;
            if (p < len && payload[p] == '-') {
                neg = true;
                p++;
            }
            long val = 0;
            bool has_digit = false;
            while (p < len && payload[p] >= '0' && payload[p] <= '9') {
                has_digit = true;
                if (val < (long)INT_MAX / 10L)
                    val = val * 10L + (long)(payload[p] - '0');
                p++;
            }
            if (has_digit) {
                if (neg) val = -val;
                if (val > INT_MAX) val = INT_MAX;
                if (val < INT_MIN) val = INT_MIN;
                t->last_exit_code = (int)val;
            }
        }
        t->generation++;
        break;
    default:
        break;
    }
}

static void handle_osc9(Terminal *t, const uint8_t *payload, size_t plen)
{
    /* OSC 9;4;<state>[;<pct>] progress bar */
    if (plen >= 2 && payload[0] == '4' && payload[1] == ';') {
        size_t p = 2;
        unsigned state = 0;
        bool has_state = false;
        while (p < plen && payload[p] >= '0' && payload[p] <= '9') {
            has_state = true;
            if (state < 100u)
                state = state * 10u + (unsigned)(payload[p] - '0');
            p++;
        }
        if (!has_state)
            return;
        if (state > TERM_PROGRESS_PAUSED)
            state = TERM_PROGRESS_PAUSED;

        uint8_t pct = (state == TERM_PROGRESS_NONE) ? 0u : t->progress_pct;
        if (p < plen && payload[p] == ';') {
            p++;
            unsigned val = 0;
            bool has_pct = false;
            while (p < plen && payload[p] >= '0' && payload[p] <= '9') {
                has_pct = true;
                if (val < 1000u)
                    val = val * 10u + (unsigned)(payload[p] - '0');
                p++;
            }
            if (has_pct) {
                if (val > 100u)
                    val = 100u;
                pct = (uint8_t)val;
            }
        }
        if (state == TERM_PROGRESS_NONE)
            pct = 0u;

        if (t->progress_state != (uint8_t)state || t->progress_pct != pct) {
            t->progress_state = (uint8_t)state;
            t->progress_pct = pct;
            t->generation++;
        }
        return;
    }

    if (!t->config.notify)
        return;

    char body[512 + 1];
    (void)sanitize_utf8_text(payload, plen, body, 512);
    t->config.notify(t->config.user, "", body);
}

static void handle_osc777(Terminal *t, const uint8_t *payload, size_t plen)
{
    if (!t->config.notify)
        return;
    if (plen < 7 || memcmp(payload, "notify;", 7) != 0)
        return;
    const uint8_t *rest = payload + 7;
    size_t rlen = plen - 7;
    const uint8_t *sep = memchr(rest, ';', rlen);
    if (!sep)
        return;

    char title[256 + 1];
    char body[512 + 1];
    (void)sanitize_utf8_text(rest, (size_t)(sep - rest), title, 256);
    (void)sanitize_utf8_text(sep + 1, (size_t)((rest + rlen) - (sep + 1)), body, 512);
    t->config.notify(t->config.user, title, body);
}

static void on_osc_dispatch(void *user, const uint8_t *data, size_t len, bool truncated)
{
    Terminal *t = user;

    if (!data || len == 0)
        return;

    /* Parse numeric OSC command before first ';'. */
    size_t pos = 0;
    unsigned cmd = 0;
    bool has_digit = false;
    while (pos < len && data[pos] >= '0' && data[pos] <= '9') {
        has_digit = true;
        if (cmd < 10000u)
            cmd = cmd * 10u + (unsigned)(data[pos] - '0');
        pos++;
    }
    if (!has_digit || pos >= len || data[pos] != ';')
        return;
    pos++; /* skip ';' */

    const uint8_t *payload = data + pos;
    size_t plen = len - pos;

    if (cmd == 4) {
        handle_osc4(t, payload, plen);
        return;
    }

    if (cmd == 7) {
        handle_osc7(t, payload, plen, truncated);
        return;
    }

    if (cmd == 8) {
        /* OSC 8 ; params ; URI */
        const uint8_t *sep = memchr(payload, ';', plen);
        if (!sep)
            return;
        const char *uri = (const char *)(sep + 1);
        size_t ulen = (size_t)((payload + plen) - (sep + 1));
        t->active_hyperlink_id = (ulen == 0) ? 0u : intern_hyperlink(t, uri, ulen);
        return;
    }

    if (cmd == 9) {
        handle_osc9(t, payload, plen);
        return;
    }

    if (cmd == 10 || cmd == 11 || cmd == 12) {
        if (plen == 1 && payload[0] == '?') {
            uint32_t rgb = (cmd == 10) ? t->default_fg_rgb
                         : (cmd == 11) ? t->default_bg_rgb
                                       : t->default_cursor_rgb;
            handle_osc_color_query(t, cmd, rgb);
        }
        return;
    }

    if (cmd == 52) {
        if (truncated || !t->config.clipboard_write)
            return;
        const uint8_t *sep = memchr(payload, ';', plen);
        if (!sep)
            return;
        const uint8_t *b64 = sep + 1;
        size_t b64_len = (size_t)((payload + plen) - b64);
        /* Ignore clipboard read query ('?') by default. */
        if (b64_len == 1 && b64[0] == '?')
            return;
        if (b64_len == 0) {
            t->config.clipboard_write(t->config.user, "", 0);
            return;
        }
        char *decoded = NULL;
        size_t dlen = 0;
        if (base64_decode_strict(b64, b64_len, &decoded, &dlen)) {
            t->config.clipboard_write(t->config.user, decoded, dlen);
            free(decoded);
        }
        return;
    }

    if (cmd == 133) {
        handle_osc133(t, payload, plen);
        return;
    }

    if (cmd == 777) {
        handle_osc777(t, payload, plen);
        return;
    }

    if (!t->config.title)
        return;

    /* Only handle OSC 0 and OSC 2; ignore OSC 1 and others. */
    if (cmd != 0 && cmd != 2)
        return;

    /* Sanitize: strip C0 (0x00..0x1F), DEL (0x7F), and UTF-8 C1 (U+0080..U+009F),
     * capping at TERM_MAX_TITLE_BYTES without splitting multibyte UTF-8. */
    char out[TERM_MAX_TITLE_BYTES + 1];
    (void)sanitize_utf8_text(payload, plen, out, TERM_MAX_TITLE_BYTES);
    t->config.title(t->config.user, out);
}

static const char *lookup_xtgettcap(const char *name)
{
    if (strcmp(name, "TN") == 0)
        return "xterm-256color";
    if (strcmp(name, "RGB") == 0)
        return "1";
    if (strcmp(name, "Tc") == 0)
        return "1";
    if (strcmp(name, "colors") == 0)
        return "256";
    if (strcmp(name, "Smulx") == 0)
        return "\x1b[4:%p1%dm";
    if (strcmp(name, "Setulc") == 0)
        return "\x1b[58:2::%p1%{65536}%/%d:%p1%{256}%/%{255}%&%d:%p1%{255}%&%d%;m";
    if (strcmp(name, "Sync") == 0)
        return "\x1b[?2026h";
    if (strcmp(name, "Su") == 0)
        return "1";
    return NULL;
}

static void reply_xtgettcap_entry(Terminal *t, const char *hex_tok, size_t tok_len)
{
    if (tok_len == 0 || (tok_len & 1u) != 0 || tok_len > 256u)
        return;

    char name[129];
    size_t nlen = tok_len / 2u;
    for (size_t i = 0; i < nlen; i++) {
        int hi = hex_val((uint8_t)hex_tok[i * 2u]);
        int lo = hex_val((uint8_t)hex_tok[i * 2u + 1u]);
        if (hi < 0 || lo < 0)
            return;
        name[i] = (char)((hi << 4) | lo);
    }
    name[nlen] = '\0';

    const char *val = lookup_xtgettcap(name);
    char reply[1024];
    if (!val) {
        int n = snprintf(reply, sizeof(reply), "\x1bP0+r%.*s\x1b\\", (int)tok_len, hex_tok);
        if (n > 0 && (size_t)n < sizeof(reply))
            send_reply(t, reply, (size_t)n);
        return;
    }

    size_t vlen = strlen(val);
    char hex_val_buf[512];
    if (vlen * 2u >= sizeof(hex_val_buf))
        return;
    static const char hexdig[] = "0123456789abcdef";
    for (size_t i = 0; i < vlen; i++) {
        uint8_t b = (uint8_t)val[i];
        hex_val_buf[i * 2u] = hexdig[(b >> 4) & 0x0Fu];
        hex_val_buf[i * 2u + 1u] = hexdig[b & 0x0Fu];
    }
    hex_val_buf[vlen * 2u] = '\0';

    int n = snprintf(reply, sizeof(reply), "\x1bP1+r%.*s=%s\x1b\\",
                     (int)tok_len, hex_tok, hex_val_buf);
    if (n > 0 && (size_t)n < sizeof(reply))
        send_reply(t, reply, (size_t)n);
}

static void on_dcs_hook(void *user, const TerminalCsi *header)
{
    Terminal *t = user;
    t->dcs_len = 0;
    t->dcs_overflow = false;
    t->dcs_xtgettcap = (header &&
                        header->private_marker == 0 &&
                        header->param_count == 0 &&
                        header->intermediate_count == 1 &&
                        header->intermediates[0] == '+' &&
                        header->final_byte == 'q');
}

static void on_dcs_put(void *user, uint8_t byte)
{
    Terminal *t = user;
    if (!t->dcs_xtgettcap || t->dcs_overflow)
        return;
    if (t->dcs_len < TERM_PARSER_MAX_STRING_LEN) {
        t->dcs_buf[t->dcs_len++] = (char)byte;
    } else {
        t->dcs_overflow = true;
    }
}

static void on_dcs_unhook(void *user)
{
    Terminal *t = user;
    if (!t->dcs_xtgettcap)
        return;
    t->dcs_xtgettcap = false;
    if (t->dcs_overflow || t->dcs_len == 0) {
        t->dcs_len = 0;
        t->dcs_overflow = false;
        return;
    }
    t->dcs_buf[t->dcs_len] = '\0';
    const char *p = t->dcs_buf;
    const char *end = t->dcs_buf + t->dcs_len;
    while (p < end) {
        const char *semi = memchr(p, ';', (size_t)(end - p));
        const char *tok_end = semi ? semi : end;
        reply_xtgettcap_entry(t, p, (size_t)(tok_end - p));
        p = semi ? (semi + 1) : end;
    }
    t->dcs_len = 0;
}

static void on_apc_dispatch(void *user, const uint8_t *data, size_t len, bool truncated)
{
    Terminal *t = user;
    if (truncated || !t->gfx || !data || len == 0 || data[0] != 'G')
        return;

    sync_gfx_prune(t);

    ScreenBuffer *sb = t->active;
    int adv_rows = 0;
    int adv_col = 0;
    char reply[256];
    size_t reply_len = 0;

    bool changed = gfx_handle_apc(t->gfx, data, len,
                                  sb->sb_count + sb->cursor_row,
                                  sb->cursor_col,
                                  sb->cols, sb->rows,
                                  &adv_rows, &adv_col,
                                  reply, sizeof(reply), &reply_len);
    if (reply_len > 0)
        send_reply(t, reply, reply_len);

    if (adv_rows > 0) {
        for (int i = 0; i < adv_rows; i++)
            do_index(t);
        sync_gfx_prune(t);
    }
    if (adv_col != 0) {
        int next_col = sb->cursor_col + adv_col;
        if (next_col < 0) next_col = 0;
        if (next_col >= sb->cols) next_col = sb->cols - 1;
        sb->cursor_col = next_col;
        sb->pending_wrap = false;
        sb->has_base_cell = false;
    }
    if (changed)
        t->generation++;
}

Terminal *terminal_create(const TerminalConfig *config)
{
    if (!config || config->columns < 1 || config->rows < 1)
        return NULL;

    int sb_lines = config->scrollback_lines;
    if (sb_lines == 0)
        sb_lines = TERM_DEFAULT_SCROLLBACK;
    else if (sb_lines < 0)
        sb_lines = 0;

    Terminal *t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;

    t->config = *config;
    t->config.scrollback_lines = sb_lines;

    t->gfx = gfx_create();
    if (!screen_init(&t->primary, config->columns, config->rows, sb_lines) ||
        !screen_init(&t->alt, config->columns, config->rows, 0) ||
        !resize_tab_stops(t, config->columns) ||
        !t->gfx) {
        gfx_destroy(t->gfx);
        free(t->tab_stops);
        screen_destroy(&t->primary);
        screen_destroy(&t->alt);
        free(t);
        return NULL;
    }

    t->primary.graphemes_ptr = &t->graphemes;
    t->alt.graphemes_ptr = &t->graphemes;
    t->active = &t->primary;
    t->alt_active = false;
    t->fg = TERM_COLOR_DEFAULT;
    t->bg = TERM_COLOR_DEFAULT;
    t->underline_color = TERM_COLOR_DEFAULT;
    t->underline_style = TERM_ULINE_NONE;
    t->attrs = 0;
    if (config->default_fg_rgb == 0 &&
        config->default_bg_rgb == 0 &&
        config->default_cursor_rgb == 0) {
        t->default_fg_rgb = 0xE6E6E6u;
        t->default_bg_rgb = 0x1A1A1Au;
        t->default_cursor_rgb = 0xE6E6E6u;
    } else {
        t->default_fg_rgb = config->default_fg_rgb & 0x00FFFFFFu;
        t->default_bg_rgb = config->default_bg_rgb & 0x00FFFFFFu;
        t->default_cursor_rgb = config->default_cursor_rgb & 0x00FFFFFFu;
    }
    init_default_palette(t);
    t->cell_w_px = 8;
    t->cell_h_px = 16;
    t->auto_wrap = true;
    t->cursor_visible = true;
    t->cursor_style = TERM_CURSOR_BLOCK;
    t->mouse_mode = TERM_MOUSE_NONE;
    t->mouse_sgr = false;
    t->focus_events = false;
    t->sync_output = false;
    t->reverse_video = false;
    t->grapheme_mode = false;
    t->declrm_mode = false;
    t->progress_state = TERM_PROGRESS_NONE;
    t->progress_pct = 0;
    t->generation = 1;

    TerminalParserCallbacks cbs = {
        .print = on_print,
        .execute = on_execute,
        .esc_dispatch = on_esc_dispatch,
        .csi_dispatch = on_csi_dispatch,
        .osc_dispatch = on_osc_dispatch,
        .dcs_hook = on_dcs_hook,
        .dcs_put = on_dcs_put,
        .dcs_unhook = on_dcs_unhook,
        .apc_dispatch = on_apc_dispatch,
    };
    terminal_parser_init(&t->parser, &cbs, t);
    sync_view(t);
    return t;
}

void terminal_feed(Terminal *t, const uint8_t *data, size_t len)
{
    if (!t || (!data && len > 0))
        return;
    terminal_parser_feed(&t->parser, data, len);
    sync_gfx_prune(t);
    sync_view(t);
}

bool terminal_resize(Terminal *t, int columns, int rows)
{
    if (!t || columns < 1 || rows < 1)
        return false;

    bool *new_tabs = alloc_resized_tab_stops(t, columns);
    if (!new_tabs)
        return false;
    if (!screen_resize_reflow(&t->primary, columns, rows)) {
        free(new_tabs);
        return false;
    }
    if (!screen_resize(&t->alt, columns, rows)) {
        /* Best-effort sync back if alt resize fails */
        free(new_tabs);
        (void)screen_resize_reflow(&t->primary, t->alt.cols, t->alt.rows);
        sync_view(t);
        return false;
    }

    free(t->tab_stops);
    t->tab_stops = new_tabs;
    t->tab_stop_cols = columns;
    sync_gfx_prune(t);
    t->generation++;
    sync_view(t);
    return true;
}

const TerminalScreen *terminal_screen(const Terminal *t)
{
    if (!t)
        return NULL;
    return &t->view;
}

void terminal_destroy(Terminal *t)
{
    if (!t)
        return;
    terminal_parser_destroy(&t->parser);
    clear_hyperlinks(t);
    grapheme_table_destroy(t->graphemes);
    gfx_destroy(t->gfx);
    free(t->tab_stops);
    screen_destroy(&t->primary);
    screen_destroy(&t->alt);
    free(t);
}

void terminal_clear_dirty(Terminal *t)
{
    if (!t)
        return;
    screen_clear_dirty(&t->primary);
    screen_clear_dirty(&t->alt);
}

uint64_t terminal_generation(const Terminal *t)
{
    return t ? t->generation : 0;
}

void terminal_cursor_pos(const Terminal *t, int *row, int *col)
{
    if (!t) {
        if (row) *row = 0;
        if (col) *col = 0;
        return;
    }
    if (row) *row = t->active->cursor_row;
    if (col) *col = t->active->cursor_col;
}

bool terminal_cursor_visible(const Terminal *t)
{
    return t ? t->cursor_visible : false;
}

bool terminal_app_cursor_keys(const Terminal *t)
{
    return t ? t->app_cursor_keys : false;
}

bool terminal_bracketed_paste(const Terminal *t)
{
    return t ? t->bracketed_paste : false;
}

bool terminal_alt_screen(const Terminal *t)
{
    return t ? t->alt_active : false;
}

bool terminal_sync_output(const Terminal *t)
{
    return t ? t->sync_output : false;
}

TermMouseMode terminal_mouse_mode(const Terminal *t)
{
    return t ? t->mouse_mode : TERM_MOUSE_NONE;
}

bool terminal_mouse_sgr(const Terminal *t)
{
    return t ? t->mouse_sgr : false;
}

bool terminal_focus_events(const Terminal *t)
{
    return t ? t->focus_events : false;
}

bool terminal_reverse_video(const Terminal *t)
{
    return t ? t->reverse_video : false;
}

bool terminal_grapheme_mode(const Terminal *t)
{
    return t ? t->grapheme_mode : false;
}

void terminal_progress(const Terminal *t, uint8_t *out_state, uint8_t *out_pct)
{
    if (out_state)
        *out_state = t ? t->progress_state : TERM_PROGRESS_NONE;
    if (out_pct)
        *out_pct = t ? t->progress_pct : 0u;
}

TermCursorStyle terminal_cursor_style(const Terminal *t)
{
    return t ? t->cursor_style : TERM_CURSOR_BLOCK;
}

uint32_t terminal_kitty_kbd_flags(const Terminal *t)
{
    return t ? active_kbd_flags(t->active) : 0u;
}

const char *terminal_hyperlink_uri(const Terminal *t, uint16_t id)
{
    if (!t || id == 0 || (size_t)id > t->hyperlink_count)
        return NULL;
    return t->hyperlink_uris[id - 1u];
}

size_t terminal_cell_utf8(const Terminal *t, const TerminalCell *cell, char *out, size_t cap)
{
    const GraphemeTable *gt = t ? t->graphemes : NULL;
    return screen_cell_utf8(gt, cell, out, cap);
}

const char *terminal_cwd(const Terminal *t)
{
    return t ? t->cwd : "";
}

uint64_t terminal_bell_count(const Terminal *t)
{
    return t ? t->bell_count : 0u;
}

bool terminal_command_running(const Terminal *t)
{
    return t ? t->command_running : false;
}

int terminal_last_exit_code(const Terminal *t)
{
    return t ? t->last_exit_code : 0;
}

int terminal_find_prompt_row(const Terminal *t, int from_abs_row, int dir)
{
    if (!t || dir == 0)
        return -1;
    const ScreenBuffer *sb = t->active;
    int total = sb->sb_count + sb->rows;
    if (total <= 0)
        return -1;

    if (dir < 0) {
        int start = from_abs_row - 1;
        if (start >= total) start = total - 1;
        for (int r = start; r >= 0; r--) {
            const TerminalLine *line = screen_get_abs_line(sb, r);
            if (line && (line->prompt_mark == TERM_PROMPT_A ||
                         line->prompt_mark == TERM_PROMPT_B)) {
                return r;
            }
        }
    } else {
        int start = from_abs_row + 1;
        if (start < 0) start = 0;
        for (int r = start; r < total; r++) {
            const TerminalLine *line = screen_get_abs_line(sb, r);
            if (line && (line->prompt_mark == TERM_PROMPT_A ||
                         line->prompt_mark == TERM_PROMPT_B)) {
                return r;
            }
        }
    }
    return -1;
}

void terminal_set_default_colors(Terminal *t,
                                 uint32_t fg_rgb,
                                 uint32_t bg_rgb,
                                 uint32_t cursor_rgb)
{
    if (!t)
        return;
    t->default_fg_rgb = fg_rgb & 0x00FFFFFFu;
    t->default_bg_rgb = bg_rgb & 0x00FFFFFFu;
    t->default_cursor_rgb = cursor_rgb & 0x00FFFFFFu;
}

void terminal_set_palette_color(Terminal *t, int index, uint32_t rgb)
{
    if (!t || index < 0 || index >= 256)
        return;
    t->palette_rgb[index] = rgb & 0x00FFFFFFu;
}

void terminal_set_cell_size(Terminal *t, int cell_w_px, int cell_h_px)
{
    if (!t)
        return;
    if (cell_w_px <= 0)
        cell_w_px = 8;
    else if (cell_w_px > 512)
        cell_w_px = 512;
    if (cell_h_px <= 0)
        cell_h_px = 16;
    else if (cell_h_px > 512)
        cell_h_px = 512;
    t->cell_w_px = cell_w_px;
    t->cell_h_px = cell_h_px;
}

void terminal_clear_scrollback(Terminal *t)
{
    if (!t)
        return;
    int old_sb = t->primary.sb_count;
    screen_clear_scrollback(&t->primary);
    if (t->gfx && old_sb > 0)
        gfx_on_scrollback_prune(t->gfx, old_sb);
    t->generation++;
    sync_view(t);
}

void terminal_reset(Terminal *t)
{
    if (!t)
        return;
    terminal_parser_reset(&t->parser);
    full_reset(t);
    sync_view(t);
}

const TerminalGraphics *terminal_graphics(const Terminal *t)
{
    return t ? t->gfx : NULL;
}

size_t terminal_search(const Terminal *t,
                       const char *utf8_needle,
                       bool case_sensitive,
                       TerminalSearchMatch *out,
                       size_t max_matches)
{
    if (!t)
        return 0;
    return screen_search(t->active, utf8_needle, case_sensitive, out, max_matches);
}

int terminal_scrollback_count(const Terminal *t)
{
    if (!t || t->alt_active)
        return 0;
    return t->primary.sb_count;
}

const TerminalLine *terminal_get_line(const Terminal *t, int scrollback_offset, int row)
{
    if (!t || row < 0 || row >= t->active->rows)
        return NULL;

    if (t->alt_active)
        return screen_get_abs_line(&t->alt, row);

    int sb_count = t->primary.sb_count;
    if (scrollback_offset < 0)
        scrollback_offset = 0;
    if (scrollback_offset > sb_count)
        scrollback_offset = sb_count;

    int abs_row = (sb_count - scrollback_offset) + row;
    return screen_get_abs_line(&t->primary, abs_row);
}

char *terminal_extract_text(const Terminal *t,
                            int start_row, int start_col,
                            int end_row, int end_col)
{
    if (!t)
        return NULL;
    return screen_extract_text(t->active, start_row, start_col, end_row, end_col);
}

char *terminal_extract_rect(const Terminal *t,
                            int start_abs_row, int start_col,
                            int end_abs_row, int end_col)
{
    if (!t)
        return NULL;
    return screen_extract_rect(t->active, start_abs_row, start_col, end_abs_row, end_col);
}
