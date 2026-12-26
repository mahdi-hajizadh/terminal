#include "terminal/frontend.h"

#include <math.h>
#include <string.h>

/* Restrained dark charcoal theme (#181A1F background, #D8DEE9 foreground) */
static const SDL_Color kDefaultBg   = { 0x18, 0x1A, 0x1F, 0xFF };
static const SDL_Color kDefaultFg   = { 0xD8, 0xDE, 0xE9, 0xFF };
static const SDL_Color kSelectionBg = { 0x36, 0x52, 0x73, 0xFF };
static const SDL_Color kCursorBg    = { 0x5E, 0x81, 0xAC, 0xFF };
static const SDL_Color kCursorFg    = { 0x18, 0x1A, 0x1F, 0xFF };
static const SDL_Color kScrollbarFg = { 0x4C, 0x56, 0x6A, 0xC0 };

/* 16-color ANSI palette (muted modern tones on dark charcoal) */
static const SDL_Color kAnsi16[16] = {
    { 0x28, 0x2C, 0x34, 0xFF }, /* 0  black */
    { 0xE0, 0x6C, 0x75, 0xFF }, /* 1  red */
    { 0x98, 0xC3, 0x79, 0xFF }, /* 2  green */
    { 0xE5, 0xC0, 0x7B, 0xFF }, /* 3  yellow */
    { 0x61, 0xAF, 0xEF, 0xFF }, /* 4  blue */
    { 0xC6, 0x78, 0xDD, 0xFF }, /* 5  magenta */
    { 0x56, 0xB6, 0xC2, 0xFF }, /* 6  cyan */
    { 0xAB, 0xB2, 0xBF, 0xFF }, /* 7  white */
    { 0x5C, 0x63, 0x70, 0xFF }, /* 8  bright black */
    { 0xEC, 0x87, 0x90, 0xFF }, /* 9  bright red */
    { 0xAF, 0xD3, 0x95, 0xFF }, /* 10 bright green */
    { 0xF0, 0xD1, 0x97, 0xFF }, /* 11 bright yellow */
    { 0x7E, 0xC1, 0xF6, 0xFF }, /* 12 bright blue */
    { 0xD6, 0x94, 0xE8, 0xFF }, /* 13 bright magenta */
    { 0x73, 0xCA, 0xD4, 0xFF }, /* 14 bright cyan */
    { 0xE6, 0xEC, 0xF5, 0xFF }, /* 15 bright white */
};

static SDL_Color resolve_color(uint32_t encoded, bool is_fg, bool bold)
{
    uint32_t kind = TERM_COLOR_TYPE(encoded);
    if (kind == TERM_COLOR_RGB) {
        SDL_Color c = {
            TERM_COLOR_R(encoded),
            TERM_COLOR_G(encoded),
            TERM_COLOR_B(encoded),
            0xFF
        };
        return c;
    }
    if (kind == TERM_COLOR_INDEX) {
        uint8_t idx = TERM_COLOR_INDEX_VAL(encoded);
        if (bold && is_fg && idx < 8) {
            idx = (uint8_t)(idx + 8);
        }
        if (idx < 16) {
            return kAnsi16[idx];
        }
        if (idx < 232) {
            static const uint8_t kCube[6] = { 0, 95, 135, 175, 215, 255 };
            uint8_t n = (uint8_t)(idx - 16);
            uint8_t r = kCube[n / 36];
            uint8_t g = kCube[(n / 6) % 6];
            uint8_t b = kCube[n % 6];
            SDL_Color c = { r, g, b, 0xFF };
            return c;
        }
        uint8_t gray = (uint8_t)(8 + (idx - 232) * 10);
        SDL_Color c = { gray, gray, gray, 0xFF };
        return c;
    }
    return is_fg ? kDefaultFg : kDefaultBg;
}

static bool colors_equal(SDL_Color a, SDL_Color b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static void ordered_selection(const TermSelection *sel, int *r0, int *c0, int *r1, int *c1)
{
    if (sel->anchor_abs_row < sel->end_abs_row ||
        (sel->anchor_abs_row == sel->end_abs_row && sel->anchor_col <= sel->end_col)) {
        *r0 = sel->anchor_abs_row;
        *c0 = sel->anchor_col;
        *r1 = sel->end_abs_row;
        *c1 = sel->end_col;
    } else {
        *r0 = sel->end_abs_row;
        *c0 = sel->end_col;
        *r1 = sel->anchor_abs_row;
        *c1 = sel->anchor_col;
    }
}

static bool cell_selected(bool has_sel, int r0, int c0, int r1, int c1, int abs_row, int col)
{
    if (!has_sel) {
        return false;
    }
    if (abs_row < r0 || abs_row > r1) {
        return false;
    }
    if (abs_row == r0 && col < c0) {
        return false;
    }
    if (abs_row == r1 && col > c1) {
        return false;
    }
    return true;
}

void renderer_init(TermRenderState *rs)
{
    memset(rs, 0, sizeof(*rs));
    rs->force_redraw = true;
}

void renderer_invalidate(TermRenderState *rs)
{
    if (rs) {
        rs->force_redraw = true;
    }
}

bool renderer_needs_draw(const TermRenderState *rs,
                         const Terminal *term,
                         const TermWindow *win,
                         int scrollback_offset,
                         const TermSelection *sel)
{
    if (!rs || !term || !win) {
        return false;
    }
    if (rs->force_redraw) {
        return true;
    }
    if (rs->last_generation != terminal_generation(term)) {
        return true;
    }
    if (rs->last_scrollback_offset != scrollback_offset) {
        return true;
    }
    if (rs->last_px_w != win->px_w || rs->last_px_h != win->px_h ||
        fabsf(rs->last_scale - win->display_scale) >= 0.01f) {
        return true;
    }
    bool has_sel = sel && sel->has_selection;
    if (rs->last_has_selection != has_sel) {
        return true;
    }
    if (has_sel) {
        int r0, c0, r1, c1;
        ordered_selection(sel, &r0, &c0, &r1, &c1);
        if (r0 != rs->last_sel_r0 || c0 != rs->last_sel_c0 ||
            r1 != rs->last_sel_r1 || c1 != rs->last_sel_c1) {
            return true;
        }
    }
    return false;
}

void renderer_draw(TermRenderState *rs,
                   TermWindow *win,
                   TermFont *font,
                   Terminal *term,
                   int scrollback_offset,
                   const TermSelection *sel)
{
    SDL_Renderer *r = win->renderer;
    const TerminalScreen *scr = terminal_screen(term);
    if (!r || !scr) {
        return;
    }

    int sb_count = terminal_scrollback_count(term);
    if (scrollback_offset < 0) {
        scrollback_offset = 0;
    }
    if (scrollback_offset > sb_count) {
        scrollback_offset = sb_count;
    }

    bool has_sel = sel && sel->has_selection;
    int sr0 = 0, sc0 = 0, sr1 = 0, sc1 = 0;
    if (has_sel) {
        ordered_selection(sel, &sr0, &sc0, &sr1, &sc1);
    }

    float pad_x = roundf((float)TERM_PADDING_X * win->display_scale);
    float pad_y = roundf((float)TERM_PADDING_Y * win->display_scale);
    float cell_w = (float)font->cell_w;
    float cell_h = (float)font->cell_h;
    float underline_h = roundf(win->display_scale);
    if (underline_h < 1.0f) {
        underline_h = 1.0f;
    }

    SDL_SetRenderDrawColor(r, kDefaultBg.r, kDefaultBg.g, kDefaultBg.b, kDefaultBg.a);
    SDL_RenderClear(r);

    bool show_cursor = (scrollback_offset == 0) && scr->cursor_visible;
    int cur_r = scr->cursor_row;
    int cur_c = scr->cursor_col;

    /* Pass 1: cell background rectangles (coalesced per row) */
    for (int row = 0; row < scr->rows; row++) {
        const TerminalLine *line = terminal_get_line(term, scrollback_offset, row);
        if (!line || !line->cells) {
            continue;
        }
        int abs_row = (sb_count - scrollback_offset) + row;
        float y = pad_y + (float)row * cell_h;

        int run_start = -1;
        SDL_Color run_bg = kDefaultBg;

        for (int col = 0; col < scr->columns; col++) {
            const TerminalCell *cell = &line->cells[col];
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            SDL_Color bg = inv ? resolve_color(cell->foreground, true, bold)
                               : resolve_color(cell->background, false, false);

            bool selected = cell_selected(has_sel, sr0, sc0, sr1, sc1, abs_row, col);
            if (selected) {
                bg = kSelectionBg;
            }
            if (show_cursor && row == cur_r && col == cur_c) {
                bg = kCursorBg;
            }

            bool is_default = colors_equal(bg, kDefaultBg);
            if (run_start >= 0 && (is_default || !colors_equal(bg, run_bg))) {
                SDL_FRect rect = {
                    pad_x + (float)run_start * cell_w,
                    y,
                    (float)(col - run_start) * cell_w,
                    cell_h
                };
                SDL_SetRenderDrawColor(r, run_bg.r, run_bg.g, run_bg.b, run_bg.a);
                SDL_RenderFillRect(r, &rect);
                run_start = -1;
            }
            if (!is_default && run_start < 0) {
                run_start = col;
                run_bg = bg;
            }
        }
        if (run_start >= 0) {
            SDL_FRect rect = {
                pad_x + (float)run_start * cell_w,
                y,
                (float)(scr->columns - run_start) * cell_w,
                cell_h
            };
            SDL_SetRenderDrawColor(r, run_bg.r, run_bg.g, run_bg.b, run_bg.a);
            SDL_RenderFillRect(r, &rect);
        }
    }

    /* Pass 2: glyphs and underlines */
    for (int row = 0; row < scr->rows; row++) {
        const TerminalLine *line = terminal_get_line(term, scrollback_offset, row);
        if (!line || !line->cells) {
            continue;
        }
        float y = pad_y + (float)row * cell_h;

        for (int col = 0; col < scr->columns; col++) {
            const TerminalCell *cell = &line->cells[col];
            if (cell->width == 0) {
                continue; /* continuation half of a wide char */
            }

            uint8_t w = (cell->width == 2 && col + 1 < scr->columns) ? 2u : 1u;
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            bool ul = (cell->attributes & TERM_ATTR_UNDERLINE) != 0;
            bool on_cursor = show_cursor && row == cur_r && col == cur_c;

            SDL_Color fg = inv ? resolve_color(cell->background, false, false)
                               : resolve_color(cell->foreground, true, bold);
            if (on_cursor) {
                fg = kCursorFg;
            }

            float x = pad_x + (float)col * cell_w;
            float box_w = cell_w * (float)w;

            if (cell->codepoint != 0 && cell->codepoint != ' ') {
                const TermGlyphEntry *g = font_get_glyph(font, cell->codepoint,
                                                         cell->combining, bold, w);
                if (g && !g->empty && g->texture) {
                    float draw_w = (float)g->tex_w;
                    float draw_h = (float)g->tex_h;
                    /* Uniformly fit oversized fallback glyphs (e.g. CJK/symbols) into cell box */
                    if (draw_w > box_w || draw_h > cell_h) {
                        float sx = box_w / draw_w;
                        float sy = cell_h / draw_h;
                        float s = sx < sy ? sx : sy;
                        draw_w *= s;
                        draw_h *= s;
                    }
                    float gx = x + (box_w - draw_w) * 0.5f;
                    if (w == 1 && (float)g->tex_w <= box_w) {
                        gx = x;
                    }
                    float gy = y + (cell_h - draw_h) * 0.5f;
                    SDL_FRect dst = { gx, gy, draw_w, draw_h };
                    SDL_SetTextureColorMod(g->texture, fg.r, fg.g, fg.b);
                    SDL_RenderTexture(r, g->texture, NULL, &dst);
                }
            }

            if (ul) {
                SDL_FRect urect = { x, y + cell_h - underline_h - 1.0f, box_w, underline_h };
                SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                SDL_RenderFillRect(r, &urect);
            }
        }
    }

    /* Subtle scrollback indicator bar when viewing history */
    if (sb_count > 0 && scrollback_offset > 0) {
        float track_h = (float)win->px_h;
        float total_lines = (float)(sb_count + scr->rows);
        float thumb_h = track_h * ((float)scr->rows / total_lines);
        float min_thumb = 20.0f * win->display_scale;
        if (thumb_h < min_thumb) {
            thumb_h = min_thumb;
        }
        float frac = (float)(sb_count - scrollback_offset) / (float)sb_count;
        float thumb_y = frac * (track_h - thumb_h);
        float thumb_w = 4.0f * win->display_scale;
        if (thumb_w < 3.0f) {
            thumb_w = 3.0f;
        }
        SDL_FRect bar = { (float)win->px_w - thumb_w - 2.0f, thumb_y, thumb_w, thumb_h };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, kScrollbarFg.r, kScrollbarFg.g, kScrollbarFg.b, kScrollbarFg.a);
        SDL_RenderFillRect(r, &bar);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }

    SDL_RenderPresent(r);
    terminal_clear_dirty(term);

    rs->last_generation = terminal_generation(term);
    rs->last_scrollback_offset = scrollback_offset;
    rs->last_has_selection = has_sel;
    rs->last_sel_r0 = sr0;
    rs->last_sel_c0 = sc0;
    rs->last_sel_r1 = sr1;
    rs->last_sel_c1 = sc1;
    rs->last_px_w = win->px_w;
    rs->last_px_h = win->px_h;
    rs->last_scale = win->display_scale;
    rs->force_redraw = false;
}
