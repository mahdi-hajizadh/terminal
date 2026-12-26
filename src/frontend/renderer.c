#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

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
        if (bold && is_fg && idx < 8 && cfg->bold_is_bright) {
            idx = (uint8_t)(idx + 8);
        }
        if (idx < 16) {
            return term_cfg_color(cfg->palette[idx], 0xFF);
        }
        if (idx < 232) {
            static const uint8_t kCube[6] = { 0, 95, 135, 175, 215, 255 };
            uint8_t n = (uint8_t)(idx - 16);
            SDL_Color c = { kCube[n / 36], kCube[(n / 6) % 6], kCube[n % 6], 0xFF };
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
    if (!has_sel) return false;
    if (abs_row < r0 || abs_row > r1) return false;
    if (abs_row == r0 && col < c0) return false;
    if (abs_row == r1 && col > c1) return false;
    return true;
}

/* Search highlight lookup: 0 = none, 1 = match, 2 = active match */
static int cell_search_hit(const TermSearchState *search, bool is_active_pane, int abs_row, int col)
{
    if (!is_active_pane || !search || !search->active || search->match_count == 0) {
        return 0;
    }
    int best = 0;
    for (size_t i = 0; i < search->match_count; i++) {
        const TerminalSearchMatch *m = &search->matches[i];
        if (m->abs_row == abs_row && col >= m->col && col < m->col + m->len) {
            if ((int)i == search->current_idx) {
                return 2;
            }
            best = 1;
        }
    }
    return best;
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
    if (!dst || dst_cap == 0) return 0;
    if (!src) { dst[0] = '\0'; return 0; }
    size_t limit = dst_cap - 1;
    if (max_bytes < limit) limit = max_bytes;
    size_t len = 0;
    while (src[len] != '\0' && len < limit) {
        unsigned char b = (unsigned char)src[len];
        size_t seq = 1;
        if ((b & 0xE0u) == 0xC0u) seq = 2;
        else if ((b & 0xF0u) == 0xE0u) seq = 3;
        else if ((b & 0xF8u) == 0xF0u) seq = 4;
        if (len + seq > limit) break;
        bool ok = true;
        for (size_t k = 1; k < seq; k++) {
            if (((unsigned char)src[len + k] & 0xC0u) != 0x80u) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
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
        if (b0 >= 0xD6u && b0 <= 0xDBu && (b1 & 0xC0u) == 0x80u) {
            return true;
        }
        if (b0 == 0xEFu && i + 2 < len && (b1 >= 0xADu && b1 <= 0xBBu)) {
            return true;
        }
    }
    return false;
}

/* --------------------------------------------------------------------------
 * Dynamic batch buffers & Kitty Graphics GPU texture cache
 * -------------------------------------------------------------------------- */

static bool ensure_buf(void **ptr, size_t *cap, size_t elem_size, size_t needed)
{
    if (needed <= *cap) return true;
    size_t nc = *cap ? *cap : 256u;
    while (nc < needed) nc *= 2u;
    void *nb = realloc(*ptr, nc * elem_size);
    if (!nb) return false;
    *ptr = nb;
    *cap = nc;
    return true;
}

static bool ensure_run_buf(TermRenderState *rs, size_t needed)
{
    return ensure_buf((void **)&rs->run_utf8_buf, &rs->run_utf8_cap, sizeof(char), needed);
}

static void push_bg_rect(TermRenderState *rs, size_t *count, SDL_FRect rect, SDL_Color color)
{
    size_t idx = *count;
    if (!ensure_buf((void **)&rs->bg_rects, &rs->bg_rects_cap, sizeof(SDL_FRect), idx + 1) ||
        !ensure_buf((void **)&rs->bg_colors, &rs->bg_colors_cap, sizeof(SDL_Color), idx + 1)) {
        return;
    }
    rs->bg_rects[idx] = rect;
    rs->bg_colors[idx] = color;
    *count = idx + 1;
}

static void flush_bg_rects(SDL_Renderer *r, TermRenderState *rs, size_t count)
{
    if (count == 0) return;
    /* Emit contiguous same-color runs in one SDL_RenderFillRects call. */
    size_t i = 0;
    while (i < count) {
        SDL_Color c = rs->bg_colors[i];
        size_t j = i + 1;
        while (j < count && colors_equal(rs->bg_colors[j], c)) {
            j++;
        }
        SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
        (void)SDL_RenderFillRects(r, &rs->bg_rects[i], (int)(j - i));
        i = j;
    }
}

static void push_glyph_quad(TermRenderState *rs,
                          size_t *vcount,
                          size_t *icount,
                          const TermGlyphEntry *g,
                          SDL_FRect dst,
                          SDL_Color fg)
{
    size_t vi = *vcount;
    size_t ii = *icount;
    if (!ensure_buf((void **)&rs->glyph_verts, &rs->glyph_verts_cap, sizeof(SDL_Vertex), vi + 4) ||
        !ensure_buf((void **)&rs->glyph_indices, &rs->glyph_indices_cap, sizeof(int), ii + 6)) {
        return;
    }
    SDL_FColor fc = {
        (float)fg.r / 255.0f,
        (float)fg.g / 255.0f,
        (float)fg.b / 255.0f,
        (float)fg.a / 255.0f
    };
    float x0 = dst.x;
    float y0 = dst.y;
    float x1 = dst.x + dst.w;
    float y1 = dst.y + dst.h;

    rs->glyph_verts[vi + 0] = (SDL_Vertex){ { x0, y0 }, fc, { g->u0, g->v0 } };
    rs->glyph_verts[vi + 1] = (SDL_Vertex){ { x1, y0 }, fc, { g->u1, g->v0 } };
    rs->glyph_verts[vi + 2] = (SDL_Vertex){ { x1, y1 }, fc, { g->u1, g->v1 } };
    rs->glyph_verts[vi + 3] = (SDL_Vertex){ { x0, y1 }, fc, { g->u0, g->v1 } };

    rs->glyph_indices[ii + 0] = (int)vi + 0;
    rs->glyph_indices[ii + 1] = (int)vi + 1;
    rs->glyph_indices[ii + 2] = (int)vi + 2;
    rs->glyph_indices[ii + 3] = (int)vi + 0;
    rs->glyph_indices[ii + 4] = (int)vi + 2;
    rs->glyph_indices[ii + 5] = (int)vi + 3;

    *vcount = vi + 4;
    *icount = ii + 6;
}

void renderer_evict_pane_gfx(TermRenderState *rs, uint64_t pane_id)
{
    if (!rs || !rs->gfx_cache) return;
    size_t w = 0;
    for (size_t i = 0; i < rs->gfx_cache_count; i++) {
        if (rs->gfx_cache[i].pane_id == pane_id) {
            if (rs->gfx_cache[i].texture) {
                SDL_DestroyTexture(rs->gfx_cache[i].texture);
            }
        } else {
            rs->gfx_cache[w++] = rs->gfx_cache[i];
        }
    }
    rs->gfx_cache_count = w;
}

static SDL_Texture *get_or_upload_gfx_tex(TermRenderState *rs,
                                          SDL_Renderer *r,
                                          uint64_t pane_id,
                                          const TerminalGfxImage *img)
{
    if (!img || !img->rgba || img->width == 0 || img->height == 0) {
        return NULL;
    }

    for (size_t i = 0; i < rs->gfx_cache_count; i++) {
        TermGfxTexEntry *e = &rs->gfx_cache[i];
        if (e->pane_id == pane_id && e->image_id == img->id) {
            if (e->upload_gen == img->upload_gen && e->texture) {
                e->last_frame = rs->frame_seq;
                return e->texture;
            }
            /* Stale generation: destroy and re-upload */
            if (e->texture) {
                SDL_DestroyTexture(e->texture);
                e->texture = NULL;
            }
            SDL_Texture *nt = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32,
                                                SDL_TEXTUREACCESS_STATIC,
                                                (int)img->width, (int)img->height);
            if (!nt) return NULL;
            SDL_SetTextureBlendMode(nt, SDL_BLENDMODE_BLEND);
            (void)SDL_UpdateTexture(nt, NULL, img->rgba, (int)(img->width * 4u));
            e->texture = nt;
            e->upload_gen = img->upload_gen;
            e->tex_w = img->width;
            e->tex_h = img->height;
            e->last_frame = rs->frame_seq;
            return nt;
        }
    }

    /* Evict oldest entry if cache full */
    if (rs->gfx_cache_count >= TERM_GFX_CACHE_CAP) {
        size_t victim = 0;
        for (size_t i = 1; i < rs->gfx_cache_count; i++) {
            if (rs->gfx_cache[i].last_frame < rs->gfx_cache[victim].last_frame) {
                victim = i;
            }
        }
        if (rs->gfx_cache[victim].texture) {
            SDL_DestroyTexture(rs->gfx_cache[victim].texture);
        }
        rs->gfx_cache[victim] = rs->gfx_cache[--rs->gfx_cache_count];
    }

    if (!ensure_buf((void **)&rs->gfx_cache, &rs->gfx_cache_cap,
                    sizeof(TermGfxTexEntry), rs->gfx_cache_count + 1)) {
        return NULL;
    }

    SDL_Texture *nt = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_STATIC,
                                        (int)img->width, (int)img->height);
    if (!nt) return NULL;
    SDL_SetTextureBlendMode(nt, SDL_BLENDMODE_BLEND);
    (void)SDL_UpdateTexture(nt, NULL, img->rgba, (int)(img->width * 4u));

    TermGfxTexEntry *e = &rs->gfx_cache[rs->gfx_cache_count++];
    e->pane_id = pane_id;
    e->image_id = img->id;
    e->upload_gen = img->upload_gen;
    e->last_frame = rs->frame_seq;
    e->texture = nt;
    e->tex_w = img->width;
    e->tex_h = img->height;
    return nt;
}

static void draw_gfx_layer(TermRenderState *rs,
                           SDL_Renderer *r,
                           const TermPane *pane,
                           int sb_count,
                           int sb_off,
                           float origin_x,
                           float origin_y,
                           float cell_w,
                           float cell_h,
                           bool foreground_layer)
{
    const TerminalGraphics *gfx = terminal_graphics(pane->term);
    if (!gfx) return;
    size_t count = gfx_placement_count(gfx);
    if (count == 0) return;

    int top_abs = sb_count - sb_off;
    const TerminalScreen *scr = terminal_screen(pane->term);
    if (!scr) return;

    for (size_t i = 0; i < count; i++) {
        const TerminalGfxPlacement *pl = gfx_placement_at(gfx, i);
        if (!pl) continue;
        bool is_fg = (pl->z_index >= 0);
        if (is_fg != foreground_layer) continue;

        int view_row = pl->abs_row - top_abs;
        if (view_row + pl->rows <= 0 || view_row >= scr->rows) continue;

        const TerminalGfxImage *img = gfx_find_image(gfx, pl->image_id);
        if (!img) continue;
        SDL_Texture *tex = get_or_upload_gfx_tex(rs, r, pane->id, img);
        if (!tex) continue;

        SDL_FRect dst = {
            origin_x + (float)pl->col * cell_w,
            origin_y + (float)view_row * cell_h,
            (float)(pl->cols > 0 ? pl->cols : 1) * cell_w,
            (float)(pl->rows > 0 ? pl->rows : 1) * cell_h
        };
        (void)SDL_RenderTexture(r, tex, NULL, &dst);
    }
}

/* --------------------------------------------------------------------------
 * Underlines (single, double, curly undercurl, dotted, dashed)
 * -------------------------------------------------------------------------- */

static void draw_underline_style(TermRenderState *rs,
                                 SDL_Renderer *r,
                                 uint8_t style,
                                 float x,
                                 float y,
                                 float box_w,
                                 float cell_h,
                                 float line_h,
                                 float scale,
                                 SDL_Color col)
{
    if (style == TERM_ULINE_NONE || box_w <= 0.0f) return;
    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);

    switch (style) {
    case TERM_ULINE_SINGLE: {
        SDL_FRect u = { x, y + cell_h - line_h - 1.0f, box_w, line_h };
        SDL_RenderFillRect(r, &u);
        break;
    }
    case TERM_ULINE_DOUBLE: {
        float gap = roundf(2.0f * scale);
        if (gap < 2.0f) gap = 2.0f;
        SDL_FRect u1 = { x, y + cell_h - line_h, box_w, line_h };
        SDL_FRect u2 = { x, y + cell_h - line_h - gap, box_w, line_h };
        SDL_RenderFillRect(r, &u1);
        SDL_RenderFillRect(r, &u2);
        break;
    }
    case TERM_ULINE_CURLY: {
        float amp = 1.8f * scale;
        if (amp < 1.5f) amp = 1.5f;
        if (amp > 4.0f) amp = 4.0f;
        float base_y = y + cell_h - amp - 1.0f;
        float step = 2.0f;
        size_t n = (size_t)ceilf(box_w / step) + 2;
        if (n < 2) n = 2;
        if (!ensure_buf((void **)&rs->curl_pts, &rs->curl_pts_cap, sizeof(SDL_FPoint), n)) {
            break;
        }
        float period = 8.0f * scale;
        if (period < 6.0f) period = 6.0f;
        size_t count = 0;
        for (float px = 0.0f; px < box_w && count + 1 < n; px += step) {
            float wx = x + px;
            float wy = base_y + sinf((wx * 2.0f * (float)M_PI) / period) * amp;
            rs->curl_pts[count++] = (SDL_FPoint){ wx, wy };
        }
        float wx_end = x + box_w;
        float wy_end = base_y + sinf((wx_end * 2.0f * (float)M_PI) / period) * amp;
        rs->curl_pts[count++] = (SDL_FPoint){ wx_end, wy_end };
        (void)SDL_RenderLines(r, rs->curl_pts, (int)count);
        break;
    }
    case TERM_ULINE_DOTTED: {
        float uy = y + cell_h - line_h - 1.0f;
        float dot = line_h;
        float step = dot * 2.0f;
        for (float px = 0.0f; px < box_w; px += step) {
            float w = (px + dot <= box_w) ? dot : (box_w - px);
            SDL_FRect u = { x + px, uy, w, line_h };
            SDL_RenderFillRect(r, &u);
        }
        break;
    }
    case TERM_ULINE_DASHED: {
        float uy = y + cell_h - line_h - 1.0f;
        float dash = line_h * 3.0f;
        if (dash < 3.0f) dash = 3.0f;
        float gap = line_h * 2.0f;
        if (gap < 2.0f) gap = 2.0f;
        float step = dash + gap;
        for (float px = 0.0f; px < box_w; px += step) {
            float w = (px + dash <= box_w) ? dash : (box_w - px);
            SDL_FRect u = { x + px, uy, w, line_h };
            SDL_RenderFillRect(r, &u);
        }
        break;
    }
    default:
        break;
    }
}

/* --------------------------------------------------------------------------
 * Renderer lifecycle & scheduling
 * -------------------------------------------------------------------------- */

void renderer_init(TermRenderState *rs)
{
    memset(rs, 0, sizeof(*rs));
    rs->force_redraw = true;
    rs->blink_visible = true;
    bidi_layout_init(&rs->bidi_scratch);
}

void renderer_destroy(TermRenderState *rs)
{
    if (!rs) return;
    bidi_layout_free(&rs->bidi_scratch);
    free(rs->run_utf8_buf);
    free(rs->glyph_verts);
    free(rs->glyph_indices);
    free(rs->bg_rects);
    free(rs->bg_colors);
    free(rs->curl_pts);
    for (size_t i = 0; i < rs->gfx_cache_count; i++) {
        if (rs->gfx_cache[i].texture) {
            SDL_DestroyTexture(rs->gfx_cache[i].texture);
        }
    }
    free(rs->gfx_cache);
    memset(rs, 0, sizeof(*rs));
}

void renderer_invalidate(TermRenderState *rs)
{
    if (rs) rs->force_redraw = true;
}

bool renderer_any_cursor_blink(TermWorkspace *ws, const TerminalAppConfig *cfg)
{
    TermPane *active = workspace_active_pane(ws);
    if (!active || !active->term || active->scrollback_offset != 0) return false;
    const TerminalScreen *scr = terminal_screen(active->term);
    if (!scr || !scr->cursor_visible) return false;
    return cursor_style_blinks(scr->cursor_style, cfg);
}

static void collect_active_tab_panes(const TermLayoutNode *node,
                                     TermPane **out,
                                     size_t max_count,
                                     size_t *count)
{
    if (!node || *count >= max_count) return;
    if (node->is_leaf) {
        if (node->pane) out[(*count)++] = node->pane;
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
        Uint64 elapsed = (now_ms >= rs->last_blink_toggle_ms) ? (now_ms - rs->last_blink_toggle_ms) : 0;
        best = (elapsed < TERM_CURSOR_BLINK_MS) ? (int)(TERM_CURSOR_BLINK_MS - elapsed) : 0;
    }
    const TermTab *tab = workspace_active_tab_const(ws);
    if (tab && tab->root) {
        TermPane *panes[TERM_MAX_TOTAL_PANES];
        size_t count = 0;
        collect_active_tab_panes(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);
        for (size_t i = 0; i < count; i++) {
            if (panes[i]->dirty && panes[i]->sync_holding) {
                Uint64 elapsed = (now_ms >= panes[i]->sync_start_ms) ? (now_ms - panes[i]->sync_start_ms) : 0;
                int rem = (elapsed < TERM_SYNC_TIMEOUT_MS) ? (int)(TERM_SYNC_TIMEOUT_MS - elapsed) : 0;
                if (best < 0 || rem < best) best = rem;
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
    if (!pane || !pane->term) return false;
    if (!terminal_sync_output(pane->term)) {
        pane->sync_holding = false;
        return false;
    }
    if (!pane->sync_holding) {
        pane->sync_holding = true;
        pane->sync_start_ms = now_ms;
        return true;
    }
    return (now_ms - pane->sync_start_ms) < TERM_SYNC_TIMEOUT_MS;
}

bool renderer_needs_draw(const TermRenderState *rs,
                         TermWorkspace *ws,
                         const TermWindow *win,
                         const TerminalAppConfig *cfg,
                         Uint64 now_ms)
{
    (void)cfg;
    if (!rs || !ws || !win) return false;
    if (rs->force_redraw) return true;
    if (rs->last_px_w != win->px_w || rs->last_px_h != win->px_h ||
        fabsf(rs->last_scale - win->display_scale) >= 0.01f) {
        return true;
    }
    const TermTab *tab = workspace_active_tab_const(ws);
    if (!tab) return false;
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
        if (p->px_rect.w <= 0 || p->px_rect.h <= 0) continue;
        const TerminalGraphics *gfx = terminal_graphics(p->term);
        if (gfx && gfx_generation(gfx) != p->last_gfx_gen) {
            p->dirty = true;
        }
        if (p->dirty && !pane_sync_blocked(p, now_ms)) {
            return true;
        }
    }
    return false;
}

/* --------------------------------------------------------------------------
 * Pane drawing: batched backgrounds, sprites, Kitty gfx, GPU glyph atlas
 * -------------------------------------------------------------------------- */

static void draw_pane(TermRenderState *rs,
                      SDL_Renderer *r,
                      TermFont *font,
                      const TerminalAppConfig *cfg,
                      const TermSearchState *search,
                      uint64_t hover_pane_id,
                      uint16_t hover_hyperlink_id,
                      TermPane *pane,
                      bool is_active,
                      bool is_split,
                      float scale)
{
    const TerminalScreen *scr = terminal_screen(pane->term);
    if (!scr) return;

    SDL_Color def_bg = term_cfg_color(cfg->bg, 0xFF);
    SDL_Color sel_bg = term_cfg_color(cfg->selection, 0xFF);
    SDL_Color cur_bg = term_cfg_color(cfg->cursor, 0xFF);
    SDL_Color cur_fg = def_bg;
    SDL_Color match_bg = { 0x5C, 0x4D, 0x26, 0xFF };
    SDL_Color active_match_bg = term_cfg_color(cfg->accent, 0xFF);

    int sb_count = terminal_scrollback_count(pane->term);
    int sb_off = pane->scrollback_offset;
    if (sb_off < 0) sb_off = 0;
    if (sb_off > sb_count) sb_off = sb_count;

    bool has_sel = pane->sel.has_selection;
    int sr0 = 0, sc0 = 0, sr1 = 0, sc1 = 0;
    if (has_sel) ordered_selection(&pane->sel, &sr0, &sc0, &sr1, &sc1);

    SDL_Rect rect = pane->px_rect;
    int pad_x = (int)lroundf((float)cfg->padding_x * scale);
    int pad_y = (int)lroundf((float)cfg->padding_y * scale);
    float origin_x = (float)(rect.x + pad_x);
    float origin_y = (float)(rect.y + pad_y);
    float cell_w = (float)font->cell_w;
    float cell_h = (float)font->cell_h;
    float line_h = roundf(scale);
    if (line_h < 1.0f) line_h = 1.0f;

    uint16_t active_hover_hl = (pane->id == hover_pane_id) ? hover_hyperlink_id : 0;

    (void)SDL_SetRenderClipRect(r, &rect);

    SDL_FRect pane_frect = { (float)rect.x, (float)rect.y, (float)rect.w, (float)rect.h };
    SDL_SetRenderDrawColor(r, def_bg.r, def_bg.g, def_bg.b, def_bg.a);
    SDL_RenderFillRect(r, &pane_frect);

    bool show_cursor = (sb_off == 0) && scr->cursor_visible && is_active;
    bool cur_blink = cursor_style_blinks(scr->cursor_style, cfg);
    if (cur_blink && !rs->blink_visible) show_cursor = false;
    int cur_shape = effective_cursor_shape(scr->cursor_style, cfg);
    int cur_r = scr->cursor_row;
    int cur_c = scr->cursor_col;

    /* Pass 1: Collect & batch all cell backgrounds */
    size_t bg_count = 0;
    for (int row = 0; row < scr->rows; row++) {
        const TerminalLine *line = terminal_get_line(pane->term, sb_off, row);
        if (!line || !line->cells) continue;
        int abs_row = (sb_count - sb_off) + row;
        float y = origin_y + (float)row * cell_h;

        bool use_layout = false;
        bool has_bidi = false;
        if (cfg->bidi_enabled || cfg->ligatures) {
            if (bidi_analyze_line_ex(line->cells, scr->columns, cfg->bidi_enabled, cfg->ligatures, &rs->bidi_scratch)) {
                use_layout = true;
                has_bidi = rs->bidi_scratch.has_bidi;
            }
        }

        int cur_vis_col = cur_c;
        bool cursor_on_shaped = false;
        if (use_layout && row == cur_r && cur_c >= 0 && cur_c < scr->columns) {
            cur_vis_col = has_bidi ? bidi_logical_to_visual(&rs->bidi_scratch, cur_c) : cur_c;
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

        int bg_run_start = -1;
        SDL_Color bg_run_color = def_bg;
        for (int vis = 0; vis < scr->columns; vis++) {
            int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
            const TerminalCell *cell = &line->cells[log];
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            SDL_Color bg = inv ? resolve_color(cfg, cell->foreground, true, bold)
                               : resolve_color(cfg, cell->background, false, false);

            int shit = cell_search_hit(search, is_active, abs_row, log);
            if (shit == 1) bg = match_bg;
            else if (shit == 2) bg = active_match_bg;

            if (cell_selected(has_sel, sr0, sc0, sr1, sc1, abs_row, log)) {
                bg = sel_bg;
            }
            if (show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                !cursor_on_shaped && row == cur_r && vis == cur_vis_col) {
                bg = cur_bg;
            }

            bool is_default = colors_equal(bg, def_bg);
            if (bg_run_start >= 0 && (is_default || !colors_equal(bg, bg_run_color))) {
                SDL_FRect f = { origin_x + (float)bg_run_start * cell_w, y,
                                (float)(vis - bg_run_start) * cell_w, cell_h };
                push_bg_rect(rs, &bg_count, f, bg_run_color);
                bg_run_start = -1;
            }
            if (!is_default && bg_run_start < 0) {
                bg_run_start = vis;
                bg_run_color = bg;
            }
        }
        if (bg_run_start >= 0) {
            SDL_FRect f = { origin_x + (float)bg_run_start * cell_w, y,
                            (float)(scr->columns - bg_run_start) * cell_w, cell_h };
            push_bg_rect(rs, &bg_count, f, bg_run_color);
        }
    }
    flush_bg_rects(r, rs, bg_count);

    /* Kitty Graphics background layer (z < 0) */
    draw_gfx_layer(rs, r, pane, sb_count, sb_off, origin_x, origin_y, cell_w, cell_h, false);

    /* Pass 2: Batch all standard glyph atlas cells in ONE SDL_RenderGeometry call */
    size_t vcount = 0, icount = 0;
    uint64_t saved_atlas_gen = font->atlas_gen;
    for (int attempt = 0; attempt < 2; attempt++) {
        vcount = 0;
        icount = 0;
        bool restarted = false;

        for (int row = 0; row < scr->rows && !restarted; row++) {
            const TerminalLine *line = terminal_get_line(pane->term, sb_off, row);
            if (!line || !line->cells) continue;
            float y = origin_y + (float)row * cell_h;

            bool use_layout = false;
            bool has_bidi = false;
            if (cfg->bidi_enabled || cfg->ligatures) {
                if (bidi_analyze_line_ex(line->cells, scr->columns, cfg->bidi_enabled, cfg->ligatures, &rs->bidi_scratch)) {
                    use_layout = true;
                    has_bidi = rs->bidi_scratch.has_bidi;
                }
            }
            int cur_vis_col = (has_bidi && row == cur_r && cur_c >= 0 && cur_c < scr->columns)
                                  ? bidi_logical_to_visual(&rs->bidi_scratch, cur_c)
                                  : cur_c;

            if (use_layout) {
                for (int ri = 0; ri < rs->bidi_scratch.run_count && !restarted; ri++) {
                    const BidiRun *run = &rs->bidi_scratch.runs[ri];
                    if (run->needs_shaping) continue; /* drawn in Pass 3 */
                    for (int vis = run->vis_start; vis < run->vis_start + run->vis_len; vis++) {
                        int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
                        const TerminalCell *cell = &line->cells[log];
                        if (cell->width == 0 || cell->codepoint == 0 || cell->codepoint == ' ') continue;
                        if (cell->attributes & TERM_ATTR_HIDDEN) continue;
                        if (sprite_is_supported(cell->codepoint)) continue; /* drawn in Pass 4 */

                        uint8_t w = (cell->width == 2 && vis + 1 < scr->columns) ? 2u : 1u;
                        bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
                        bool italic = (cell->attributes & TERM_ATTR_ITALIC) != 0;
                        bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
                        bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
                        bool on_cursor = show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                                         row == cur_r && vis == cur_vis_col;

                        SDL_Color cell_bg = inv ? resolve_color(cfg, cell->foreground, true, bold)
                                                : resolve_color(cfg, cell->background, false, false);
                        SDL_Color fg = inv ? resolve_color(cfg, cell->background, false, false)
                                           : resolve_color(cfg, cell->foreground, true, bold);
                        if (dim) fg = dim_color(fg, cell_bg);
                        if (on_cursor) fg = cur_fg;

                        uint8_t style = (bold ? TERM_FONT_STYLE_BOLD : 0) |
                                        (italic ? TERM_FONT_STYLE_ITALIC : 0);
                        const TermGlyphEntry *g = font_get_glyph(font, cell->codepoint, cell->combining, style, w);
                        if (font->atlas_gen != saved_atlas_gen) {
                            saved_atlas_gen = font->atlas_gen;
                            restarted = true;
                            break;
                        }
                        if (g && !g->empty) {
                            float x = origin_x + (float)vis * cell_w;
                            float box_w = cell_w * (float)w;
                            float draw_w = (float)g->tex_w;
                            float draw_h = (float)g->tex_h;
                            if (draw_w > box_w || draw_h > cell_h) {
                                float sx = box_w / draw_w;
                                float sy = cell_h / draw_h;
                                float s = sx < sy ? sx : sy;
                                draw_w *= s;
                                draw_h *= s;
                            }
                            float gx = (w == 1 && (float)g->tex_w <= box_w) ? x : (x + (box_w - draw_w) * 0.5f);
                            float gy = y + (cell_h - draw_h) * 0.5f;
                            push_glyph_quad(rs, &vcount, &icount, g, (SDL_FRect){ gx, gy, draw_w, draw_h }, fg);
                        }
                    }
                }
            } else {
                for (int col = 0; col < scr->columns; col++) {
                    const TerminalCell *cell = &line->cells[col];
                    if (cell->width == 0 || cell->codepoint == 0 || cell->codepoint == ' ') continue;
                    if (cell->attributes & TERM_ATTR_HIDDEN) continue;
                    if (sprite_is_supported(cell->codepoint)) continue;

                    uint8_t w = (cell->width == 2 && col + 1 < scr->columns) ? 2u : 1u;
                    bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
                    bool italic = (cell->attributes & TERM_ATTR_ITALIC) != 0;
                    bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
                    bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
                    bool on_cursor = show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                                     row == cur_r && col == cur_c;

                    SDL_Color cell_bg = inv ? resolve_color(cfg, cell->foreground, true, bold)
                                            : resolve_color(cfg, cell->background, false, false);
                    SDL_Color fg = inv ? resolve_color(cfg, cell->background, false, false)
                                       : resolve_color(cfg, cell->foreground, true, bold);
                    if (dim) fg = dim_color(fg, cell_bg);
                    if (on_cursor) fg = cur_fg;

                    uint8_t style = (bold ? TERM_FONT_STYLE_BOLD : 0) |
                                    (italic ? TERM_FONT_STYLE_ITALIC : 0);
                    const TermGlyphEntry *g = font_get_glyph(font, cell->codepoint, cell->combining, style, w);
                    if (font->atlas_gen != saved_atlas_gen) {
                        saved_atlas_gen = font->atlas_gen;
                        restarted = true;
                        break;
                    }
                    if (g && !g->empty) {
                        float x = origin_x + (float)col * cell_w;
                        float box_w = cell_w * (float)w;
                        float draw_w = (float)g->tex_w;
                        float draw_h = (float)g->tex_h;
                        if (draw_w > box_w || draw_h > cell_h) {
                            float sx = box_w / draw_w;
                            float sy = cell_h / draw_h;
                            float s = sx < sy ? sx : sy;
                            draw_w *= s;
                            draw_h *= s;
                        }
                        float gx = (w == 1 && (float)g->tex_w <= box_w) ? x : (x + (box_w - draw_w) * 0.5f);
                        float gy = y + (cell_h - draw_h) * 0.5f;
                        push_glyph_quad(rs, &vcount, &icount, g, (SDL_FRect){ gx, gy, draw_w, draw_h }, fg);
                    }
                }
            }
        }
        if (!restarted) break;
    }

    if (font->atlas && vcount > 0 && icount > 0) {
        (void)SDL_RenderGeometry(r, font->atlas, rs->glyph_verts, (int)vcount, rs->glyph_indices, (int)icount);
    }

    /* Pass 3 & 4: Shaped runs (RTL Persian/Arabic + LTR ligatures), sprites,
     * undercurl/colored underlines, strikethrough, and cursor overlays. */
    for (int row = 0; row < scr->rows; row++) {
        const TerminalLine *line = terminal_get_line(pane->term, sb_off, row);
        if (!line || !line->cells) continue;
        float y = origin_y + (float)row * cell_h;

        bool use_layout = false;
        bool has_bidi = false;
        if (cfg->bidi_enabled || cfg->ligatures) {
            if (bidi_analyze_line_ex(line->cells, scr->columns, cfg->bidi_enabled, cfg->ligatures, &rs->bidi_scratch)) {
                use_layout = true;
                has_bidi = rs->bidi_scratch.has_bidi;
            }
        }

        int cur_vis_col = cur_c;
        bool cursor_on_shaped = false;
        if (use_layout && row == cur_r && cur_c >= 0 && cur_c < scr->columns) {
            cur_vis_col = has_bidi ? bidi_logical_to_visual(&rs->bidi_scratch, cur_c) : cur_c;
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

        /* Shaped runs (RTL Arabic/Persian & LTR programming ligatures) */
        if (use_layout) {
            for (int ri = 0; ri < rs->bidi_scratch.run_count; ri++) {
                const BidiRun *run = &rs->bidi_scratch.runs[ri];
                if (!run->needs_shaping || run->vis_len <= 0) continue;

                bool bold = (run->attributes & TERM_ATTR_BOLD) != 0;
                bool italic = (run->attributes & TERM_ATTR_ITALIC) != 0;
                bool dim = (run->attributes & TERM_ATTR_DIM) != 0;
                bool inv = (run->attributes & TERM_ATTR_INVERSE) != 0;
                bool hidden = (run->attributes & TERM_ATTR_HIDDEN) != 0;
                uint8_t style = (bold ? TERM_FONT_STYLE_BOLD : 0) |
                                (italic ? TERM_FONT_STYLE_ITALIC : 0);

                SDL_Color run_bg = inv ? resolve_color(cfg, run->foreground, true, bold)
                                       : resolve_color(cfg, run->background, false, false);
                SDL_Color fg = inv ? resolve_color(cfg, run->background, false, false)
                                   : resolve_color(cfg, run->foreground, true, bold);
                if (dim) fg = dim_color(fg, run_bg);

                float rx = origin_x + (float)run->vis_start * cell_w;
                float box_w = (float)run->vis_len * cell_w;

                if (!hidden) {
                    size_t need = (size_t)run->vis_len * 16u + 16u;
                    if (ensure_run_buf(rs, need)) {
                        size_t utf8_len = bidi_shape_run_utf8(line->cells, &rs->bidi_scratch, run,
                                                              rs->run_utf8_buf, rs->run_utf8_cap);
                        if (utf8_len >= rs->run_utf8_cap && ensure_run_buf(rs, utf8_len + 1)) {
                            utf8_len = bidi_shape_run_utf8(line->cells, &rs->bidi_scratch, run,
                                                           rs->run_utf8_buf, rs->run_utf8_cap);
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
                                float gx = run->is_rtl ? (rx + box_w - draw_w)
                                                       : (rx + (box_w - draw_w) * 0.5f);
                                if (!run->is_rtl && gx < rx) gx = rx;
                                float gy = y + (cell_h - draw_h) * 0.5f;
                                SDL_FRect dst = { gx, gy, draw_w, draw_h };
                                SDL_SetTextureColorMod(re->texture, fg.r, fg.g, fg.b);
                                SDL_RenderTexture(r, re->texture, NULL, &dst);
                            }
                        }
                    }
                }
            }
        }

        /* Per-cell sprites, underlines (incl. undercurl & OSC 8 hover), strikethrough */
        for (int vis = 0; vis < scr->columns; vis++) {
            int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
            const TerminalCell *cell = &line->cells[log];
            if (cell->width == 0) continue;

            uint8_t w = (cell->width == 2 && vis + 1 < scr->columns) ? 2u : 1u;
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            bool strike = (cell->attributes & TERM_ATTR_STRIKETHROUGH) != 0;
            bool hidden = (cell->attributes & TERM_ATTR_HIDDEN) != 0;
            bool on_cursor = show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                             !cursor_on_shaped && row == cur_r && vis == cur_vis_col;

            SDL_Color cell_bg = inv ? resolve_color(cfg, cell->foreground, true, bold)
                                    : resolve_color(cfg, cell->background, false, false);
            SDL_Color fg = inv ? resolve_color(cfg, cell->background, false, false)
                               : resolve_color(cfg, cell->foreground, true, bold);
            if (dim) fg = dim_color(fg, cell_bg);
            if (on_cursor) fg = cur_fg;

            float x = origin_x + (float)vis * cell_w;
            float box_w = cell_w * (float)w;

            if (!hidden && sprite_is_supported(cell->codepoint)) {
                (void)sprite_draw(r, cell->codepoint, (SDL_FRect){ x, y, box_w, cell_h }, fg, scale);
            }

            uint8_t ul_style = cell->underline_style;
            if (ul_style == TERM_ULINE_NONE && (cell->attributes & TERM_ATTR_UNDERLINE)) {
                ul_style = TERM_ULINE_SINGLE;
            }
            if (ul_style == TERM_ULINE_NONE && active_hover_hl != 0 &&
                cell->hyperlink_id == active_hover_hl) {
                ul_style = TERM_ULINE_SINGLE;
            }
            if (ul_style != TERM_ULINE_NONE) {
                SDL_Color ul_col = (TERM_COLOR_TYPE(cell->underline_color) != TERM_COLOR_DEFAULT)
                                       ? resolve_color(cfg, cell->underline_color, true, false)
                                       : fg;
                draw_underline_style(rs, r, ul_style, x, y, box_w, cell_h, line_h, scale, ul_col);
            }
            if (strike) {
                SDL_FRect srect = { x, y + cell_h * 0.52f, box_w, line_h };
                SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                SDL_RenderFillRect(r, &srect);
            }
        }

        /* Cursor overlay (underline, bar, or translucent outline over shaped runs) */
        if (show_cursor && row == cur_r) {
            float cx = origin_x + (float)cur_vis_col * cell_w;
            if (cur_shape == TERM_CFG_CURSOR_BLOCK && cursor_on_shaped) {
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0x55);
                SDL_FRect cr = { cx, y, cell_w, cell_h };
                SDL_RenderFillRect(r, &cr);
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0xE0);
                float bw = roundf(scale);
                if (bw < 1.0f) bw = 1.0f;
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
                if (h < 2.0f) h = 2.0f;
                SDL_FRect cr = { cx, y + cell_h - h, cell_w, h };
                SDL_RenderFillRect(r, &cr);
            } else if (cur_shape == TERM_CFG_CURSOR_BAR) {
                SDL_SetRenderDrawColor(r, cur_bg.r, cur_bg.g, cur_bg.b, 0xFF);
                float w = roundf(2.0f * scale);
                if (w < 2.0f) w = 2.0f;
                SDL_FRect cr = { cx, y, w, cell_h };
                SDL_RenderFillRect(r, &cr);
            }
        }
    }

    /* Kitty Graphics foreground layer (z >= 0) */
    draw_gfx_layer(rs, r, pane, sb_count, sb_off, origin_x, origin_y, cell_w, cell_h, true);

    /* Scrollback indicator bar */
    if (sb_count > 0 && sb_off > 0) {
        float track_h = (float)rect.h;
        float total_lines = (float)(sb_count + scr->rows);
        float thumb_h = track_h * ((float)scr->rows / total_lines);
        float min_thumb = 20.0f * scale;
        if (thumb_h < min_thumb) thumb_h = min_thumb;
        float frac = (float)(sb_count - sb_off) / (float)sb_count;
        float thumb_y = (float)rect.y + frac * (track_h - thumb_h);
        float thumb_w = 4.0f * scale;
        if (thumb_w < 3.0f) thumb_w = 3.0f;
        SDL_Color accent = term_cfg_color(cfg->pane_border, 0xC0);
        SDL_FRect bar = { (float)(rect.x + rect.w) - thumb_w - 2.0f, thumb_y, thumb_w, thumb_h };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, accent.r, accent.g, accent.b, accent.a);
        SDL_RenderFillRect(r, &bar);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }

    (void)SDL_SetRenderClipRect(r, NULL);

    if (is_split) {
        float bw = roundf(scale);
        if (bw < 1.0f) bw = 1.0f;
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

    const TerminalGraphics *gfx = terminal_graphics(pane->term);
    if (gfx) pane->last_gfx_gen = gfx_generation(gfx);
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
    if (tab_bar_h <= 0 || ws->tab_count <= 1) return;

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
    if (accent_h < 2.0f) accent_h = 2.0f;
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
                if (gx < tx + pad) gx = tx + pad;
                float gy = ((float)tab_bar_h - draw_h) * 0.5f;
                SDL_Color tc = active ? fg_col : dim_color(fg_col, bar_bg);
                SDL_FRect dst = { gx, gy, draw_w, draw_h };
                SDL_SetTextureColorMod(re->texture, tc.r, tc.g, tc.b);
                SDL_RenderTexture(r, re->texture, NULL, &dst);
                (void)SDL_SetRenderClipRect(r, NULL);
            }
        }
    }

    SDL_FRect bot = { 0.0f, (float)tab_bar_h - 1.0f, (float)px_w, 1.0f };
    SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, 0xFF);
    SDL_RenderFillRect(r, &bot);
}

static void draw_search_bar(SDL_Renderer *r,
                            TermFont *font,
                            const TerminalAppConfig *cfg,
                            const TermSearchState *search,
                            int px_w,
                            int px_h,
                            float scale)
{
    if (!search || !search->active) return;
    int bar_h = (int)lroundf((float)TERM_SEARCH_BAR_LOGICAL_H * scale);
    if (bar_h < 22) bar_h = 22;
    float bar_y = (float)(px_h - bar_h);

    SDL_Color bg = term_cfg_color(cfg->tab_active_bg, 0xF0);
    SDL_Color border = term_cfg_color(cfg->accent, 0xFF);
    SDL_Color fg = term_cfg_color(cfg->fg, 0xFF);

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_FRect box = { 0.0f, bar_y, (float)px_w, (float)bar_h };
    SDL_SetRenderDrawColor(r, bg.r, bg.g, bg.b, bg.a);
    SDL_RenderFillRect(r, &box);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);

    SDL_FRect top = { 0.0f, bar_y, (float)px_w, 2.0f };
    SDL_SetRenderDrawColor(r, border.r, border.g, border.b, 0xFF);
    SDL_RenderFillRect(r, &top);

    char label[320];
    if (search->match_count > 0) {
        snprintf(label, sizeof(label), "Find: %s_   [%d/%zu]",
                 search->query, search->current_idx + 1, search->match_count);
    } else if (search->query_len > 0) {
        snprintf(label, sizeof(label), "Find: %s_   [0/0]", search->query);
    } else {
        snprintf(label, sizeof(label), "Find: _   (Enter: next, Shift+Enter: prev, Esc: close)");
    }
    size_t len = strlen(label);
    bool rtl = utf8_has_arabic_rtl(search->query, search->query_len);
    const TermRunEntry *re = font_get_shaped_run(font, label, len, 0, rtl);
    if (re && !re->empty && re->texture) {
        float pad = roundf(10.0f * scale);
        float draw_w = (float)re->tex_w;
        float draw_h = (float)re->tex_h;
        float max_h = (float)bar_h - 6.0f * scale;
        if (max_h > 4.0f && draw_h > max_h) {
            float s = max_h / draw_h;
            draw_w *= s;
            draw_h *= s;
        }
        float gy = bar_y + ((float)bar_h - draw_h) * 0.5f;
        SDL_FRect dst = { pad, gy, draw_w, draw_h };
        SDL_SetTextureColorMod(re->texture, fg.r, fg.g, fg.b);
        SDL_RenderTexture(r, re->texture, NULL, &dst);
    }
}

static void draw_pane_subtree(TermRenderState *rs,
                              SDL_Renderer *r,
                              TermFont *font,
                              const TerminalAppConfig *cfg,
                              const TermSearchState *search,
                              uint64_t hover_pane_id,
                              uint16_t hover_hyperlink_id,
                              TermLayoutNode *node,
                              const TermPane *active_pane,
                              bool is_split,
                              float scale)
{
    if (!node) return;
    if (node->is_leaf) {
        if (node->pane) {
            draw_pane(rs, r, font, cfg, search, hover_pane_id, hover_hyperlink_id,
                      node->pane, node->pane == active_pane, is_split, scale);
        }
        return;
    }
    draw_pane_subtree(rs, r, font, cfg, search, hover_pane_id, hover_hyperlink_id,
                      node->a, active_pane, is_split, scale);
    draw_pane_subtree(rs, r, font, cfg, search, hover_pane_id, hover_hyperlink_id,
                      node->b, active_pane, is_split, scale);
}

void renderer_draw_workspace(TermRenderState *rs,
                             TermWindow *win,
                             TermFont *font,
                             TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             const TermSearchState *search,
                             uint64_t hover_pane_id,
                             uint16_t hover_hyperlink_id,
                             Uint64 now_ms)
{
    (void)now_ms;
    SDL_Renderer *r = win->renderer;
    if (!r || !ws || !cfg) return;

    rs->frame_seq++;

    SDL_Color bg = term_cfg_color(cfg->bg, 0xFF);
    SDL_Color border_bg = term_cfg_color(cfg->pane_border, 0xFF);
    TermTab *tab = workspace_active_tab(ws);

    SDL_Color clear_col = (tab && tab->pane_count > 1) ? border_bg : bg;
    SDL_SetRenderDrawColor(r, clear_col.r, clear_col.g, clear_col.b, 0xFF);
    SDL_RenderClear(r);

    int tab_bar_h = workspace_tab_bar_height(ws, win->display_scale);
    draw_tab_bar(r, font, ws, cfg, win->px_w, tab_bar_h, win->display_scale);

    if (tab && tab->root) {
        draw_pane_subtree(rs, r, font, cfg, search, hover_pane_id, hover_hyperlink_id,
                          tab->root, tab->active_pane, tab->pane_count > 1, win->display_scale);
    }

    draw_search_bar(r, font, cfg, search, win->px_w, win->px_h, win->display_scale);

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
