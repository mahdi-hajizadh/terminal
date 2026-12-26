#include "terminal/terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    uint16_t attrs;

    /* Modes */
    bool app_cursor_keys; /* DECCKM (?1) */
    bool origin_mode;     /* DECOM (?6) */
    bool auto_wrap;       /* DECAWM (?7) */
    bool cursor_visible;  /* DECTCEM (?25) */
    bool bracketed_paste; /* ?2004 */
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
    dst->attrs = t->attrs;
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

    t->fg = src->fg;
    t->bg = src->bg;
    t->attrs = src->attrs;
    t->origin_mode = src->origin_mode;
    t->charset_g0 = src->charset_g0;
    t->charset_g1 = src->charset_g1;
    t->active_gl = src->active_gl;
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
    t->generation++;
}

static void move_cursor_home(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    sb->cursor_row = t->origin_mode ? sb->scroll_top : 0;
    sb->cursor_col = 0;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
}

static void do_index(Terminal *t)
{
    ScreenBuffer *sb = t->active;
    sb->pending_wrap = false;
    sb->has_base_cell = false;

    if (sb->cursor_row == sb->scroll_bottom) {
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

    if (sb->cursor_row == sb->scroll_top) {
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
        break;
    case 0x08: /* BS */
        sb->pending_wrap = false;
        sb->has_base_cell = false;
        t->last_printed_cp = 0;
        if (sb->cursor_col > 0)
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
        t->last_printed_cp = 0;
        sb->cursor_col = 0;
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
    t->attrs = 0;
    t->app_cursor_keys = false;
    t->origin_mode = false;
    t->auto_wrap = true;
    t->cursor_visible = true;
    t->bracketed_paste = false;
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
    t->primary.cursor_row = 0;
    t->primary.cursor_col = 0;
    t->primary.pending_wrap = false;
    t->primary.has_base_cell = false;
    screen_erase_display(&t->primary, 2, TERM_COLOR_DEFAULT);
    screen_clear_scrollback(&t->primary);
    memset(&t->primary.saved, 0, sizeof(t->primary.saved));
    memset(&t->primary.csi_saved, 0, sizeof(t->primary.csi_saved));

    t->alt.scroll_top = 0;
    t->alt.scroll_bottom = t->alt.rows - 1;
    t->alt.cursor_row = 0;
    t->alt.cursor_col = 0;
    t->alt.pending_wrap = false;
    t->alt.has_base_cell = false;
    screen_erase_display(&t->alt, 2, TERM_COLOR_DEFAULT);
    memset(&t->alt.saved, 0, sizeof(t->alt.saved));
    memset(&t->alt.csi_saved, 0, sizeof(t->alt.csi_saved));

    t->generation++;
}

static void soft_reset(Terminal *t)
{
    t->fg = TERM_COLOR_DEFAULT;
    t->bg = TERM_COLOR_DEFAULT;
    t->attrs = 0;
    t->app_cursor_keys = false;
    t->origin_mode = false;
    t->auto_wrap = true;
    t->cursor_visible = true;
    t->insert_mode = false;
    t->sync_output = false;
    t->charset_g0 = CHARSET_ASCII;
    t->charset_g1 = CHARSET_ASCII;
    t->active_gl = 0;
    t->last_printed_cp = 0;

    ScreenBuffer *sb = t->active;
    sb->scroll_top = 0;
    sb->scroll_bottom = sb->rows - 1;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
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
            cell->attributes = 0;
            cell->width = 1;
        }
        line->wrapped = false;
        line->dirty = true;
    }
    sb->scroll_top = 0;
    sb->scroll_bottom = sb->rows - 1;
    sb->cursor_row = 0;
    sb->cursor_col = 0;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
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
            t->active->cursor_col = 0;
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
        t->attrs = 0;
        return;
    }

    for (size_t i = 0; i < csi->param_count; i++) {
        uint16_t code = csi->params[i].present ? csi->params[i].value : 0u;
        switch (code) {
        case 0:
            t->fg = TERM_COLOR_DEFAULT;
            t->bg = TERM_COLOR_DEFAULT;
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
            t->attrs |= TERM_ATTR_UNDERLINE;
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
    t->alt.cursor_row = 0;
    t->alt.cursor_col = 0;
    t->alt.pending_wrap = false;
    t->alt.has_base_cell = false;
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
            default:
                break;
            }
        } else if (csi->private_marker == 0) {
            if (mode == 4) /* IRM */
                t->insert_mode = enable;
        }
    }
}

static void on_csi_dispatch(void *user, const TerminalCsi *csi)
{
    Terminal *t = user;
    ScreenBuffer *sb = t->active;

    /* Handle supported single-intermediate CSI sequences. */
    if (csi->intermediate_count == 1 && csi->private_marker == 0) {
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
        return;
    }

    if (csi->intermediate_count != 0)
        return;

    /* Private-marker CSI sequences */
    if (csi->private_marker != 0) {
        if (csi->private_marker == '?' &&
            (csi->final_byte == 'h' || csi->final_byte == 'l')) {
            handle_mode(t, csi, csi->final_byte == 'h');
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
                    static const char xtv[] = "\x1bP>|terminal 0.3.0\x1b\\";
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
            t->generation++;
        }
        break;
    case 'C': /* CUF */
    case 'a': /* HPR */
        {
            int n = csi_param_default(csi, 0, 1, true);
            sb->cursor_col += n;
            if (sb->cursor_col >= sb->cols)
                sb->cursor_col = sb->cols - 1;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            t->generation++;
        }
        break;
    case 'D': /* CUB */
        {
            int n = csi_param_default(csi, 0, 1, true);
            sb->cursor_col -= n;
            if (sb->cursor_col < 0)
                sb->cursor_col = 0;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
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
            sb->cursor_col = 0;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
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
            sb->cursor_col = 0;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            t->generation++;
        }
        break;
    case 'G': /* CHA */
    case '`': /* HPA */
        {
            int col = csi_param_default(csi, 0, 1, true) - 1;
            if (col < 0) col = 0;
            if (col >= sb->cols) col = sb->cols - 1;
            sb->cursor_col = col;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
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
            } else {
                if (r < 0) r = 0;
                if (r >= sb->rows) r = sb->rows - 1;
            }
            if (c < 0) c = 0;
            if (c >= sb->cols) c = sb->cols - 1;
            sb->cursor_row = r;
            sb->cursor_col = c;
            sb->pending_wrap = false;
            sb->has_base_cell = false;
            t->generation++;
        }
        break;
    case 'J': /* ED */
        screen_erase_display(sb, csi_param_default(csi, 0, 0, false), t->bg);
        t->generation++;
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
                if (r < 1) r = 1;
                int c = sb->cursor_col + 1;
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
    case 's': /* Save cursor position (SCP) */
        if (csi->param_count == 0) {
            sb->csi_saved.row = sb->cursor_row;
            sb->csi_saved.col = sb->cursor_col;
            sb->csi_saved.pending_wrap = sb->pending_wrap;
        }
        break;
    case 't': /* Window ops (e.g. CSI 22/23 t title stack) — safely ignored */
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

static void on_osc_dispatch(void *user, const uint8_t *data, size_t len, bool truncated)
{
    Terminal *t = user;
    (void)truncated;

    if (!data || len == 0 || !t->config.title)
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

    /* Only handle OSC 0 and OSC 2; ignore OSC 1 and others. */
    if (cmd != 0 && cmd != 2)
        return;

    /* Sanitize: strip C0 (0x00..0x1F), DEL (0x7F), and UTF-8 C1 (U+0080..U+009F),
     * capping at TERM_MAX_TITLE_BYTES without splitting multibyte UTF-8. */
    char out[TERM_MAX_TITLE_BYTES + 1];
    size_t out_len = 0;

    while (pos < len) {
        uint8_t b = data[pos];
        if (b < 0x20u || b == 0x7Fu) {
            pos++;
            continue;
        }
        /* Strip UTF-8 encoded C1 controls: U+0080..U+009F -> 0xC2 0x80..0x9F */
        if (b == 0xC2u && pos + 1 < len &&
            data[pos + 1] >= 0x80u && data[pos + 1] <= 0x9Fu) {
            pos += 2;
            continue;
        }
        size_t slen = utf8_seq_len(b);
        if (slen == 0 || pos + slen > len) {
            pos++;
            continue;
        }
        /* Verify continuation bytes for safety. */
        bool valid = true;
        for (size_t k = 1; k < slen; k++) {
            if ((data[pos + k] & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            pos++;
            continue;
        }
        if (out_len + slen > TERM_MAX_TITLE_BYTES)
            break;
        memcpy(out + out_len, data + pos, slen);
        out_len += slen;
        pos += slen;
    }

    out[out_len] = '\0';
    t->config.title(t->config.user, out);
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

    if (!screen_init(&t->primary, config->columns, config->rows, sb_lines) ||
        !screen_init(&t->alt, config->columns, config->rows, 0) ||
        !resize_tab_stops(t, config->columns)) {
        free(t->tab_stops);
        screen_destroy(&t->primary);
        screen_destroy(&t->alt);
        free(t);
        return NULL;
    }

    t->active = &t->primary;
    t->alt_active = false;
    t->fg = TERM_COLOR_DEFAULT;
    t->bg = TERM_COLOR_DEFAULT;
    t->attrs = 0;
    t->auto_wrap = true;
    t->cursor_visible = true;
    t->cursor_style = TERM_CURSOR_BLOCK;
    t->mouse_mode = TERM_MOUSE_NONE;
    t->mouse_sgr = false;
    t->focus_events = false;
    t->sync_output = false;
    t->generation = 1;

    TerminalParserCallbacks cbs = {
        .print = on_print,
        .execute = on_execute,
        .esc_dispatch = on_esc_dispatch,
        .csi_dispatch = on_csi_dispatch,
        .osc_dispatch = on_osc_dispatch,
        .dcs_hook = NULL,
        .dcs_put = NULL,
        .dcs_unhook = NULL,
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

TermCursorStyle terminal_cursor_style(const Terminal *t)
{
    return t ? t->cursor_style : TERM_CURSOR_BLOCK;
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
