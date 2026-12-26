#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_Color resolve_color(const TerminalAppConfig *cfg, uint32_t encoded, bool is_fg, bool bold)
{
    SDL_Color def_fg = term_cfg_color(cfg->fg, 0xFF);
    SDL_Color def_bg = term_cfg_color(cfg->bg, 0xFF);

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
            return term_cfg_color(cfg->palette[idx], 0xFF);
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
    return is_fg ? def_fg : def_bg;
}

static SDL_Color dim_color(SDL_Color fg, SDL_Color bg)
{
    /* Blend 40% toward background so dim reads cleanly on both dark & light themes. */
    SDL_Color out = {
        (uint8_t)((fg.r * 155u + bg.r * 100u) / 255u),
        (uint8_t)((fg.g * 155u + bg.g * 100u) / 255u),
        (uint8_t)((fg.b * 155u + bg.b * 100u) / 255u),
        fg.a
    };
    return out;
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

static bool cursor_style_blinks(TermCursorStyle st, const TerminalAppConfig *cfg)
{
    if (cfg && cfg->cursor_blink) {
        return true;
    }
    return st == TERM_CURSOR_BLOCK_BLINK ||
           st == TERM_CURSOR_UNDERLINE_BLINK ||
           st == TERM_CURSOR_BAR_BLINK;
}

static int effective_cursor_shape(TermCursorStyle st, const TerminalAppConfig *cfg)
{
    /* Returns TERM_CFG_CURSOR_BLOCK / UNDERLINE / BAR */
    switch (st) {
    case TERM_CURSOR_UNDERLINE_BLINK:
    case TERM_CURSOR_UNDERLINE:
        return TERM_CFG_CURSOR_UNDERLINE;
    case TERM_CURSOR_BAR_BLINK:
    case TERM_CURSOR_BAR:
        return TERM_CFG_CURSOR_BAR;
    case TERM_CURSOR_BLOCK_BLINK:
    case TERM_CURSOR_BLOCK:
    default:
        return cfg ? cfg->cursor_style : TERM_CFG_CURSOR_BLOCK;
    }
}

static size_t utf8_copy_prefix(char *dst, size_t dst_cap, const char *src, size_t max_bytes)
{
    if (!dst || dst_cap == 0) {
        return 0;
    }
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    size_t limit = dst_cap - 1;
    if (max_bytes < limit) {
        limit = max_bytes;
    }
    size_t len = 0;
    while (src[len] != '\0' && len < limit) {
        unsigned char b = (unsigned char)src[len];
        size_t seq = 1;
        if ((b & 0xE0u) == 0xC0u) {
            seq = 2;
        } else if ((b & 0xF0u) == 0xE0u) {
            seq = 3;
        } else if ((b & 0xF8u) == 0xF0u) {
            seq = 4;
        }
        if (len + seq > limit) {
            break;
        }
        /* Ensure continuation bytes are present before copying sequence */
        bool ok = true;
        for (size_t k = 1; k < seq; k++) {
            if (((unsigned char)src[len + k] & 0xC0u) != 0x80u) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            break;
        }
        memcpy(dst + len, src + len, seq);
        len += seq;
    }
    dst[len] = '\0';
    return len;
}

static bool utf8_has_arabic_rtl(const char *s, size_t len)
{
    for (size_t i = 0; i + 1 < len; i++) {
        uint8_t b0 = (uint8_t)s[i];
        uint8_t b1 = (uint8_t)s[i + 1];
        /* U+0590..U+06FF => D6 90 .. DB BF */
        if (b0 >= 0xD6u && b0 <= 0xDBu && (b1 & 0xC0u) == 0x80u) {
            return true;
        }
        /* U+FB50..U+FEFF presentation forms */
        if (b0 == 0xEFu && i + 2 < len && (b1 >= 0xADu && b1 <= 0xBBu)) {
            return true;
        }
    }
    return false;
}

void renderer_init(TermRenderState *rs)
{
    memset(rs, 0, sizeof(*rs));
    rs->force_redraw = true;
    rs->blink_visible = true;
    bidi_layout_init(&rs->bidi_scratch);
}

void renderer_destroy(TermRenderState *rs)
{
    if (!rs) {
        return;
    }
    bidi_layout_free(&rs->bidi_scratch);
    free(rs->run_utf8_buf);
    rs->run_utf8_buf = NULL;
    rs->run_utf8_cap = 0;
}

void renderer_invalidate(TermRenderState *rs)
{
    if (rs) {
        rs->force_redraw = true;
    }
}

bool renderer_any_cursor_blink(TermWorkspace *ws, const TerminalAppConfig *cfg)
{
    TermPane *active = workspace_active_pane(ws);
    if (!active || !active->term || active->scrollback_offset != 0) {
        return false;
    }
    const TerminalScreen *scr = terminal_screen(active->term);
    if (!scr || !scr->cursor_visible) {
        return false;
    }
    return cursor_style_blinks(scr->cursor_style, cfg);
}

static void collect_active_tab_panes(const TermLayoutNode *node,
                                     TermPane **out,
                                     size_t max_count,
                                     size_t *count)
{
    if (!node || *count >= max_count) {
        return;
    }
    if (node->is_leaf) {
        if (node->pane) {
            out[(*count)++] = node->pane;
        }
        return;
    }
    collect_active_tab_panes(node->a, out, max_count, count);
    collect_active_tab_panes(node->b, out, max_count, count);
}

int renderer_next_timeout_ms(const TermRenderState *rs,
                             TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             Uint64 now_ms)
{
    int best = -1;

    if (renderer_any_cursor_blink(ws, cfg)) {
        Uint64 elapsed = (now_ms >= rs->last_blink_toggle_ms)
                             ? (now_ms - rs->last_blink_toggle_ms)
                             : 0;
        int rem = (elapsed < TERM_CURSOR_BLINK_MS)
                      ? (int)(TERM_CURSOR_BLINK_MS - elapsed)
                      : 0;
        best = rem;
    }

    const TermTab *tab = workspace_active_tab_const(ws);
    if (tab && tab->root) {
        TermPane *panes[TERM_MAX_TOTAL_PANES];
        size_t count = 0;
        collect_active_tab_panes(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);
        for (size_t i = 0; i < count; i++) {
            if (panes[i]->dirty && panes[i]->sync_holding) {
                Uint64 elapsed = (now_ms >= panes[i]->sync_start_ms)
                                     ? (now_ms - panes[i]->sync_start_ms)
                                     : 0;
                int rem = (elapsed < TERM_SYNC_TIMEOUT_MS)
                              ? (int)(TERM_SYNC_TIMEOUT_MS - elapsed)
                              : 0;
                if (best < 0 || rem < best) {
                    best = rem;
                }
            }
        }
    }

    return best;
}

void renderer_update_blink(TermRenderState *rs,
                           TermWorkspace *ws,
                           const TerminalAppConfig *cfg,
                           Uint64 now_ms)
{
    if (!renderer_any_cursor_blink(ws, cfg)) {
        if (!rs->blink_visible) {
            rs->blink_visible = true;
            rs->force_redraw = true;
        }
        rs->last_blink_toggle_ms = now_ms;
        return;
    }
    if (rs->last_blink_toggle_ms == 0) {
        rs->last_blink_toggle_ms = now_ms;
        return;
    }
    if (now_ms - rs->last_blink_toggle_ms >= TERM_CURSOR_BLINK_MS) {
        rs->blink_visible = !rs->blink_visible;
        rs->last_blink_toggle_ms = now_ms;
        rs->force_redraw = true;
    }
}

static bool pane_sync_blocked(TermPane *pane, Uint64 now_ms)
{
    if (!pane || !pane->term) {
        return false;
    }
    if (!terminal_sync_output(pane->term)) {
        pane->sync_holding = false;
        return false;
    }
    if (!pane->sync_holding) {
        pane->sync_holding = true;
        pane->sync_start_ms = now_ms;
        return true;
    }
    if (now_ms - pane->sync_start_ms >= TERM_SYNC_TIMEOUT_MS) {
        /* Safety ceiling: never freeze display indefinitely if an app fails to send ESU. */
        return false;
    }
    return true;
}

bool renderer_needs_draw(const TermRenderState *rs,
                         TermWorkspace *ws,
                         const TermWindow *win,
                         const TerminalAppConfig *cfg,
                         Uint64 now_ms)
{
    (void)cfg;
    if (!rs || !ws || !win) {
        return false;
    }
    if (rs->force_redraw) {
        return true;
    }
    if (rs->last_px_w != win->px_w || rs->last_px_h != win->px_h ||
        fabsf(rs->last_scale - win->display_scale) >= 0.01f) {
        return true;
    }

    const TermTab *tab = workspace_active_tab_const(ws);
    if (!tab) {
        return false;
    }
    uint64_t active_id = tab->active_pane ? tab->active_pane->id : 0;
    if (rs->last_tab_count != ws->tab_count ||
        rs->last_active_tab != ws->active_tab ||
        rs->last_active_pane_id != active_id ||
        rs->last_pane_count != tab->pane_count) {
        return true;
    }

    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = 0;
    collect_active_tab_panes(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);
    for (size_t i = 0; i < count; i++) {
        TermPane *p = panes[i];
        if (p->px_rect.w <= 0 || p->px_rect.h <= 0) {
            continue;
        }
        if (p->dirty) {
            if (!pane_sync_blocked(p, now_ms)) {
                return true;
            }
        }
    }
    return false;
}

static bool ensure_run_buf(TermRenderState *rs, size_t needed)
{
    if (needed <= rs->run_utf8_cap) {
        return true;
    }
    size_t cap = rs->run_utf8_cap ? rs->run_utf8_cap : 256u;
    while (cap < needed) {
        cap *= 2u;
    }
    char *nb = realloc(rs->run_utf8_buf, cap);
    if (!nb) {
        return false;
    }
    rs->run_utf8_buf = nb;
    rs->run_utf8_cap = cap;
    return true;
}

static void draw_pane(TermRenderState *rs,
                      SDL_Renderer *r,
                      TermFont *font,
                      const TerminalAppConfig *cfg,
                      TermPane *pane,
                      bool is_active,
                      bool is_split,
                      float scale)
{
    const TerminalScreen *scr = terminal_screen(pane->term);
    if (!scr) {
        return;
    }

    SDL_Color def_bg = term_cfg_color(cfg->bg, 0xFF);
    SDL_Color sel_bg = term_cfg_color(cfg->selection, 0xFF);
    SDL_Color cur_bg = term_cfg_color(cfg->cursor, 0xFF);
    SDL_Color cur_fg = def_bg;

    int sb_count = terminal_scrollback_count(pane->term);
    int sb_off = pane->scrollback_offset;
    if (sb_off < 0) {
        sb_off = 0;
    }
    if (sb_off > sb_count) {
        sb_off = sb_count;
    }

    bool has_sel = pane->sel.has_selection;
    int sr0 = 0, sc0 = 0, sr1 = 0, sc1 = 0;
    if (has_sel) {
        ordered_selection(&pane->sel, &sr0, &sc0, &sr1, &sc1);
    }

    SDL_Rect rect = pane->px_rect;
    int pad_x = (int)lroundf((float)cfg->padding_x * scale);
    int pad_y = (int)lroundf((float)cfg->padding_y * scale);
    float origin_x = (float)(rect.x + pad_x);
    float origin_y = (float)(rect.y + pad_y);
    float cell_w = (float)font->cell_w;
    float cell_h = (float)font->cell_h;
    float line_h = roundf(scale);
    if (line_h < 1.0f) {
        line_h = 1.0f;
    }

    /* Clip all drawing strictly inside this pane rectangle */
    (void)SDL_SetRenderClipRect(r, &rect);

    /* Pane background */
    SDL_FRect pane_frect = { (float)rect.x, (float)rect.y, (float)rect.w, (float)rect.h };
    SDL_SetRenderDrawColor(r, def_bg.r, def_bg.g, def_bg.b, def_bg.a);
    SDL_RenderFillRect(r, &pane_frect);

    bool show_cursor = (sb_off == 0) && scr->cursor_visible && is_active;
    bool cur_blink = cursor_style_blinks(scr->cursor_style, cfg);
    if (cur_blink && !rs->blink_visible) {
        show_cursor = false;
    }
    int cur_shape = effective_cursor_shape(scr->cursor_style, cfg);
    int cur_r = scr->cursor_row;
    int cur_c = scr->cursor_col;

    for (int row = 0; row < scr->rows; row++) {
        const TerminalLine *line = terminal_get_line(pane->term, sb_off, row);
        if (!line || !line->cells) {
            continue;
        }
        int abs_row = (sb_count - sb_off) + row;
        float y = origin_y + (float)row * cell_h;

        bool has_bidi = false;
        if (cfg->bidi_enabled && bidi_analyze_line(line->cells, scr->columns, true, &rs->bidi_scratch)) {
            has_bidi = rs->bidi_scratch.has_bidi;
        }

        int cur_vis_col = cur_c;
        bool cursor_on_shaped = false;
        if (has_bidi && row == cur_r && cur_c >= 0 && cur_c < scr->columns) {
            cur_vis_col = bidi_logical_to_visual(&rs->bidi_scratch, cur_c);
            for (int ri = 0; ri < rs->bidi_scratch.run_count; ri++) {
                const BidiRun *run = &rs->bidi_scratch.runs[ri];
                if (run->needs_shaping &&
                    cur_vis_col >= run->vis_start &&
                    cur_vis_col < run->vis_start + run->vis_len) {
                    cursor_on_shaped = true;
                    break;
                }
            }
        }

        /* Pass 1: cell backgrounds (coalesced across visual columns) */
        int bg_run_start = -1;
        SDL_Color bg_run_color = def_bg;

        for (int vis = 0; vis < scr->columns; vis++) {
            int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
            const TerminalCell *cell = &line->cells[log];
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            SDL_Color bg = inv ? resolve_color(cfg, cell->foreground, true, bold)
                               : resolve_color(cfg, cell->background, false, false);

            if (cell_selected(has_sel, sr0, sc0, sr1, sc1, abs_row, log)) {
                bg = sel_bg;
            }
            if (show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                !cursor_on_shaped && row == cur_r && vis == cur_vis_col) {
                bg = cur_bg;
            }

            bool is_default = colors_equal(bg, def_bg);
            if (bg_run_start >= 0 && (is_default || !colors_equal(bg, bg_run_color))) {
                SDL_FRect f = {
                    origin_x + (float)bg_run_start * cell_w,
                    y,
                    (float)(vis - bg_run_start) * cell_w,
                    cell_h
                };
                SDL_SetRenderDrawColor(r, bg_run_color.r, bg_run_color.g, bg_run_color.b, bg_run_color.a);
                SDL_RenderFillRect(r, &f);
                bg_run_start = -1;
            }
            if (!is_default && bg_run_start < 0) {
                bg_run_start = vis;
                bg_run_color = bg;
            }
        }
        if (bg_run_start >= 0) {
            SDL_FRect f = {
                origin_x + (float)bg_run_start * cell_w,
                y,
                (float)(scr->columns - bg_run_start) * cell_w,
                cell_h
            };
            SDL_SetRenderDrawColor(r, bg_run_color.r, bg_run_color.g, bg_run_color.b, bg_run_color.a);
            SDL_RenderFillRect(r, &f);
        }

        /* Pass 2: glyphs (fast cell cache for LTR/non-shaping; shaped-run cache for RTL/Arabic) */
        if (has_bidi) {
            for (int ri = 0; ri < rs->bidi_scratch.run_count; ri++) {
                const BidiRun *run = &rs->bidi_scratch.runs[ri];
                if (run->vis_len <= 0) {
                    continue;
                }

                bool bold = (run->attributes & TERM_ATTR_BOLD) != 0;
                bool italic = (run->attributes & TERM_ATTR_ITALIC) != 0;
                bool dim = (run->attributes & TERM_ATTR_DIM) != 0;
                bool inv = (run->attributes & TERM_ATTR_INVERSE) != 0;
                bool ul = (run->attributes & TERM_ATTR_UNDERLINE) != 0;
                bool strike = (run->attributes & TERM_ATTR_STRIKETHROUGH) != 0;
                bool hidden = (run->attributes & TERM_ATTR_HIDDEN) != 0;

                uint8_t style = (bold ? TERM_FONT_STYLE_BOLD : 0) |
                                (italic ? TERM_FONT_STYLE_ITALIC : 0);

                SDL_Color run_bg = inv ? resolve_color(cfg, run->foreground, true, bold)
                                       : resolve_color(cfg, run->background, false, false);
                SDL_Color fg = inv ? resolve_color(cfg, run->background, false, false)
                                   : resolve_color(cfg, run->foreground, true, bold);
                if (dim) {
                    fg = dim_color(fg, run_bg);
                }

                if (run->needs_shaping) {
                    float rx = origin_x + (float)run->vis_start * cell_w;
                    float box_w = (float)run->vis_len * cell_w;

                    if (!hidden) {
                        size_t need = (size_t)run->vis_len * 16u + 16u;
                        if (ensure_run_buf(rs, need)) {
                            size_t utf8_len = bidi_shape_run_utf8(line->cells,
                                                                  &rs->bidi_scratch,
                                                                  run,
                                                                  rs->run_utf8_buf,
                                                                  rs->run_utf8_cap);
                            if (utf8_len >= rs->run_utf8_cap && ensure_run_buf(rs, utf8_len + 1)) {
                                utf8_len = bidi_shape_run_utf8(line->cells,
                                                               &rs->bidi_scratch,
                                                               run,
                                                               rs->run_utf8_buf,
                                                               rs->run_utf8_cap);
                            }
                            if (utf8_len > 0) {
                                const TermRunEntry *re = font_get_shaped_run(
                                    font, rs->run_utf8_buf, utf8_len, style, run->is_rtl);
                                if (re && !re->empty && re->texture) {
                                    float draw_w = (float)re->tex_w;
                                    float draw_h = (float)re->tex_h;
                                    if (draw_w > box_w || draw_h > cell_h) {
                                        float sx = box_w / draw_w;
                                        float sy = cell_h / draw_h;
                                        float s = sx < sy ? sx : sy;
                                        draw_w *= s;
                                        draw_h *= s;
                                    }
                                    float gx = run->is_rtl ? (rx + box_w - draw_w) : rx;
                                    float gy = y + (cell_h - draw_h) * 0.5f;
                                    SDL_FRect dst = { gx, gy, draw_w, draw_h };
                                    SDL_SetTextureColorMod(re->texture, fg.r, fg.g, fg.b);
                                    SDL_RenderTexture(r, re->texture, NULL, &dst);
                                }
                            }
                        }
                    }

                    if (ul) {
                        SDL_FRect urect = { rx, y + cell_h - line_h - 1.0f, box_w, line_h };
                        SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                        SDL_RenderFillRect(r, &urect);
                    }
                    if (strike) {
                        SDL_FRect srect = { rx, y + cell_h * 0.52f, box_w, line_h };
                        SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                        SDL_RenderFillRect(r, &srect);
                    }
                } else {
                    for (int vis = run->vis_start; vis < run->vis_start + run->vis_len; vis++) {
                        int log = bidi_visual_to_logical(&rs->bidi_scratch, vis);
                        const TerminalCell *cell = &line->cells[log];
                        if (cell->width == 0) {
                            continue;
                        }
                        uint8_t w = (cell->width == 2 && vis + 1 < scr->columns) ? 2u : 1u;
                        float x = origin_x + (float)vis * cell_w;
                        float box_w = cell_w * (float)w;

                        bool on_cursor = show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                                         row == cur_r && vis == cur_vis_col;
                        SDL_Color cfg_fg = on_cursor ? cur_fg : fg;

                        if (!hidden && cell->codepoint != 0 && cell->codepoint != ' ') {
                            const TermGlyphEntry *g = font_get_glyph(
                                font, cell->codepoint, cell->combining, style, w);
                            if (g && !g->empty && g->texture) {
                                float draw_w = (float)g->tex_w;
                                float draw_h = (float)g->tex_h;
                                if (draw_w > box_w || draw_h > cell_h) {
                                    float sx = box_w / draw_w;
                                    float sy = cell_h / draw_h;
                                    float s = sx < sy ? sx : sy;
                                    draw_w *= s;
                                    draw_h *= s;
                                }
                                float gx = (w == 1 && (float)g->tex_w <= box_w)
                                               ? x
                                               : (x + (box_w - draw_w) * 0.5f);
                                float gy = y + (cell_h - draw_h) * 0.5f;
                                SDL_FRect dst = { gx, gy, draw_w, draw_h };
                                SDL_SetTextureColorMod(g->texture, cfg_fg.r, cfg_fg.g, cfg_fg.b);
                                SDL_RenderTexture(r, g->texture, NULL, &dst);
                            }
                        }

                        if (ul) {
                            SDL_FRect urect = { x, y + cell_h - line_h - 1.0f, box_w, line_h };
                            SDL_SetRenderDrawColor(r, cfg_fg.r, cfg_fg.g, cfg_fg.b, 0xFF);
                            SDL_RenderFillRect(r, &urect);
                        }
                        if (strike) {
                            SDL_FRect srect = { x, y + cell_h * 0.52f, box_w, line_h };
                            SDL_SetRenderDrawColor(r, cfg_fg.r, cfg_fg.g, cfg_fg.b, 0xFF);
                            SDL_RenderFillRect(r, &srect);
                        }
                    }
                }
            }
        } else {
            /* Fast path: pure LTR line */
            for (int col = 0; col < scr->columns; col++) {
                const TerminalCell *cell = &line->cells[col];
                if (cell->width == 0) {
                    continue;
                }
                uint8_t w = (cell->width == 2 && col + 1 < scr->columns) ? 2u : 1u;
                bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
                bool italic = (cell->attributes & TERM_ATTR_ITALIC) != 0;
                bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
                bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
                bool ul = (cell->attributes & TERM_ATTR_UNDERLINE) != 0;
                bool strike = (cell->attributes & TERM_ATTR_STRIKETHROUGH) != 0;
                bool hidden = (cell->attributes & TERM_ATTR_HIDDEN) != 0;
                bool on_cursor = show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                                 row == cur_r && col == cur_c;

                SDL_Color cell_bg = inv ? resolve_color(cfg, cell->foreground, true, bold)
                                        : resolve_color(cfg, cell->background, false, false);
                SDL_Color fg = inv ? resolve_color(cfg, cell->background, false, false)
                                   : resolve_color(cfg, cell->foreground, true, bold);
                if (dim) {
                    fg = dim_color(fg, cell_bg);
                }
                if (on_cursor) {
                    fg = cur_fg;
                }

                float x = origin_x + (float)col * cell_w;
                float box_w = cell_w * (float)w;

                if (!hidden && cell->codepoint != 0 && cell->codepoint != ' ') {
                    uint8_t style = (bold ? TERM_FONT_STYLE_BOLD : 0) |
                                    (italic ? TERM_FONT_STYLE_ITALIC : 0);
                    const TermGlyphEntry *g = font_get_glyph(
                        font, cell->codepoint, cell->combining, style, w);
                    if (g && !g->empty && g->texture) {
                        float draw_w = (float)g->tex_w;
                        float draw_h = (float)g->tex_h;
                        if (draw_w > box_w || draw_h > cell_h) {
                            float sx = box_w / draw_w;
                            float sy = cell_h / draw_h;
                            float s = sx < sy ? sx : sy;
                            draw_w *= s;
                            draw_h *= s;
                        }
                        float gx = (w == 1 && (float)g->tex_w <= box_w)
                                       ? x
                                       : (x + (box_w - draw_w) * 0.5f);
                        float gy = y + (cell_h - draw_h) * 0.5f;
                        SDL_FRect dst = { gx, gy, draw_w, draw_h };
                        SDL_SetTextureColorMod(g->texture, fg.r, fg.g, fg.b);
                        SDL_RenderTexture(r, g->texture, NULL, &dst);
                    }
                }

                if (ul) {
                    SDL_FRect urect = { x, y + cell_h - line_h - 1.0f, box_w, line_h };
                    SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                    SDL_RenderFillRect(r, &urect);
                }
                if (strike) {
                    SDL_FRect srect = { x, y + cell_h * 0.52f, box_w, line_h };
                    SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                    SDL_RenderFillRect(r, &srect);
                }
            }
        }

        /* Draw underline / bar cursor overlay, or translucent block outline on shaped RTL runs */
        if (show_cursor && row == cur_r) {
            float cx = origin_x + (float)cur_vis_col * cell_w;
            if (cur_shape == TERM_CFG_CURSOR_BLOCK && cursor_on_shaped) {
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0x55);
                SDL_FRect cr = { cx, y, cell_w, cell_h };
                SDL_RenderFillRect(r, &cr);
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0xE0);
                float bw = roundf(scale);
                if (bw < 1.0f) {
                    bw = 1.0f;
                }
                SDL_FRect top = { cx, y, cell_w, bw };
                SDL_FRect bot = { cx, y + cell_h - bw, cell_w, bw };
                SDL_FRect lft = { cx, y, bw, cell_h };
                SDL_FRect rgt = { cx + cell_w - bw, y, bw, cell_h };
                SDL_RenderFillRect(r, &top);
                SDL_RenderFillRect(r, &bot);
                SDL_RenderFillRect(r, &lft);
                SDL_RenderFillRect(r, &rgt);
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
            } else if (cur_shape == TERM_CFG_CURSOR_UNDERLINE) {
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0xFF);
                float h = roundf(2.0f * scale);
                if (h < 2.0f) {
                    h = 2.0f;
                }
                SDL_FRect cr = { cx, y + cell_h - h, cell_w, h };
                SDL_RenderFillRect(r, &cr);
            } else if (cur_shape == TERM_CFG_CURSOR_BAR) {
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0xFF);
                float w = roundf(2.0f * scale);
                if (w < 2.0f) {
                    w = 2.0f;
                }
                SDL_FRect cr = { cx, y, w, cell_h };
                SDL_RenderFillRect(r, &cr);
            }
        }
    }

    /* Subtle scrollback indicator bar inside pane when viewing history */
    if (sb_count > 0 && sb_off > 0) {
        float track_h = (float)rect.h;
        float total_lines = (float)(sb_count + scr->rows);
        float thumb_h = track_h * ((float)scr->rows / total_lines);
        float min_thumb = 20.0f * scale;
        if (thumb_h < min_thumb) {
            thumb_h = min_thumb;
        }
        float frac = (float)(sb_count - sb_off) / (float)sb_count;
        float thumb_y = (float)rect.y + frac * (track_h - thumb_h);
        float thumb_w = 4.0f * scale;
        if (thumb_w < 3.0f) {
            thumb_w = 3.0f;
        }
        SDL_Color accent = term_cfg_color(cfg->pane_border, 0xC0);
        SDL_FRect bar = { (float)(rect.x + rect.w) - thumb_w - 2.0f, thumb_y, thumb_w, thumb_h };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, accent.r, accent.g, accent.b, accent.a);
        SDL_RenderFillRect(r, &bar);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }

    (void)SDL_SetRenderClipRect(r, NULL);

    /* Subtle border around split panes */
    if (is_split) {
        float bw = roundf(scale);
        if (bw < 1.0f) {
            bw = 1.0f;
        }
        SDL_Color border = term_cfg_color(is_active ? cfg->pane_active_border : cfg->pane_border, 0xFF);
        SDL_SetRenderDrawColor(r, border.r, border.g, border.b, 0xFF);
        SDL_FRect top = { (float)rect.x - bw, (float)rect.y - bw, (float)rect.w + 2.0f * bw, bw };
        SDL_FRect bot = { (float)rect.x - bw, (float)(rect.y + rect.h), (float)rect.w + 2.0f * bw, bw };
        SDL_FRect lft = { (float)rect.x - bw, (float)rect.y, bw, (float)rect.h };
        SDL_FRect rgt = { (float)(rect.x + rect.w), (float)rect.y, bw, (float)rect.h };
        SDL_RenderFillRect(r, &top);
        SDL_RenderFillRect(r, &bot);
        SDL_RenderFillRect(r, &lft);
        SDL_RenderFillRect(r, &rgt);
    }

    terminal_clear_dirty(pane->term);
    pane->dirty = false;
}

static void draw_tab_bar(SDL_Renderer *r,
                         TermFont *font,
                         const TermWorkspace *ws,
                         const TerminalAppConfig *cfg,
                         int px_w,
                         int tab_bar_h,
                         float scale)
{
    if (tab_bar_h <= 0 || ws->tab_count <= 1) {
        return;
    }

    SDL_Color bar_bg = term_cfg_color(cfg->tab_bg, 0xFF);
    SDL_Color act_bg = term_cfg_color(cfg->tab_active_bg, 0xFF);
    SDL_Color accent = term_cfg_color(cfg->accent, 0xFF);
    SDL_Color fg_col = term_cfg_color(cfg->fg, 0xFF);
    SDL_Color sep_col = term_cfg_color(cfg->pane_border, 0xFF);

    SDL_FRect bar = { 0.0f, 0.0f, (float)px_w, (float)tab_bar_h };
    SDL_SetRenderDrawColor(r, bar_bg.r, bar_bg.g, bar_bg.b, 0xFF);
    SDL_RenderFillRect(r, &bar);

    float tab_w = (float)px_w / (float)ws->tab_count;
    float accent_h = roundf(2.0f * scale);
    if (accent_h < 2.0f) {
        accent_h = 2.0f;
    }
    float pad = roundf(8.0f * scale);

    for (int i = 0; i < ws->tab_count; i++) {
        float tx = floorf((float)i * tab_w);
        float tw = floorf((float)(i + 1) * tab_w) - tx;
        bool active = (i == ws->active_tab);

        if (active) {
            SDL_FRect af = { tx, 0.0f, tw, (float)tab_bar_h };
            SDL_SetRenderDrawColor(r, act_bg.r, act_bg.g, act_bg.b, 0xFF);
            SDL_RenderFillRect(r, &af);

            SDL_FRect line = { tx, (float)tab_bar_h - accent_h, tw, accent_h };
            SDL_SetRenderDrawColor(r, accent.r, accent.g, accent.b, 0xFF);
            SDL_RenderFillRect(r, &line);
        }

        if (i > 0) {
            SDL_FRect sep = { tx, 0.0f, 1.0f, (float)tab_bar_h };
            SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, 0xFF);
            SDL_RenderFillRect(r, &sep);
        }

        char fallback[32];
        const char *title = workspace_tab_title(ws, i, fallback, sizeof(fallback));
        char short_title[68];
        utf8_copy_prefix(short_title, sizeof(short_title), title, 64);
        char label[96];
        snprintf(label, sizeof(label), "%d: %s", i + 1, short_title);
        size_t len = strlen(label);
        bool rtl = utf8_has_arabic_rtl(label, len);

        const TermRunEntry *re = font_get_shaped_run(font, label, len, active ? TERM_FONT_STYLE_BOLD : 0, rtl);
        if (re && !re->empty && re->texture) {
            SDL_Rect clip = { (int)(tx + pad), 0, (int)(tw - 2.0f * pad), tab_bar_h };
            if (clip.w > 0) {
                (void)SDL_SetRenderClipRect(r, &clip);
                float draw_w = (float)re->tex_w;
                float draw_h = (float)re->tex_h;
                float max_h = (float)tab_bar_h - 6.0f * scale;
                if (max_h > 4.0f && draw_h > max_h) {
                    float s = max_h / draw_h;
                    draw_w *= s;
                    draw_h *= s;
                }
                float gx = tx + (tw - draw_w) * 0.5f;
                if (gx < tx + pad) {
                    gx = tx + pad;
                }
                float gy = ((float)tab_bar_h - draw_h) * 0.5f;
                SDL_Color tc = active ? fg_col : dim_color(fg_col, bar_bg);
                SDL_FRect dst = { gx, gy, draw_w, draw_h };
                SDL_SetTextureColorMod(re->texture, tc.r, tc.g, tc.b);
                SDL_RenderTexture(r, re->texture, NULL, &dst);
                (void)SDL_SetRenderClipRect(r, NULL);
            }
        }
    }

    /* Bottom hairline separating tab bar from terminal panes */
    SDL_FRect bot = { 0.0f, (float)tab_bar_h - 1.0f, (float)px_w, 1.0f };
    SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, 0xFF);
    SDL_RenderFillRect(r, &bot);
}

static void draw_pane_subtree(TermRenderState *rs,
                              SDL_Renderer *r,
                              TermFont *font,
                              const TerminalAppConfig *cfg,
                              TermLayoutNode *node,
                              const TermPane *active_pane,
                              bool is_split,
                              float scale)
{
    if (!node) {
        return;
    }
    if (node->is_leaf) {
        if (node->pane) {
            draw_pane(rs, r, font, cfg, node->pane,
                      node->pane == active_pane, is_split, scale);
        }
        return;
    }
    draw_pane_subtree(rs, r, font, cfg, node->a, active_pane, is_split, scale);
    draw_pane_subtree(rs, r, font, cfg, node->b, active_pane, is_split, scale);
}

void renderer_draw_workspace(TermRenderState *rs,
                             TermWindow *win,
                             TermFont *font,
                             TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             Uint64 now_ms)
{
    (void)now_ms;
    SDL_Renderer *r = win->renderer;
    if (!r || !ws || !cfg) {
        return;
    }

    SDL_Color bg = term_cfg_color(cfg->bg, 0xFF);
    SDL_Color border_bg = term_cfg_color(cfg->pane_border, 0xFF);
    TermTab *tab = workspace_active_tab(ws);

    /* Clear window background (slightly toned when split so dividers look crisp) */
    SDL_Color clear_col = (tab && tab->pane_count > 1) ? border_bg : bg;
    SDL_SetRenderDrawColor(r, clear_col.r, clear_col.g, clear_col.b, 0xFF);
    SDL_RenderClear(r);

    int tab_bar_h = workspace_tab_bar_height(ws, win->display_scale);
    draw_tab_bar(r, font, ws, cfg, win->px_w, tab_bar_h, win->display_scale);

    if (tab && tab->root) {
        draw_pane_subtree(rs, r, font, cfg, tab->root, tab->active_pane,
                          tab->pane_count > 1, win->display_scale);
    }

    SDL_RenderPresent(r);

    rs->last_px_w = win->px_w;
    rs->last_px_h = win->px_h;
    rs->last_scale = win->display_scale;
    rs->last_tab_count = ws->tab_count;
    rs->last_active_tab = ws->active_tab;
    rs->last_active_pane_id = (tab && tab->active_pane) ? tab->active_pane->id : 0;
    rs->last_pane_count = tab ? tab->pane_count : 0;
    rs->force_redraw = false;
}
