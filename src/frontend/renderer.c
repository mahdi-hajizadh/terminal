#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const char *const kContextMenuLabels[TERM_CTX_MENU_COUNT] = {
    "Copy",
    "Paste",
    "Split Right",
    "Split Down",
    "Zoom Pane",
    "New Tab",
    "Search",
    "Cycle Theme",
    "Clear Scrollback",
    "Inspector",
    "Close Pane"
};

static const char *const kContextMenuHints[TERM_CTX_MENU_COUNT] = {
    "Ctrl+Shift+C",
    "Ctrl+Shift+V",
    "Ctrl+Shift+D",
    "Ctrl+Shift+E",
    "Ctrl+Shift+Enter",
    "Ctrl+Shift+T",
    "Ctrl+Shift+F",
    "Ctrl+Alt+T",
    "",
    "Ctrl+Shift+I",
    "Ctrl+Shift+W"
};

static SDL_Color resolve_color_ex(const TerminalAppConfig *cfg,
                                  uint32_t encoded,
                                  bool is_fg,
                                  bool bold,
                                  bool rev_screen)
{
    SDL_Color def_fg = term_cfg_color(rev_screen ? cfg->bg : cfg->fg, 0xFF);
    SDL_Color def_bg = term_cfg_color(rev_screen ? cfg->fg : cfg->bg, 0xFF);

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

static SDL_Color contrast_text_for(SDL_Color bg)
{
    unsigned lum = (unsigned)bg.r * 299u + (unsigned)bg.g * 587u + (unsigned)bg.b * 114u;
    if (lum > 140000u) {
        return (SDL_Color){ 0x16, 0x18, 0x1D, 0xFF };
    }
    return (SDL_Color){ 0xF5, 0xF7, 0xFA, 0xFF };
}

static bool is_dark_color(SDL_Color c)
{
    unsigned lum = (unsigned)c.r * 299u + (unsigned)c.g * 587u + (unsigned)c.b * 114u;
    return lum < 140000u;
}

static bool colors_equal(SDL_Color a, SDL_Color b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static const TerminalLine *line_at_view_row(const Terminal *term, int sb_count, int sb_off, int row)
{
    if (!term) return NULL;
    if (row < 0) {
        int fetch_sb = sb_off - row;
        if (fetch_sb > sb_count) return NULL;
        return terminal_get_line(term, fetch_sb, 0);
    }
    return terminal_get_line(term, sb_off, row);
}

static void draw_cursor_glow_rect(SDL_Renderer *r, SDL_FRect rect, float radius, SDL_Color cur_bg, float scale)
{
    float e1 = 2.5f * scale;
    float e2 = 5.0f * scale;
    SDL_FRect g2 = { rect.x - e2, rect.y - e2, rect.w + 2.0f * e2, rect.h + 2.0f * e2 };
    SDL_FRect g1 = { rect.x - e1, rect.y - e1, rect.w + 2.0f * e1, rect.h + 2.0f * e1 };
    SDL_Color c2 = { cur_bg.r, cur_bg.g, cur_bg.b, 0x12 };
    SDL_Color c1 = { cur_bg.r, cur_bg.g, cur_bg.b, 0x24 };
    ui_draw_rounded_rect(r, g2, radius + 4.0f * scale, c2);
    ui_draw_rounded_rect(r, g1, radius + 2.0f * scale, c1);
}

static void ordered_selection(const TermSelection *sel, int *r0, int *c0, int *r1, int *c1)
{
    if (sel->rectangular) {
        *r0 = sel->anchor_abs_row < sel->end_abs_row ? sel->anchor_abs_row : sel->end_abs_row;
        *r1 = sel->anchor_abs_row > sel->end_abs_row ? sel->anchor_abs_row : sel->end_abs_row;
        *c0 = sel->anchor_col < sel->end_col ? sel->anchor_col : sel->end_col;
        *c1 = sel->anchor_col > sel->end_col ? sel->anchor_col : sel->end_col;
        return;
    }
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

static bool cell_selected(bool has_sel, bool rectangular, int r0, int c0, int r1, int c1, int abs_row, int col)
{
    if (!has_sel) return false;
    if (abs_row < r0 || abs_row > r1) return false;
    if (rectangular) {
        return col >= c0 && col <= c1;
    }
    if (abs_row == r0 && col < c0) return false;
    if (abs_row == r1 && col > c1) return false;
    return true;
}

static bool cell_has_color_emoji(const TerminalCell *cell,
                                 const TermFont *font,
                                 const TerminalAppConfig *cfg)
{
    if (!cell || !font || !cfg || !cfg->color_emoji || !font->emoji_face) {
        return false;
    }
    if (sprite_is_supported(cell->codepoint) || font_is_nerd_pua(cell->codepoint)) {
        return false;
    }
    if (cell->combining[0] == 0xFE0Eu || cell->combining[1] == 0xFE0Eu) {
        return false;
    }
    if (font_is_emoji_codepoint(cell->codepoint)) {
        return true;
    }
    if (cell->combining[0] == 0xFE0Fu || cell->combining[1] == 0xFE0Fu) {
        return true;
    }
    return false;
}

static bool cell_uses_cluster_path(const TerminalCell *cell,
                                   const TermFont *font,
                                   const TerminalAppConfig *cfg)
{
    if (!cell) return false;
    if (cell->grapheme_id != 0) return true;
    return cell_has_color_emoji(cell, font, cfg);
}

static bool utf8_looks_like_emoji(const char *utf8, size_t len)
{
    /* Match VS16 (U+FE0F = EF B8 8F), ZWJ (U+200D = E2 80 8D), or keycap (U+20E3 = E2 83 A3) */
    for (size_t i = 0; i + 2 < len; i++) {
        uint8_t b0 = (uint8_t)utf8[i];
        uint8_t b1 = (uint8_t)utf8[i + 1];
        uint8_t b2 = (uint8_t)utf8[i + 2];
        if (b0 == 0xEFu && b1 == 0xB8u && b2 == 0x8Fu) return true;
        if (b0 == 0xE2u && b1 == 0x80u && b2 == 0x8Du) return true;
        if (b0 == 0xE2u && b1 == 0x83u && b2 == 0xA3u) return true;
    }
    return false;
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

static const char *cursor_style_name(TermCursorStyle st, const TerminalAppConfig *cfg)
{
    int shape = effective_cursor_shape(st, cfg);
    bool blink = cursor_style_blinks(st, cfg);
    if (shape == TERM_CFG_CURSOR_UNDERLINE) return blink ? "underline (blink)" : "underline";
    if (shape == TERM_CFG_CURSOR_BAR) return blink ? "bar (blink)" : "bar";
    return blink ? "block (blink)" : "block";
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

static void utf8_tail_ellipsis(char *dst, size_t dst_cap, const char *src, size_t max_bytes)
{
    if (!dst || dst_cap == 0) return;
    if (!src || src[0] == '\0') { dst[0] = '\0'; return; }
    size_t len = strlen(src);
    if (len <= max_bytes && len < dst_cap) {
        memcpy(dst, src, len + 1);
        return;
    }
    if (max_bytes < 4 || dst_cap < 5) {
        utf8_copy_prefix(dst, dst_cap, src, max_bytes);
        return;
    }
    size_t keep = max_bytes - 3;
    if (keep > dst_cap - 4) keep = dst_cap - 4;
    size_t start = len - keep;
    while (start < len && ((uint8_t)src[start] & 0xC0u) == 0x80u) {
        start++;
    }
    size_t n = len - start;
    memcpy(dst, "...", 3);
    memcpy(dst + 3, src + start, n);
    dst[3 + n] = '\0';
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

static void draw_shaped_text(SDL_Renderer *r,
                             TermFont *font,
                             const char *text,
                             uint8_t style,
                             float x,
                             float y,
                             float max_w,
                             float max_h,
                             SDL_Color color,
                             bool align_right)
{
    if (!text || text[0] == '\0' || !font) return;
    size_t len = strlen(text);
    bool rtl = utf8_has_arabic_rtl(text, len);
    const TermRunEntry *re = font_get_shaped_run(font, text, len, style, rtl);
    if (!re || re->empty || !re->texture) return;

    float draw_w = (float)re->tex_w;
    float draw_h = (float)re->tex_h;
    if (max_h > 4.0f && draw_h > max_h) {
        float s = max_h / draw_h;
        draw_w *= s;
        draw_h *= s;
    }
    float gx = align_right ? (x + max_w - draw_w) : x;
    float gy = y + (max_h - draw_h) * 0.5f;
    SDL_Rect clip = { (int)floorf(x), (int)floorf(y), (int)ceilf(max_w), (int)ceilf(max_h) };
    if (clip.w <= 0 || clip.h <= 0) return;

    (void)SDL_SetRenderClipRect(r, &clip);
    SDL_FRect dst = { gx, gy, draw_w, draw_h };
    SDL_SetTextureColorMod(re->texture, color.r, color.g, color.b);
    SDL_SetTextureAlphaMod(re->texture, color.a);
    SDL_RenderTexture(r, re->texture, NULL, &dst);
    SDL_SetTextureAlphaMod(re->texture, 255);
    (void)SDL_SetRenderClipRect(r, NULL);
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

        SDL_FRect src_rect;
        const SDL_FRect *src_ptr = NULL;
        if (pl->src_x > 0 || pl->src_y > 0 || pl->src_w > 0 || pl->src_h > 0) {
            float sx = (float)(pl->src_x < img->width ? pl->src_x : 0);
            float sy = (float)(pl->src_y < img->height ? pl->src_y : 0);
            float max_w = (float)img->width - sx;
            float max_h = (float)img->height - sy;
            float sw = (pl->src_w > 0 && (float)pl->src_w <= max_w) ? (float)pl->src_w : max_w;
            float sh = (pl->src_h > 0 && (float)pl->src_h <= max_h) ? (float)pl->src_h : max_h;
            if (sw > 0.0f && sh > 0.0f) {
                src_rect = (SDL_FRect){ sx, sy, sw, sh };
                src_ptr = &src_rect;
            }
        }

        SDL_FRect dst = {
            origin_x + (float)pl->col * cell_w,
            origin_y + (float)view_row * cell_h,
            (float)(pl->cols > 0 ? pl->cols : 1) * cell_w,
            (float)(pl->rows > 0 ? pl->rows : 1) * cell_h
        };
        (void)SDL_RenderTexture(r, tex, src_ptr, &dst);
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

bool renderer_any_animation_active(TermWorkspace *ws,
                                   const TerminalAppConfig *cfg,
                                   const TermToast *toast,
                                   Uint64 now_ms)
{
    (void)cfg;
    if (toast && toast->active) {
        return true;
    }
    const TermTab *tab = workspace_active_tab_const(ws);
    if (!tab || !tab->root) return false;
    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = 0;
    if (tab->zoomed_pane && tab->pane_count > 1) {
        panes[count++] = tab->zoomed_pane;
    } else {
        collect_active_tab_panes(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);
    }
    for (size_t i = 0; i < count; i++) {
        const TermPane *p = panes[i];
        if (p->smooth_scroll.active || p->smooth_cursor.active) return true;
        if (p->bell_flashing && now_ms < p->bell_flash_until_ms) return true;
        if (p->term) {
            uint8_t pstate = TERM_PROGRESS_NONE, ppct = 0;
            terminal_progress(p->term, &pstate, &ppct);
            if (pstate == TERM_PROGRESS_INDETERMINATE) return true;
        }
    }
    return false;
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
        if (tab->zoomed_pane && tab->pane_count > 1) {
            panes[count++] = tab->zoomed_pane;
        } else {
            collect_active_tab_panes(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);
        }
        for (size_t i = 0; i < count; i++) {
            if (panes[i]->dirty && panes[i]->sync_holding) {
                Uint64 elapsed = (now_ms >= panes[i]->sync_start_ms) ? (now_ms - panes[i]->sync_start_ms) : 0;
                int rem = (elapsed < TERM_SYNC_TIMEOUT_MS) ? (int)(TERM_SYNC_TIMEOUT_MS - elapsed) : 0;
                if (best < 0 || rem < best) best = rem;
            }
            if (panes[i]->bell_flashing) {
                int rem = (now_ms < panes[i]->bell_flash_until_ms)
                              ? (int)(panes[i]->bell_flash_until_ms - now_ms)
                              : 0;
                if (best < 0 || rem < best) best = rem;
            }
            if (panes[i]->term) {
                uint8_t pstate = TERM_PROGRESS_NONE, ppct = 0;
                terminal_progress(panes[i]->term, &pstate, &ppct);
                if (pstate == TERM_PROGRESS_INDETERMINATE) {
                    if (best < 0 || 33 < best) best = 33;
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
    if (tab->zoomed_pane && tab->pane_count > 1) {
        panes[count++] = tab->zoomed_pane;
    } else {
        collect_active_tab_panes(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);
    }
    for (size_t i = 0; i < count; i++) {
        TermPane *p = panes[i];
        if (p->px_rect.w <= 0 || p->px_rect.h <= 0) continue;
        if (p->smooth_scroll.active || p->smooth_cursor.active) {
            return true;
        }
        if (p->bell_flashing && now_ms >= p->bell_flash_until_ms) {
            return true;
        }
        uint8_t pstate = TERM_PROGRESS_NONE, ppct = 0;
        terminal_progress(p->term, &pstate, &ppct);
        if (pstate != p->last_prog_state || ppct != p->last_prog_pct ||
            pstate == TERM_PROGRESS_INDETERMINATE) {
            return true;
        }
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
                      const TermRenderOverlays *overlays,
                      TermPane *pane,
                      bool is_active,
                      bool is_split,
                      float scale,
                      Uint64 now_ms)
{
    const TerminalScreen *scr = terminal_screen(pane->term);
    if (!scr) return;

    bool rev_screen = terminal_reverse_video(pane->term);
    SDL_Color def_bg = term_cfg_color(rev_screen ? cfg->fg : cfg->bg, 0xFF);
    SDL_Color sel_bg = term_cfg_color(cfg->selection, 0xFF);
    SDL_Color cur_bg = term_cfg_color(cfg->cursor, 0xFF);
    SDL_Color cur_fg = def_bg;
    SDL_Color match_bg = { 0x5C, 0x4D, 0x26, 0xFF };
    SDL_Color active_match_bg = term_cfg_color(cfg->accent, 0xFF);

    int sb_count = terminal_scrollback_count(pane->term);
    int sb_off = pane->scrollback_offset;
    if (sb_off < 0) sb_off = 0;
    if (sb_off > sb_count) sb_off = sb_count;
    float sub_y = (cfg->smooth_scroll && sb_off >= 0 && sb_off <= sb_count) ? pane->scroll_sub_y : 0.0f;
    if (sub_y < 0.0f) sub_y = 0.0f;
    float shift_y = floorf(sub_y);
    int start_row = (sub_y > 0.5f && sb_off < sb_count) ? -1 : 0;

    bool has_sel = pane->sel.has_selection;
    bool sel_rect = pane->sel.rectangular;
    int sr0 = 0, sc0 = 0, sr1 = 0, sc1 = 0;
    if (has_sel) ordered_selection(&pane->sel, &sr0, &sc0, &sr1, &sc1);

    SDL_Rect rect = pane->px_rect;
    int pad_x = (int)lroundf((float)cfg->padding_x * scale);
    int pad_y = (int)lroundf((float)cfg->padding_y * scale);
    float origin_x = (float)(rect.x + pad_x);
    float origin_y = (float)(rect.y + pad_y) + shift_y;
    float cell_w = (float)font->cell_w;
    float cell_h = (float)font->cell_h;
    float line_h = roundf(scale);
    if (line_h < 1.0f) line_h = 1.0f;

    uint64_t hover_pane_id = overlays ? overlays->hover_pane_id : 0;
    uint16_t active_hover_hl = (overlays && pane->id == hover_pane_id) ? overlays->hover_hyperlink_id : 0;
    int hover_url_abs_row = (overlays && pane->id == hover_pane_id) ? overlays->hover_url_abs_row : -1;
    int hover_url_start = (overlays && pane->id == hover_pane_id) ? overlays->hover_url_start_col : -1;
    int hover_url_end = (overlays && pane->id == hover_pane_id) ? overlays->hover_url_end_col : -1;

    (void)SDL_SetRenderClipRect(r, &rect);

    SDL_FRect pane_frect = { (float)rect.x, (float)rect.y, (float)rect.w, (float)rect.h };
    SDL_SetRenderDrawColor(r, def_bg.r, def_bg.g, def_bg.b, def_bg.a);
    SDL_RenderFillRect(r, &pane_frect);

    /* Subtle top ambient depth gradient (3.5% accent tint fading to 0% over 64px) */
    {
        SDL_Color accent_rgb = term_cfg_color(cfg->accent, 9);
        SDL_Color accent_zero = { accent_rgb.r, accent_rgb.g, accent_rgb.b, 0 };
        float grad_h = 64.0f * scale;
        if (grad_h > (float)rect.h) grad_h = (float)rect.h;
        ui_draw_vertical_gradient(r,
                                  (SDL_FRect){ (float)rect.x, (float)rect.y, (float)rect.w, grad_h },
                                  accent_rgb, accent_zero);
    }

    int cur_shape = effective_cursor_shape(scr->cursor_style, cfg);
    int cur_r = scr->cursor_row;
    int cur_c = scr->cursor_col;

    /* Compute smooth cursor target & visual column on cursor row */
    int target_cur_vis_col = cur_c;
    bool target_cursor_on_shaped = false;
    if (sb_off == 0 && cur_r >= 0 && cur_r < scr->rows && cur_c >= 0 && cur_c < scr->columns) {
        const TerminalLine *cline = terminal_get_line(pane->term, 0, cur_r);
        if (cline && cline->cells && (cfg->bidi_enabled || cfg->ligatures)) {
            if (bidi_analyze_line_ex(cline->cells, scr->columns, cfg->bidi_enabled, cfg->ligatures, &rs->bidi_scratch)) {
                if (rs->bidi_scratch.has_bidi) {
                    target_cur_vis_col = bidi_logical_to_visual(&rs->bidi_scratch, cur_c);
                }
                for (int ri = 0; ri < rs->bidi_scratch.run_count; ri++) {
                    const BidiRun *run = &rs->bidi_scratch.runs[ri];
                    if (run->needs_shaping &&
                        target_cur_vis_col >= run->vis_start &&
                        target_cur_vis_col < run->vis_start + run->vis_len) {
                        target_cursor_on_shaped = true;
                        break;
                    }
                }
            }
        }
    }

    if (sb_off == 0 && scr->cursor_visible && is_active) {
        float cur_tx = (float)target_cur_vis_col * cell_w;
        float cur_ty = (float)cur_r * cell_h;
        bool snap = !cfg->smooth_cursor || !pane->smooth_cursor.initialized;
        motion_cursor_set_target(&pane->smooth_cursor, cur_tx, cur_ty, snap);
    }
    bool cursor_gliding = cfg->smooth_cursor && pane->smooth_cursor.active;
    bool show_cursor = (sb_off == 0) && scr->cursor_visible && is_active;
    bool cur_blink = cursor_style_blinks(scr->cursor_style, cfg);
    if (cur_blink && !rs->blink_visible && !cursor_gliding) show_cursor = false;

    /* Pass 1: Collect & batch all cell backgrounds */
    size_t bg_count = 0;
    for (int row = start_row; row < scr->rows; row++) {
        const TerminalLine *line = line_at_view_row(pane->term, sb_count, sb_off, row);
        if (!line || !line->cells) continue;
        int abs_row = (sb_count - sb_off) + row;
        float y = origin_y + (float)row * cell_h;

        bool has_bidi = false;
        if (cfg->bidi_enabled || cfg->ligatures) {
            if (bidi_analyze_line_ex(line->cells, scr->columns, cfg->bidi_enabled, cfg->ligatures, &rs->bidi_scratch)) {
                has_bidi = rs->bidi_scratch.has_bidi;
            }
        }

        int bg_run_start = -1;
        SDL_Color bg_run_color = def_bg;
        for (int vis = 0; vis < scr->columns; vis++) {
            int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
            const TerminalCell *cell = &line->cells[log];
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            SDL_Color bg = inv ? resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen)
                               : resolve_color_ex(cfg, cell->background, false, false, rev_screen);

            int shit = cell_search_hit(search, is_active, abs_row, log);
            if (shit == 1) bg = match_bg;
            else if (shit == 2) bg = active_match_bg;

            if (cell_selected(has_sel, sel_rect, sr0, sc0, sr1, sc1, abs_row, log)) {
                bg = sel_bg;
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

    /* Settled rounded block cursor + soft glow drawn before glyphs for razor-sharp inverted text */
    bool draw_settled_block_under = show_cursor && cur_shape == TERM_CFG_CURSOR_BLOCK &&
                                    !target_cursor_on_shaped && !cursor_gliding;
    if (draw_settled_block_under) {
        SDL_FRect cr = {
            origin_x + pane->smooth_cursor.x,
            origin_y + pane->smooth_cursor.y,
            cell_w,
            cell_h
        };
        float rad = 3.0f * scale;
        draw_cursor_glow_rect(r, cr, rad, cur_bg, scale);
        ui_draw_rounded_rect(r, cr, rad, cur_bg);
    }

    /* Kitty Graphics background layer (z < 0) */
    draw_gfx_layer(rs, r, pane, sb_count, sb_off, origin_x, origin_y, cell_w, cell_h, false);

    /* Pass 2: Batch all standard glyph atlas cells in ONE SDL_RenderGeometry call */
    size_t vcount = 0, icount = 0;
    uint64_t saved_atlas_gen = font->atlas_gen;
    for (int attempt = 0; attempt < 2; attempt++) {
        vcount = 0;
        icount = 0;
        bool restarted = false;

        for (int row = start_row; row < scr->rows && !restarted; row++) {
            const TerminalLine *line = line_at_view_row(pane->term, sb_count, sb_off, row);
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
                    if (run->needs_shaping) continue;
                    for (int vis = run->vis_start; vis < run->vis_start + run->vis_len; vis++) {
                        int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
                        const TerminalCell *cell = &line->cells[log];
                        if (cell->width == 0 || cell->codepoint == 0 || cell->codepoint == ' ') continue;
                        if (cell->attributes & TERM_ATTR_HIDDEN) continue;
                        if (sprite_is_supported(cell->codepoint)) continue;
                        if (cell_uses_cluster_path(cell, font, cfg)) continue;

                        uint8_t w = (cell->width == 2 && vis + 1 < scr->columns) ? 2u : 1u;
                        bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
                        bool italic = (cell->attributes & TERM_ATTR_ITALIC) != 0;
                        bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
                        bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
                        bool on_cursor = draw_settled_block_under &&
                                         row == cur_r && vis == cur_vis_col;

                        SDL_Color cell_bg = inv ? resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen)
                                                : resolve_color_ex(cfg, cell->background, false, false, rev_screen);
                        SDL_Color fg = inv ? resolve_color_ex(cfg, cell->background, false, false, rev_screen)
                                           : resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen);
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
                            bool is_pua = font_is_nerd_pua(cell->codepoint);
                            float gx = floorf((w == 1 && !is_pua && (float)g->tex_w <= box_w) ? x : (x + (box_w - draw_w) * 0.5f));
                            float gy = floorf(y + (cell_h - draw_h) * 0.5f);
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
                    if (cell_uses_cluster_path(cell, font, cfg)) continue;

                    uint8_t w = (cell->width == 2 && col + 1 < scr->columns) ? 2u : 1u;
                    bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
                    bool italic = (cell->attributes & TERM_ATTR_ITALIC) != 0;
                    bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
                    bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
                    bool on_cursor = draw_settled_block_under &&
                                     row == cur_r && col == cur_c;

                    SDL_Color cell_bg = inv ? resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen)
                                            : resolve_color_ex(cfg, cell->background, false, false, rev_screen);
                    SDL_Color fg = inv ? resolve_color_ex(cfg, cell->background, false, false, rev_screen)
                                       : resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen);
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
                        bool is_pua = font_is_nerd_pua(cell->codepoint);
                        float gx = floorf((w == 1 && !is_pua && (float)g->tex_w <= box_w) ? x : (x + (box_w - draw_w) * 0.5f));
                        float gy = floorf(y + (cell_h - draw_h) * 0.5f);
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

    /* Pass 3 & 4: Shaped runs, sprites, underlines, strikethrough */
    for (int row = start_row; row < scr->rows; row++) {
        const TerminalLine *line = line_at_view_row(pane->term, sb_count, sb_off, row);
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

                SDL_Color run_bg = inv ? resolve_color_ex(cfg, run->foreground, true, bold, rev_screen)
                                       : resolve_color_ex(cfg, run->background, false, false, rev_screen);
                SDL_Color fg = inv ? resolve_color_ex(cfg, run->background, false, false, rev_screen)
                                   : resolve_color_ex(cfg, run->foreground, true, bold, rev_screen);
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
                                float gx = floorf(run->is_rtl ? (rx + box_w - draw_w)
                                                              : (rx + (box_w - draw_w) * 0.5f));
                                if (!run->is_rtl && gx < rx) gx = floorf(rx);
                                float gy = floorf(y + (cell_h - draw_h) * 0.5f);
                                SDL_FRect dst = { gx, gy, draw_w, draw_h };
                                SDL_SetTextureColorMod(re->texture, fg.r, fg.g, fg.b);
                                SDL_RenderTexture(r, re->texture, NULL, &dst);
                            }
                        }
                    }
                }
            }
        }

        int abs_row = (sb_count - sb_off) + row;
        for (int vis = 0; vis < scr->columns; vis++) {
            int log = has_bidi ? bidi_visual_to_logical(&rs->bidi_scratch, vis) : vis;
            const TerminalCell *cell = &line->cells[log];
            if (cell->width == 0) continue;

            uint8_t w = (cell->width == 2 && vis + 1 < scr->columns) ? 2u : 1u;
            bool bold = (cell->attributes & TERM_ATTR_BOLD) != 0;
            bool italic = (cell->attributes & TERM_ATTR_ITALIC) != 0;
            bool dim = (cell->attributes & TERM_ATTR_DIM) != 0;
            bool inv = (cell->attributes & TERM_ATTR_INVERSE) != 0;
            bool strike = (cell->attributes & TERM_ATTR_STRIKETHROUGH) != 0;
            bool hidden = (cell->attributes & TERM_ATTR_HIDDEN) != 0;
            bool on_cursor = draw_settled_block_under &&
                             row == cur_r && vis == cur_vis_col;

            SDL_Color cell_bg = inv ? resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen)
                                    : resolve_color_ex(cfg, cell->background, false, false, rev_screen);
            SDL_Color fg = inv ? resolve_color_ex(cfg, cell->background, false, false, rev_screen)
                               : resolve_color_ex(cfg, cell->foreground, true, bold, rev_screen);
            if (dim) fg = dim_color(fg, cell_bg);
            if (on_cursor) fg = cur_fg;

            float x = origin_x + (float)vis * cell_w;
            float box_w = cell_w * (float)w;

            if (!hidden && sprite_is_supported(cell->codepoint)) {
                (void)sprite_draw(r, cell->codepoint, (SDL_FRect){ x, y, box_w, cell_h }, fg, scale);
            } else if (!hidden && cell_uses_cluster_path(cell, font, cfg)) {
                char utf8[64];
                size_t ulen = terminal_cell_utf8(pane->term, cell, utf8, sizeof(utf8));
                if (ulen > 0) {
                    bool try_emoji = cfg->color_emoji && font->emoji_face != NULL &&
                                     (cell_has_color_emoji(cell, font, cfg) ||
                                      utf8_looks_like_emoji(utf8, ulen));
                    bool drawn_emoji = false;
                    if (try_emoji) {
                        const TermEmojiEntry *ee = font_get_emoji(font, utf8, ulen);
                        if (ee && !ee->empty && ee->texture) {
                            float draw_w = (float)ee->tex_w;
                            float draw_h = (float)ee->tex_h;
                            float sx = box_w / draw_w;
                            float sy = cell_h / draw_h;
                            float s = sx < sy ? sx : sy;
                            draw_w *= s;
                            draw_h *= s;
                            SDL_FRect dst = {
                                x + (box_w - draw_w) * 0.5f,
                                y + (cell_h - draw_h) * 0.5f,
                                draw_w,
                                draw_h
                            };
                            SDL_SetTextureColorMod(ee->texture, 255, 255, 255);
                            SDL_SetTextureAlphaMod(ee->texture, 255);
                            SDL_RenderTexture(r, ee->texture, NULL, &dst);
                            drawn_emoji = true;
                        }
                    }
                    if (!drawn_emoji) {
                        uint8_t style = (bold ? TERM_FONT_STYLE_BOLD : 0) |
                                        (italic ? TERM_FONT_STYLE_ITALIC : 0);
                        const TermRunEntry *re = font_get_shaped_run(font, utf8, ulen, style, false);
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
                            SDL_FRect dst = {
                                x + (box_w - draw_w) * 0.5f,
                                y + (cell_h - draw_h) * 0.5f,
                                draw_w,
                                draw_h
                            };
                            SDL_SetTextureColorMod(re->texture, fg.r, fg.g, fg.b);
                            SDL_RenderTexture(r, re->texture, NULL, &dst);
                        }
                    }
                }
            }

            uint8_t ul_style = cell->underline_style;
            if (ul_style == TERM_ULINE_NONE && (cell->attributes & TERM_ATTR_UNDERLINE)) {
                ul_style = TERM_ULINE_SINGLE;
            }
            bool hover_plain_url = (hover_url_abs_row == abs_row &&
                                    log >= hover_url_start && log <= hover_url_end);
            if (ul_style == TERM_ULINE_NONE &&
                ((active_hover_hl != 0 && cell->hyperlink_id == active_hover_hl) ||
                 hover_plain_url)) {
                ul_style = TERM_ULINE_SINGLE;
            }
            if (ul_style != TERM_ULINE_NONE) {
                SDL_Color ul_col = (TERM_COLOR_TYPE(cell->underline_color) != TERM_COLOR_DEFAULT)
                                       ? resolve_color_ex(cfg, cell->underline_color, true, false, rev_screen)
                                       : fg;
                draw_underline_style(rs, r, ul_style, x, y, box_w, cell_h, line_h, scale, ul_col);
            }
            if (strike) {
                SDL_FRect srect = { x, y + cell_h * 0.52f, box_w, line_h };
                SDL_SetRenderDrawColor(r, fg.r, fg.g, fg.b, 0xFF);
                SDL_RenderFillRect(r, &srect);
            }
        }
    }

    /* Smooth gliding / shaped / bar / underline rounded cursor with soft 2-layer glow */
    if (show_cursor && !draw_settled_block_under) {
        float cx = origin_x + pane->smooth_cursor.x;
        float cy = origin_y + pane->smooth_cursor.y;
        if (cur_shape == TERM_CFG_CURSOR_BLOCK) {
            SDL_FRect cr = { cx, cy, cell_w, cell_h };
            float rad = 3.0f * scale;
            draw_cursor_glow_rect(r, cr, rad, cur_bg, scale);
            SDL_Color fill = { cur_bg.r, cur_bg.g, cur_bg.b, cursor_gliding ? 0x6E : 0x55 };
            SDL_Color edge = { cur_bg.r, cur_bg.g, cur_bg.b, 0xE8 };
            float bw = roundf(scale);
            if (bw < 1.0f) bw = 1.0f;
            ui_draw_rounded_rect(r, cr, rad, fill);
            ui_draw_rounded_border(r, cr, rad, bw, edge);
        } else if (cur_shape == TERM_CFG_CURSOR_UNDERLINE) {
            float h = roundf(2.5f * scale);
            if (h < 2.0f) h = 2.0f;
            SDL_FRect cr = { cx, cy + cell_h - h, cell_w, h };
            float rad = 1.5f * scale;
            draw_cursor_glow_rect(r, cr, rad, cur_bg, scale);
            ui_draw_rounded_rect(r, cr, rad, cur_bg);
        } else if (cur_shape == TERM_CFG_CURSOR_BAR) {
            float w = roundf(2.5f * scale);
            if (w < 2.0f) w = 2.0f;
            SDL_FRect cr = { cx, cy, w, cell_h };
            float rad = 1.5f * scale;
            draw_cursor_glow_rect(r, cr, rad, cur_bg, scale);
            ui_draw_rounded_rect(r, cr, rad, cur_bg);
        }
    }

    /* Kitty Graphics foreground layer (z >= 0) */
    draw_gfx_layer(rs, r, pane, sb_count, sb_off, origin_x, origin_y, cell_w, cell_h, true);

    /* OSC 9;4 progress bar along the top edge of the pane */
    uint8_t prog_state = TERM_PROGRESS_NONE;
    uint8_t prog_pct = 0;
    terminal_progress(pane->term, &prog_state, &prog_pct);
    pane->last_prog_state = prog_state;
    pane->last_prog_pct = prog_pct;
    if (prog_state != TERM_PROGRESS_NONE) {
        float bar_h = roundf(3.0f * scale);
        if (bar_h < 3.0f) bar_h = 3.0f;
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 0x50);
        SDL_FRect track = { (float)rect.x, (float)rect.y, (float)rect.w, bar_h };
        SDL_RenderFillRect(r, &track);

        SDL_Color pcol = term_cfg_color(cfg->accent, 0xFF);
        if (prog_state == TERM_PROGRESS_ERROR) {
            pcol = (SDL_Color){ 0xE5, 0x48, 0x4D, 0xFF };
        } else if (prog_state == TERM_PROGRESS_PAUSED) {
            pcol = (SDL_Color){ 0xF5, 0xA5, 0x24, 0xFF };
        }
        SDL_SetRenderDrawColor(r, pcol.r, pcol.g, pcol.b, pcol.a);
        if (prog_state == TERM_PROGRESS_INDETERMINATE) {
            float seg_w = (float)rect.w * 0.25f;
            if (seg_w < 24.0f * scale) seg_w = 24.0f * scale;
            if (seg_w > (float)rect.w) seg_w = (float)rect.w;
            float phase = (float)(now_ms % 1400u) / 1400.0f;
            float pos = 0.5f - 0.5f * cosf(phase * 2.0f * (float)M_PI);
            float sx = (float)rect.x + pos * ((float)rect.w - seg_w);
            SDL_FRect fill = { sx, (float)rect.y, seg_w, bar_h };
            SDL_RenderFillRect(r, &fill);
        } else {
            uint8_t clamped = prog_pct > 100u ? 100u : prog_pct;
            if ((prog_state == TERM_PROGRESS_ERROR || prog_state == TERM_PROGRESS_PAUSED) && clamped == 0u) {
                clamped = 100u;
            }
            float fill_w = (float)rect.w * ((float)clamped / 100.0f);
            SDL_FRect fill = { (float)rect.x, (float)rect.y, fill_w, bar_h };
            SDL_RenderFillRect(r, &fill);
        }
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }

    /* Visual bell subtle tint flash */
    if (pane->bell_flashing) {
        if (now_ms < pane->bell_flash_until_ms) {
            SDL_Color bell_col = term_cfg_color(cfg->accent, 0x2A);
            SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(r, bell_col.r, bell_col.g, bell_col.b, bell_col.a);
            SDL_RenderFillRect(r, &pane_frect);
            SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        } else {
            pane->bell_flashing = false;
            pane->bell_flash_until_ms = 0;
        }
    }

    /* Gentle dim veil over inactive split panes so the focused pane pops */
    if (is_split && !is_active && cfg->inactive_pane_dim > 0.001f) {
        int a_int = (int)lroundf(cfg->inactive_pane_dim * 255.0f);
        if (a_int < 0) a_int = 0;
        if (a_int > 255) a_int = 255;
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 0, 0, 0, (uint8_t)a_int);
        SDL_RenderFillRect(r, &pane_frect);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }

    /* Sleek 6px-wide macOS floating pill overlay scrollbar */
    if (sb_count > 0) {
        float sb_alpha = cfg->smooth_scroll ? pane->smooth_scroll.scrollbar_alpha : (sb_off > 0 ? 1.0f : 0.0f);
        if (sb_alpha > 0.01f) {
            if (sb_alpha > 1.0f) sb_alpha = 1.0f;
            float inset = 4.0f * scale;
            float track_h = (float)rect.h - 2.0f * inset;
            if (track_h > 8.0f) {
                float total_lines = (float)(sb_count + scr->rows);
                float thumb_h = track_h * ((float)scr->rows / total_lines);
                float min_thumb = 24.0f * scale;
                if (thumb_h < min_thumb) thumb_h = min_thumb;
                if (thumb_h > track_h) thumb_h = track_h;
                float max_px = (float)sb_count * cell_h;
                float px_pos = cfg->smooth_scroll ? pane->smooth_scroll.px_cur : ((float)sb_off * cell_h);
                if (px_pos < 0.0f) px_pos = 0.0f;
                if (px_pos > max_px) px_pos = max_px;
                float frac = (max_px > 0.0f) ? ((max_px - px_pos) / max_px) : 1.0f;
                float thumb_y = (float)rect.y + inset + frac * (track_h - thumb_h);
                float thumb_w = 6.0f * scale;
                if (thumb_w < 5.0f) thumb_w = 5.0f;
                SDL_FRect bar = {
                    (float)(rect.x + rect.w) - thumb_w - inset,
                    thumb_y,
                    thumb_w,
                    thumb_h
                };
                uint8_t base_a = (uint8_t)lroundf(sb_alpha * 184.0f);
                SDL_Color pill_col = is_dark_color(def_bg)
                                         ? (SDL_Color){ 235, 240, 248, base_a }
                                         : (SDL_Color){ 32, 36, 44, base_a };
                ui_draw_rounded_rect(r, bar, thumb_w * 0.5f, pill_col);
            }
        }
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

/* --------------------------------------------------------------------------
 * Tab bar with '+', 'x' close buttons, hover states, and drag indicator
 * -------------------------------------------------------------------------- */

static void draw_plus_icon(SDL_Renderer *r, SDL_Rect box, SDL_Color col, float scale)
{
    float thick = roundf(1.5f * scale);
    if (thick < 1.5f) thick = 1.5f;
    float arm = roundf(10.0f * scale);
    if (arm > (float)box.w * 0.5f) arm = (float)box.w * 0.5f;
    if (arm > (float)box.h * 0.5f) arm = (float)box.h * 0.5f;
    float cx = (float)box.x + (float)box.w * 0.5f;
    float cy = (float)box.y + (float)box.h * 0.5f;

    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
    SDL_FRect hbar = { cx - arm * 0.5f, cy - thick * 0.5f, arm, thick };
    SDL_FRect vbar = { cx - thick * 0.5f, cy - arm * 0.5f, thick, arm };
    SDL_RenderFillRect(r, &hbar);
    SDL_RenderFillRect(r, &vbar);
}

static void draw_close_icon(SDL_Renderer *r, SDL_Rect box, SDL_Color col, float scale)
{
    float pad = roundf(4.0f * scale);
    if (pad < 3.0f) pad = 3.0f;
    float x0 = (float)box.x + pad;
    float y0 = (float)box.y + pad;
    float x1 = (float)(box.x + box.w) - pad;
    float y1 = (float)(box.y + box.h) - pad;
    if (x1 <= x0 || y1 <= y0) return;

    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
    int passes = scale >= 1.5f ? 2 : 1;
    for (int d = 0; d < passes; d++) {
        float off = (float)d * 0.7f;
        (void)SDL_RenderLine(r, x0 + off, y0, x1 + off, y1);
        (void)SDL_RenderLine(r, x1 + off, y0, x0 + off, y1);
        (void)SDL_RenderLine(r, x0, y0 + off, x1, y1 + off);
        (void)SDL_RenderLine(r, x1, y0 + off, x0, y1 + off);
    }
}

static void draw_shaped_text_centered(SDL_Renderer *r,
                                      TermFont *font,
                                      const char *text,
                                      uint8_t style,
                                      float bounds_x,
                                      float bounds_w,
                                      float full_w,
                                      float y,
                                      float max_h,
                                      SDL_Color color)
{
    if (!text || text[0] == '\0' || !font || bounds_w <= 4.0f) return;
    size_t len = strlen(text);
    bool rtl = utf8_has_arabic_rtl(text, len);
    const TermRunEntry *re = font_get_shaped_run(font, text, len, style, rtl);
    if (!re || re->empty || !re->texture) return;

    float draw_w = (float)re->tex_w;
    float draw_h = (float)re->tex_h;
    if (max_h > 4.0f && draw_h > max_h) {
        float s = max_h / draw_h;
        draw_w *= s;
        draw_h *= s;
    }
    float gx = (full_w - draw_w) * 0.5f;
    if (gx < bounds_x) gx = bounds_x;
    if (gx + draw_w > bounds_x + bounds_w) gx = bounds_x + (bounds_w - draw_w) * 0.5f;
    if (gx < bounds_x) gx = bounds_x;
    float gy = y + (max_h - draw_h) * 0.5f;
    SDL_Rect clip = { (int)floorf(bounds_x), (int)floorf(y), (int)ceilf(bounds_w), (int)ceilf(max_h) };
    if (clip.w <= 0 || clip.h <= 0) return;

    (void)SDL_SetRenderClipRect(r, &clip);
    SDL_FRect dst = { gx, gy, draw_w, draw_h };
    SDL_SetTextureColorMod(re->texture, color.r, color.g, color.b);
    SDL_SetTextureAlphaMod(re->texture, color.a);
    SDL_RenderTexture(r, re->texture, NULL, &dst);
    SDL_SetTextureAlphaMod(re->texture, 255);
    (void)SDL_SetRenderClipRect(r, NULL);
}

static void draw_linux_win_button_symbol(SDL_Renderer *r,
                                         int idx,
                                         bool maximized,
                                         float cx,
                                         float cy,
                                         float scale,
                                         SDL_Color col)
{
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
    float thick = roundf(1.3f * scale);
    if (thick < 1.2f) thick = 1.2f;

    if (idx == TERM_TL_CLOSE) {
        float arm = roundf(4.2f * scale);
        int passes = scale >= 1.4f ? 2 : 1;
        for (int d = 0; d < passes; d++) {
            float off = (float)d * 0.6f - (passes > 1 ? 0.3f : 0.0f);
            (void)SDL_RenderLine(r, cx - arm + off, cy - arm, cx + arm + off, cy + arm);
            (void)SDL_RenderLine(r, cx + arm + off, cy - arm, cx - arm + off, cy + arm);
        }
    } else if (idx == TERM_TL_MINIMIZE) {
        float w = roundf(9.0f * scale);
        SDL_FRect hbar = { floorf(cx - w * 0.5f), floorf(cy + 2.0f * scale), w, thick };
        SDL_RenderFillRect(r, &hbar);
    } else if (idx == TERM_TL_MAXIMIZE) {
        if (maximized) {
            /* Restore icon: overlapping clean squares */
            float sz = roundf(7.0f * scale);
            float off = roundf(2.0f * scale);
            SDL_FRect back = { floorf(cx - sz * 0.5f + off * 0.5f),
                               floorf(cy - sz * 0.5f - off * 0.5f), sz, sz };
            SDL_FRect front = { floorf(cx - sz * 0.5f - off * 0.5f),
                                floorf(cy - sz * 0.5f + off * 0.5f), sz, sz };
            ui_draw_rounded_border(r, back, 1.5f * scale, thick, col);
            ui_draw_rounded_border(r, front, 1.5f * scale, thick, col);
        } else {
            float sz = roundf(8.5f * scale);
            SDL_FRect sq = { floorf(cx - sz * 0.5f), floorf(cy - sz * 0.5f), sz, sz };
            ui_draw_rounded_border(r, sq, 1.5f * scale, thick, col);
        }
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static void draw_tab_bar(SDL_Renderer *r,
                         const TermWindow *win,
                         TermFont *font,
                         const TermWorkspace *ws,
                         const TerminalAppConfig *cfg,
                         const TermRenderOverlays *overlays,
                         int px_w,
                         int tab_bar_h,
                         float scale)
{
    if (tab_bar_h <= 0 || ws->tab_count <= 0) return;

    TermTabBarLayout lay;
    workspace_tab_bar_layout_ex(ws, cfg, px_w, tab_bar_h, scale, &lay);

    SDL_Color bar_bg = term_cfg_color(cfg->tab_bg, 0xFF);
    SDL_Color act_bg = term_cfg_color(cfg->tab_active_bg, 0xFF);
    SDL_Color accent = term_cfg_color(cfg->accent, 0xFF);
    SDL_Color fg_col = term_cfg_color(cfg->fg, 0xFF);
    SDL_Color sep_col = term_cfg_color(cfg->pane_border, 0xFF);
    SDL_Color dim_fg = dim_color(fg_col, bar_bg);
    bool dark = is_dark_color(bar_bg);

    SDL_FRect bar = { 0.0f, 0.0f, (float)px_w, (float)tab_bar_h };
    SDL_SetRenderDrawColor(r, bar_bg.r, bar_bg.g, bar_bg.b, 0xFF);
    SDL_RenderFillRect(r, &bar);

    int hover_close = overlays ? overlays->hover_tab_close_idx : -1;
    int hover_tab = overlays ? overlays->hover_tab_idx : -1;
    bool hover_plus = overlays && overlays->hover_tab_plus;
    int hover_tl_idx = overlays ? overlays->hover_tl_idx : TERM_TL_NONE;
    bool dragging = overlays && overlays->tab_drag_active;
    int drag_idx = overlays ? overlays->dragging_tab_idx : -1;

    if (lay.integrated) {
        bool focused = !win || win->focused;
        bool maximized = win && window_is_maximized(win);

        /* Sleek native Linux/GNOME monochrome window controls on the right */
        for (int i = 0; i < 3; i++) {
            SDL_Rect tr = lay.tl_rects[i];
            if (tr.w <= 0 || tr.h <= 0) continue;
            float cx = (float)tr.x + (float)tr.w * 0.5f;
            float cy = (float)tr.y + (float)tr.h * 0.5f;
            float rad = (float)tr.w * 0.5f;
            bool is_hov = (hover_tl_idx == i);

            SDL_Color bg_fill;
            SDL_Color sym_col;
            if (is_hov && i == TERM_TL_CLOSE) {
                bg_fill = (SDL_Color){ 0xD9, 0x44, 0x4B, 0xE6 };
                sym_col = (SDL_Color){ 0xFF, 0xFF, 0xFF, 0xFF };
            } else if (is_hov) {
                bg_fill = dark ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x22 }
                               : (SDL_Color){ 0x00, 0x00, 0x00, 0x16 };
                sym_col = fg_col;
            } else {
                bg_fill = dark ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x0E }
                               : (SDL_Color){ 0x00, 0x00, 0x00, 0x0A };
                sym_col = focused ? dim_fg : dim_color(dim_fg, bar_bg);
            }
            ui_draw_circle(r, cx, cy, rad, bg_fill);
            draw_linux_win_button_symbol(r, i, maximized, cx, cy, scale, sym_col);
        }

        if (lay.tab_count > 0) {
            float pill_r = 7.0f * scale;
            float bw = roundf(scale);
            if (bw < 1.0f) bw = 1.0f;
            float pad = roundf(10.0f * scale);

            for (int i = 0; i < lay.tab_count; i++) {
                SDL_Rect tr = lay.tab_rects[i];
                bool active = (i == ws->active_tab);
                bool is_dragged = dragging && (i == drag_idx);
                bool is_hovered = (i == hover_tab);
                SDL_FRect pf = { (float)tr.x, (float)tr.y, (float)tr.w, (float)tr.h };

                if (active || is_dragged) {
                    ui_draw_rounded_rect(r, pf, pill_r, act_bg);
                    SDL_Color edge = is_dragged
                                         ? (SDL_Color){ accent.r, accent.g, accent.b, 0xE0 }
                                         : (dark ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x1A }
                                                 : (SDL_Color){ 0x00, 0x00, 0x00, 0x14 });
                    ui_draw_rounded_border(r, pf, pill_r, bw, edge);
                    float ind_w = pf.w * 0.38f;
                    if (ind_w > 32.0f * scale) ind_w = 32.0f * scale;
                    if (ind_w > pf.w - 12.0f * scale) ind_w = pf.w - 12.0f * scale;
                    if (ind_w >= 8.0f) {
                        SDL_FRect ind = {
                            pf.x + (pf.w - ind_w) * 0.5f,
                            pf.y + pf.h - 2.2f * scale,
                            ind_w,
                            2.0f * scale
                        };
                        ui_draw_rounded_rect(r, ind, 1.0f * scale, accent);
                    }
                } else if (is_hovered) {
                    SDL_Color hov = dark
                                        ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x12 }
                                        : (SDL_Color){ 0x00, 0x00, 0x00, 0x0C };
                    ui_draw_rounded_rect(r, pf, pill_r, hov);
                }

                char fallback[32];
                const char *title = workspace_tab_title(ws, i, fallback, sizeof(fallback));
                char short_title[68];
                utf8_copy_prefix(short_title, sizeof(short_title), title, 64);
                bool tab_zoomed = (ws->tabs[i].zoomed_pane != NULL && ws->tabs[i].pane_count > 1);
                char label[104];
                snprintf(label, sizeof(label), "%s%s", short_title,
                         tab_zoomed ? " [ZOOM]" : "");

                SDL_Rect cr = lay.close_rects[i];
                float text_right = (cr.w > 0) ? ((float)cr.x - 4.0f * scale)
                                              : ((float)(tr.x + tr.w) - pad);
                float text_left = (float)tr.x + pad;
                float text_w = text_right - text_left;
                if (text_w > 8.0f) {
                    SDL_Color tc = active ? fg_col : (is_hovered ? fg_col : dim_fg);
                    if (!focused) tc.a = active ? 0xC0 : 0x88;
                    draw_shaped_text(r, font, label, active ? TERM_FONT_STYLE_BOLD : 0,
                                     text_left, (float)tr.y, text_w, (float)tr.h - 1.0f * scale,
                                     tc, false);
                }

                if (cr.w > 0 && cr.h > 0 && (active || is_hovered || i == hover_close)) {
                    if (i == hover_close) {
                        float cx = (float)cr.x + (float)cr.w * 0.5f;
                        float cy = (float)cr.y + (float)cr.h * 0.5f;
                        SDL_Color hc = dark
                                           ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x26 }
                                           : (SDL_Color){ 0x00, 0x00, 0x00, 0x18 };
                        ui_draw_circle(r, cx, cy, (float)cr.w * 0.5f, hc);
                    }
                    SDL_Color ic = (i == hover_close) ? fg_col : dim_fg;
                    draw_close_icon(r, cr, ic, scale);
                }
            }
        } else if (lay.title_rect.w > 24) {
            const char *title = (win && win->title[0] != '\0') ? win->title : "Native Terminal";
            char short_title[128];
            utf8_copy_prefix(short_title, sizeof(short_title), title, 120);
            SDL_Color tc = fg_col;
            tc.a = focused ? 0xD8 : 0x78;
            draw_shaped_text_centered(r, font, short_title, TERM_FONT_STYLE_BOLD,
                                      (float)lay.title_rect.x, (float)lay.title_rect.w,
                                      (float)px_w, 0.0f, (float)tab_bar_h, tc);
        }

        /* Sleek rounded '+' new-tab button on the right */
        SDL_Rect pr = lay.plus_rect;
        if (pr.w > 0 && pr.h > 0) {
            bool can_add = ws->tab_count < TERM_MAX_TABS;
            SDL_FRect pf = { (float)pr.x, (float)pr.y, (float)pr.w, (float)pr.h };
            if (hover_plus && can_add) {
                SDL_Color hf = dark
                                   ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x1C }
                                   : (SDL_Color){ 0x00, 0x00, 0x00, 0x12 };
                ui_draw_rounded_rect(r, pf, 6.5f * scale, hf);
            }
            SDL_Color pc = !can_add ? dim_color(dim_fg, bar_bg)
                                    : (hover_plus ? accent : (focused ? dim_fg : dim_color(dim_fg, bar_bg)));
            draw_plus_icon(r, pr, pc, scale);
        }

        /* Subtle translucent 1px bottom separator */
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_Color bsep = dark
                             ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x14 }
                             : (SDL_Color){ 0x00, 0x00, 0x00, 0x18 };
        SDL_SetRenderDrawColor(r, bsep.r, bsep.g, bsep.b, bsep.a);
        SDL_FRect bot = { 0.0f, (float)tab_bar_h - 1.0f, (float)px_w, 1.0f };
        SDL_RenderFillRect(r, &bot);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        return;
    }

    /* Classic OS native titlebar mode: flat full-width tab strip */
    float accent_h = roundf(2.0f * scale);
    if (accent_h < 2.0f) accent_h = 2.0f;
    float pad = roundf(8.0f * scale);

    for (int i = 0; i < lay.tab_count; i++) {
        SDL_Rect tr = lay.tab_rects[i];
        bool active = (i == ws->active_tab);
        bool is_dragged = dragging && (i == drag_idx);

        if (active || is_dragged) {
            SDL_FRect af = { (float)tr.x, 0.0f, (float)tr.w, (float)tab_bar_h };
            SDL_SetRenderDrawColor(r, act_bg.r, act_bg.g, act_bg.b, 0xFF);
            SDL_RenderFillRect(r, &af);
            SDL_FRect line = { (float)tr.x, (float)tab_bar_h - accent_h, (float)tr.w, accent_h };
            SDL_SetRenderDrawColor(r, accent.r, accent.g, accent.b, 0xFF);
            SDL_RenderFillRect(r, &line);
            if (is_dragged) {
                SDL_FRect top = { (float)tr.x, 0.0f, (float)tr.w, accent_h };
                SDL_RenderFillRect(r, &top);
            }
        }
        if (i > 0) {
            SDL_FRect sep = { (float)tr.x, 0.0f, 1.0f, (float)tab_bar_h };
            SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, 0xFF);
            SDL_RenderFillRect(r, &sep);
        }

        char fallback[32];
        const char *title = workspace_tab_title(ws, i, fallback, sizeof(fallback));
        char short_title[68];
        utf8_copy_prefix(short_title, sizeof(short_title), title, 64);
        bool tab_zoomed = (ws->tabs[i].zoomed_pane != NULL && ws->tabs[i].pane_count > 1);
        char label[104];
        snprintf(label, sizeof(label), "%d: %s%s", i + 1, short_title,
                 tab_zoomed ? " [ZOOM]" : "");

        SDL_Rect cr = lay.close_rects[i];
        float text_right = (cr.w > 0) ? ((float)cr.x - 4.0f * scale) : ((float)(tr.x + tr.w) - pad);
        float text_left = (float)tr.x + pad;
        float text_w = text_right - text_left;

        if (text_w > 8.0f) {
            SDL_Color tc = active ? fg_col : dim_fg;
            draw_shaped_text(r, font, label, active ? TERM_FONT_STYLE_BOLD : 0,
                             text_left, 0.0f, text_w, (float)tab_bar_h - accent_h * 0.5f,
                             tc, false);
        }

        if (cr.w > 0 && cr.h > 0) {
            if (i == hover_close) {
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
                SDL_FRect hb = { (float)cr.x, (float)cr.y, (float)cr.w, (float)cr.h };
                SDL_SetRenderDrawColor(r, fg_col.r, fg_col.g, fg_col.b, 0x30);
                SDL_RenderFillRect(r, &hb);
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
            }
            SDL_Color ic = (i == hover_close) ? fg_col : (active ? dim_fg : dim_color(dim_fg, bar_bg));
            draw_close_icon(r, cr, ic, scale);
        }
    }

    /* '+' New Tab button on the right edge */
    SDL_Rect pr = lay.plus_rect;
    if (pr.w > 0 && pr.h > 0) {
        SDL_FRect sep = { (float)pr.x, 0.0f, 1.0f, (float)tab_bar_h };
        SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, 0xFF);
        SDL_RenderFillRect(r, &sep);

        bool can_add = ws->tab_count < TERM_MAX_TABS;
        if (hover_plus && can_add) {
            SDL_FRect hf = { (float)pr.x + 1.0f, 0.0f, (float)pr.w - 1.0f, (float)tab_bar_h };
            SDL_SetRenderDrawColor(r, act_bg.r, act_bg.g, act_bg.b, 0xFF);
            SDL_RenderFillRect(r, &hf);
        }
        SDL_Color pc = !can_add ? dim_color(dim_fg, bar_bg) : (hover_plus ? accent : fg_col);
        draw_plus_icon(r, pr, pc, scale);
    }

    SDL_FRect bot = { 0.0f, (float)tab_bar_h - 1.0f, (float)px_w, 1.0f };
    SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, 0xFF);
    SDL_RenderFillRect(r, &bot);
}

/* --------------------------------------------------------------------------
 * Floating macOS-style rounded search bar overlay (Ctrl+Shift+F)
 * -------------------------------------------------------------------------- */

static void draw_search_bar(SDL_Renderer *r,
                            TermFont *font,
                            const TerminalAppConfig *cfg,
                            const TermSearchState *search,
                            int px_w,
                            int tab_bar_h,
                            float scale)
{
    if (!search || !search->active) return;
    float bar_h = roundf((float)TERM_SEARCH_BAR_LOGICAL_H * scale);
    if (bar_h < 28.0f) bar_h = 28.0f;
    float margin = roundf(12.0f * scale);
    float bar_w = roundf(360.0f * scale);
    float max_w = (float)px_w - 2.0f * margin;
    if (bar_w > max_w) bar_w = max_w;
    if (bar_w < 160.0f) return;

    float bar_x = (float)px_w - bar_w - margin;
    float bar_y = (float)tab_bar_h + margin;
    float rad = 10.0f * scale;
    float bw = roundf(scale);
    if (bw < 1.0f) bw = 1.0f;

    SDL_Color bg = term_cfg_color(cfg->tab_active_bg, 0xEC);
    SDL_Color accent = term_cfg_color(cfg->accent, 0xE8);
    SDL_Color fg = term_cfg_color(cfg->fg, 0xFF);
    SDL_Color muted = dim_color(fg, bg);
    SDL_Color border = (search->match_count > 0)
                           ? accent
                           : (is_dark_color(bg) ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x26 }
                                                : (SDL_Color){ 0x00, 0x00, 0x00, 0x22 });

    SDL_FRect box = { bar_x, bar_y, bar_w, bar_h };
    ui_draw_soft_shadow(r, box, rad, 10.0f * scale, 90);
    ui_draw_rounded_rect(r, box, rad, bg);
    ui_draw_rounded_border(r, box, rad, bw, border);

    float pad = roundf(12.0f * scale);
    float count_w = roundf(74.0f * scale);
    char label[300];
    if (search->query_len > 0) {
        snprintf(label, sizeof(label), "Find: %s_", search->query);
    } else {
        snprintf(label, sizeof(label), "Find…");
    }
    draw_shaped_text(r, font, label, 0, bar_x + pad, bar_y,
                     bar_w - 2.0f * pad - count_w, bar_h,
                     search->query_len > 0 ? fg : muted, false);

    if (search->query_len > 0) {
        char cnt[48];
        if (search->match_count > 0) {
            snprintf(cnt, sizeof(cnt), "%d/%zu", search->current_idx + 1, search->match_count);
        } else {
            snprintf(cnt, sizeof(cnt), "0/0");
        }
        draw_shaped_text(r, font, cnt, TERM_FONT_STYLE_BOLD,
                         bar_x + bar_w - pad - count_w, bar_y, count_w, bar_h,
                         search->match_count > 0 ? accent : muted, true);
    }
}

/* --------------------------------------------------------------------------
 * Tactile floating glass toast pill
 * -------------------------------------------------------------------------- */

static void draw_toast(SDL_Renderer *r,
                       TermFont *font,
                       const TerminalAppConfig *cfg,
                       const TermRenderOverlays *overlays,
                       int px_w,
                       int px_h,
                       float scale)
{
    if (!overlays || !overlays->toast_active || !overlays->toast_text ||
        overlays->toast_text[0] == '\0' || overlays->toast_alpha <= 0.01f || !font) {
        return;
    }
    float alpha = overlays->toast_alpha;
    if (alpha > 1.0f) alpha = 1.0f;

    float margin = roundf(16.0f * scale);
    float pad_x = roundf(14.0f * scale);
    float dot_r = 3.5f * scale;
    float dot_gap = roundf(9.0f * scale);
    float toast_h = roundf(34.0f * scale);
    if (toast_h < 28.0f) toast_h = 28.0f;

    size_t tlen = strlen(overlays->toast_text);
    const TermRunEntry *re = font_get_shaped_run(font, overlays->toast_text, tlen,
                                                 TERM_FONT_STYLE_BOLD,
                                                 utf8_has_arabic_rtl(overlays->toast_text, tlen));
    float text_w = (re && !re->empty) ? (float)re->tex_w : ((float)tlen * (float)font->cell_w);
    float toast_w = pad_x * 2.0f + dot_r * 2.0f + dot_gap + text_w;
    float max_w = (float)px_w - 2.0f * margin;
    if (toast_w > max_w) toast_w = max_w;
    if (toast_w < 80.0f * scale) toast_w = 80.0f * scale;

    float tx = (float)px_w - toast_w - margin;
    float ty = (float)px_h - toast_h - margin + overlays->toast_slide_px * scale;
    float rad = 10.0f * scale;
    float bw = roundf(scale);
    if (bw < 1.0f) bw = 1.0f;

    SDL_Color base_bg = term_cfg_color(cfg->tab_active_bg, 0xFF);
    bool dark = is_dark_color(base_bg);
    SDL_Color bg = {
        base_bg.r, base_bg.g, base_bg.b,
        (uint8_t)lroundf(alpha * 238.0f)
    };
    SDL_Color acc = term_cfg_color(overlays->toast_accent_rgb,
                                   (uint8_t)lroundf(alpha * 255.0f));
    SDL_Color border = dark
                           ? (SDL_Color){ acc.r, acc.g, acc.b, (uint8_t)lroundf(alpha * 110.0f) }
                           : (SDL_Color){ acc.r, acc.g, acc.b, (uint8_t)lroundf(alpha * 140.0f) };
    SDL_Color fg = term_cfg_color(cfg->fg, (uint8_t)lroundf(alpha * 255.0f));

    SDL_FRect box = { tx, ty, toast_w, toast_h };
    ui_draw_soft_shadow(r, box, rad, 10.0f * scale, (uint8_t)lroundf(alpha * 95.0f));
    ui_draw_rounded_rect(r, box, rad, bg);
    ui_draw_rounded_border(r, box, rad, bw, border);

    ui_draw_circle(r, tx + pad_x + dot_r, ty + toast_h * 0.5f, dot_r, acc);
    float text_x = tx + pad_x + dot_r * 2.0f + dot_gap;
    float avail_w = toast_w - (pad_x * 2.0f + dot_r * 2.0f + dot_gap);
    draw_shaped_text(r, font, overlays->toast_text, TERM_FONT_STYLE_BOLD,
                     text_x, ty, avail_w, toast_h, fg, false);
}

/* --------------------------------------------------------------------------
 * Built-in Terminal Inspector HUD (Ctrl+Shift+I)
 * -------------------------------------------------------------------------- */

static void draw_inspector_hud(SDL_Renderer *r,
                               TermFont *font,
                               const TermPane *pane,
                               const TerminalAppConfig *cfg,
                               int px_w,
                               int px_h,
                               int tab_bar_h,
                               const TermSearchState *search,
                               float scale)
{
    if (!pane || !pane->term || !font || !cfg) return;
    const TerminalScreen *scr = terminal_screen(pane->term);
    if (!scr) return;

    int top_offset = 0;
    if (search && search->active) {
        int search_h = (int)lroundf((float)TERM_SEARCH_BAR_LOGICAL_H * scale);
        if (search_h < 28) search_h = 28;
        top_offset = search_h + (int)lroundf(12.0f * scale);
    }

    int panel_w = (int)lroundf(370.0f * scale);
    int max_w = (int)((float)px_w * 0.48f);
    if (panel_w > max_w) panel_w = max_w;
    if (panel_w < 180) return;

    int avail_h = px_h - tab_bar_h - top_offset;
    if (avail_h < 80) return;

    float margin = roundf(12.0f * scale);
    float pad_x = roundf(14.0f * scale);
    float pad_y = roundf(12.0f * scale);
    float row_h = roundf(20.0f * scale);
    if (row_h < 16.0f) row_h = 16.0f;

    float panel_x = (float)(px_w - panel_w) - margin;
    if (panel_x < margin) panel_x = margin;
    float panel_y = (float)(tab_bar_h + top_offset) + margin;
    float panel_h = row_h * 13.2f + 2.0f * pad_y;
    if (panel_h > (float)avail_h - 2.0f * margin) {
        panel_h = (float)avail_h - 2.0f * margin;
    }

    SDL_Color bg = { 16, 18, 24, 232 };
    SDL_Color accent = term_cfg_color(cfg->accent, 0xFF);
    SDL_Color border = { accent.r, accent.g, accent.b, 0x90 };
    SDL_Color fg = { 232, 236, 244, 255 };
    SDL_Color muted = { 150, 160, 178, 255 };

    float rad = 10.0f * scale;
    float bw = roundf(scale);
    if (bw < 1.0f) bw = 1.0f;

    SDL_FRect box = { panel_x, panel_y, (float)panel_w, panel_h };
    ui_draw_soft_shadow(r, box, rad, 12.0f * scale, 110);
    ui_draw_rounded_rect(r, box, rad, bg);
    ui_draw_rounded_border(r, box, rad, bw, border);

    float tx = panel_x + pad_x;
    float tw = (float)panel_w - 2.0f * pad_x;
    float y = panel_y + pad_y;
    float bottom = panel_y + panel_h - pad_y;

    draw_shaped_text(r, font, "TERMINAL INSPECTOR", TERM_FONT_STYLE_BOLD,
                     tx, y, tw, row_h, accent, false);
    y += row_h + 2.0f * scale;

    SDL_SetRenderDrawColor(r, border.r, border.g, border.b, 0x80);
    SDL_FRect div = { tx, y, tw, 1.0f };
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderFillRect(r, &div);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    y += 5.0f * scale;

    char modes[192];
    size_t mp = 0;
    modes[0] = '\0';
    if (scr->app_cursor_keys) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "DECCKM ");
    if (scr->cursor_visible && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "DECTCEM ");
    if (scr->alt_screen && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "ALT ");
    if (scr->bracketed_paste && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "BP ");
    if (scr->mouse_mode != TERM_MOUSE_NONE && mp < sizeof(modes)) {
        mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "MOUSE(%d) ", (int)scr->mouse_mode);
    }
    if (scr->mouse_sgr && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "SGR ");
    if (scr->focus_events && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "FOCUS ");
    if (scr->sync_output && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "SYNC ");
    if (scr->grapheme_mode && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "GRAPHEME(?2027) ");
    if (scr->declrm_mode && mp < sizeof(modes)) mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "DECSLRM(?69) ");
    if (terminal_reverse_video(pane->term) && mp < sizeof(modes)) {
        mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "REV ");
    }
    if (scr->kitty_kbd_flags != 0 && mp < sizeof(modes)) {
        mp += (size_t)snprintf(modes + mp, sizeof(modes) - mp, "KITTY_KBD=0x%X", scr->kitty_kbd_flags);
    }
    if (modes[0] == '\0') snprintf(modes, sizeof(modes), "(default)");

    const char *raw_cwd = terminal_cwd(pane->term);
    char cwd_short[64];
    if (raw_cwd && raw_cwd[0] != '\0') {
        utf8_tail_ellipsis(cwd_short, sizeof(cwd_short), raw_cwd, 34);
    } else {
        snprintf(cwd_short, sizeof(cwd_short), "(unset)");
    }

    int sb_count = terminal_scrollback_count(pane->term);
    int total_atlas_px = font->atlas_w > 0 && font->atlas_h > 0
                             ? font->atlas_w * font->atlas_h
                             : TERM_ATLAS_SIZE * TERM_ATLAS_SIZE;
    double atlas_pct = total_atlas_px > 0
                           ? (100.0 * (double)font->atlas_used_px / (double)total_atlas_px)
                           : 0.0;

    const TerminalGraphics *gfx = terminal_graphics(pane->term);
    size_t gfx_imgs = gfx ? gfx_image_count(gfx) : 0;
    size_t gfx_pls = gfx ? gfx_placement_count(gfx) : 0;
    double gfx_kib = gfx ? ((double)gfx_memory_bytes(gfx) / 1024.0) : 0.0;

    uint8_t prog_state = TERM_PROGRESS_NONE, prog_pct = 0;
    terminal_progress(pane->term, &prog_state, &prog_pct);
    char prog_str[64];
    switch (prog_state) {
    case TERM_PROGRESS_NORMAL:        snprintf(prog_str, sizeof(prog_str), "normal (%u%%)", (unsigned)prog_pct); break;
    case TERM_PROGRESS_ERROR:         snprintf(prog_str, sizeof(prog_str), "error (%u%%)", (unsigned)prog_pct); break;
    case TERM_PROGRESS_INDETERMINATE: snprintf(prog_str, sizeof(prog_str), "indeterminate"); break;
    case TERM_PROGRESS_PAUSED:        snprintf(prog_str, sizeof(prog_str), "paused (%u%%)", (unsigned)prog_pct); break;
    case TERM_PROGRESS_NONE:
    default:                          snprintf(prog_str, sizeof(prog_str), "none"); break;
    }

    const char *labels[] = {
        "Grid",
        "Scrollback",
        "Cursor",
        "Modes",
        "CWD",
        "Exit Code",
        "Progress",
        "Theme",
        "Font",
        "GPU Atlas",
        "Kitty Gfx",
        "Bell"
    };
    char vals[12][224];
    snprintf(vals[0], sizeof(vals[0]), "%d x %d", scr->columns, scr->rows);
    snprintf(vals[1], sizeof(vals[1]), "%d / %d  (off %d)", sb_count, pane->scrollback_cap, pane->scrollback_offset);
    snprintf(vals[2], sizeof(vals[2]), "r%d c%d  %s", scr->cursor_row + 1, scr->cursor_col + 1,
             cursor_style_name(scr->cursor_style, cfg));
    snprintf(vals[3], sizeof(vals[3]), "%s", modes);
    snprintf(vals[4], sizeof(vals[4]), "%s", cwd_short);
    snprintf(vals[5], sizeof(vals[5]), "%d%s", scr->last_exit_code,
             scr->command_running ? "  (running)" : "");
    snprintf(vals[6], sizeof(vals[6]), "%s", prog_str);
    snprintf(vals[7], sizeof(vals[7]), "%s", cfg->theme);
    snprintf(vals[8], sizeof(vals[8]), "%.1f pt  scale %.2fx", font->base_pt_size, font->display_scale);
    snprintf(vals[9], sizeof(vals[9]), "%zu px (%.1f%%) g:%llu n:%zu",
             font->atlas_used_px, atlas_pct,
             (unsigned long long)font->atlas_gen, font->cache_count);
    snprintf(vals[10], sizeof(vals[10]), "img:%zu  pl:%zu  %.1f KiB", gfx_imgs, gfx_pls, gfx_kib);
    snprintf(vals[11], sizeof(vals[11]), "%llu  visual:%s",
             (unsigned long long)terminal_bell_count(pane->term),
             cfg->bell_visual ? "on" : "off");

    float lbl_w = roundf(88.0f * scale);
    if (lbl_w > tw * 0.40f) lbl_w = tw * 0.40f;
    for (int i = 0; i < 12 && y + row_h <= bottom + 1.0f; i++) {
        draw_shaped_text(r, font, labels[i], 0, tx, y, lbl_w, row_h, muted, false);
        draw_shaped_text(r, font, vals[i], 0, tx + lbl_w, y, tw - lbl_w, row_h, fg, false);
        y += row_h;
    }
}

/* --------------------------------------------------------------------------
 * Right-click context menu overlay
 * -------------------------------------------------------------------------- */

static void draw_context_menu(SDL_Renderer *r,
                              TermFont *font,
                              const TerminalAppConfig *cfg,
                              const TermContextMenu *menu,
                              float scale)
{
    if (!menu || !menu->open || !font || !cfg) return;

    SDL_Color bg = term_cfg_color(cfg->tab_active_bg, 0xF2);
    SDL_Color border = is_dark_color(bg) ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x24 }
                                         : (SDL_Color){ 0x00, 0x00, 0x00, 0x1E };
    SDL_Color sep_col = is_dark_color(bg) ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x18 }
                                          : (SDL_Color){ 0x00, 0x00, 0x00, 0x16 };
    SDL_Color accent = term_cfg_color(cfg->accent, 0xFF);
    SDL_Color fg = term_cfg_color(cfg->fg, 0xFF);
    SDL_Color hover_fg = contrast_text_for(accent);
    SDL_Color hint_col = dim_color(fg, bg);

    float rad = 10.0f * scale;
    float bw = roundf(scale);
    if (bw < 1.0f) bw = 1.0f;

    SDL_FRect box = {
        (float)menu->x_px,
        (float)menu->y_px,
        (float)menu->width_px,
        (float)menu->height_px
    };
    ui_draw_soft_shadow(r, box, rad, 12.0f * scale, 115);
    ui_draw_rounded_rect(r, box, rad, bg);
    ui_draw_rounded_border(r, box, rad, bw, border);

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

    float pad_x = roundf(12.0f * scale);
    float hint_w = roundf(92.0f * scale);

    for (int i = 0; i < TERM_CTX_MENU_COUNT; i++) {
        SDL_Rect ir = context_menu_item_rect(menu, i);

        /* Draw separator line before grouped sections */
        if (i == 2 || i == 6 || i == 10) {
            float sy = (float)ir.y - (float)menu->sep_h_px * 0.5f;
            SDL_FRect sep = { (float)menu->x_px + 10.0f * scale, sy,
                              (float)menu->width_px - 20.0f * scale, 1.0f };
            SDL_SetRenderDrawColor(r, sep_col.r, sep_col.g, sep_col.b, sep_col.a);
            SDL_RenderFillRect(r, &sep);
        }

        bool hovered = (i == menu->hover_idx);
        if (hovered) {
            SDL_FRect hr = {
                (float)ir.x + 5.0f * scale,
                (float)ir.y + 1.0f,
                (float)ir.w - 10.0f * scale,
                (float)ir.h - 2.0f
            };
            ui_draw_rounded_rect(r, hr, 6.0f * scale, accent);
        }

        SDL_Color tc = hovered ? hover_fg : fg;
        SDL_Color hc = hovered ? hover_fg : hint_col;
        float lx = (float)ir.x + pad_x;
        float lw = (float)ir.w - 2.0f * pad_x;
        if (kContextMenuHints[i][0] != '\0') {
            lw -= hint_w;
        }
        draw_shaped_text(r, font, kContextMenuLabels[i], hovered ? TERM_FONT_STYLE_BOLD : 0,
                         lx, (float)ir.y, lw, (float)ir.h, tc, false);
        if (kContextMenuHints[i][0] != '\0') {
            draw_shaped_text(r, font, kContextMenuHints[i], 0,
                             (float)(ir.x + ir.w) - pad_x - hint_w, (float)ir.y,
                             hint_w, (float)ir.h, hc, true);
        }
    }

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static void draw_pane_subtree(TermRenderState *rs,
                              SDL_Renderer *r,
                              TermFont *font,
                              const TerminalAppConfig *cfg,
                              const TermSearchState *search,
                              const TermRenderOverlays *overlays,
                              TermLayoutNode *node,
                              const TermPane *active_pane,
                              bool is_split,
                              float scale,
                              Uint64 now_ms)
{
    if (!node) return;
    if (node->is_leaf) {
        if (node->pane) {
            draw_pane(rs, r, font, cfg, search, overlays,
                      node->pane, node->pane == active_pane, is_split, scale, now_ms);
        }
        return;
    }
    draw_pane_subtree(rs, r, font, cfg, search, overlays,
                      node->a, active_pane, is_split, scale, now_ms);
    draw_pane_subtree(rs, r, font, cfg, search, overlays,
                      node->b, active_pane, is_split, scale, now_ms);
}

static void draw_zoom_badge(SDL_Renderer *r,
                            TermFont *font,
                            const TerminalAppConfig *cfg,
                            int px_w,
                            int tab_bar_h,
                            float scale)
{
    float bw_rect = roundf(66.0f * scale);
    float bh = roundf(20.0f * scale);
    float pad = roundf(8.0f * scale);
    float x = (float)px_w - bw_rect - pad;
    float y = (float)tab_bar_h + pad;
    if (x < 0.0f) return;

    SDL_Color accent = term_cfg_color(cfg->accent, 0xFF);
    SDL_Color bg = term_cfg_color(cfg->tab_active_bg, 0xE6);
    float rad = 6.0f * scale;
    float bw = roundf(scale);
    if (bw < 1.0f) bw = 1.0f;
    SDL_FRect pill = { x, y, bw_rect, bh };
    ui_draw_soft_shadow(r, pill, rad, 6.0f * scale, 70);
    ui_draw_rounded_rect(r, pill, rad, bg);
    ui_draw_rounded_border(r, pill, rad, bw, accent);

    draw_shaped_text(r, font, "[ZOOM]", TERM_FONT_STYLE_BOLD,
                     x + 4.0f * scale, y, bw_rect - 8.0f * scale, bh, accent, false);
}

void renderer_draw_workspace(TermRenderState *rs,
                             TermWindow *win,
                             TermFont *font,
                             TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             const TermSearchState *search,
                             const TermRenderOverlays *overlays,
                             Uint64 now_ms)
{
    SDL_Renderer *r = win->renderer;
    if (!r || !ws || !cfg) return;

    rs->frame_seq++;

    SDL_Color bg = term_cfg_color(cfg->bg, 0xFF);
    SDL_Color border_bg = term_cfg_color(cfg->pane_border, 0xFF);
    TermTab *tab = workspace_active_tab(ws);
    bool is_zoomed = (tab && tab->zoomed_pane != NULL && tab->pane_count > 1);
    if (tab && tab->active_pane && tab->active_pane->term &&
        (tab->pane_count == 1 || is_zoomed) &&
        terminal_reverse_video(tab->active_pane->term)) {
        bg = term_cfg_color(cfg->fg, 0xFF);
    }

    SDL_Color clear_col = (tab && tab->pane_count > 1 && !is_zoomed) ? border_bg : bg;
    SDL_SetRenderDrawColor(r, clear_col.r, clear_col.g, clear_col.b, 0xFF);
    SDL_RenderClear(r);

    int tab_bar_h = workspace_tab_bar_height(ws, cfg, win->display_scale);
    draw_tab_bar(r, win, font, ws, cfg, overlays, win->px_w, tab_bar_h, win->display_scale);

    if (tab && tab->root) {
        if (is_zoomed) {
            draw_pane(rs, r, font, cfg, search, overlays,
                      tab->zoomed_pane, true, false, win->display_scale, now_ms);
            draw_zoom_badge(r, font, cfg, win->px_w, tab_bar_h, win->display_scale);
        } else {
            draw_pane_subtree(rs, r, font, cfg, search, overlays,
                              tab->root, tab->active_pane, tab->pane_count > 1,
                              win->display_scale, now_ms);
        }
    }

    if (overlays && overlays->inspector_open && tab && tab->active_pane) {
        draw_inspector_hud(r, font, tab->active_pane, cfg,
                           win->px_w, win->px_h, tab_bar_h, search, win->display_scale);
    }

    draw_search_bar(r, font, cfg, search, win->px_w, tab_bar_h, win->display_scale);

    draw_toast(r, font, cfg, overlays, win->px_w, win->px_h, win->display_scale);

    if (overlays && overlays->ctx_menu && overlays->ctx_menu->open) {
        draw_context_menu(r, font, cfg, overlays->ctx_menu, win->display_scale);
    }

    /* Subtle 1px translucent hairline outline around borderless window perimeter */
    if (win->integrated_titlebar && !window_is_maximized(win)) {
        SDL_Color hl = is_dark_color(bg)
                           ? (SDL_Color){ 0xFF, 0xFF, 0xFF, 0x17 }
                           : (SDL_Color){ 0x00, 0x00, 0x00, 0x24 };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, hl.r, hl.g, hl.b, hl.a);
        SDL_FRect top = { 0.0f, 0.0f, (float)win->px_w, 1.0f };
        SDL_FRect bot = { 0.0f, (float)win->px_h - 1.0f, (float)win->px_w, 1.0f };
        SDL_FRect lft = { 0.0f, 0.0f, 1.0f, (float)win->px_h };
        SDL_FRect rgt = { (float)win->px_w - 1.0f, 0.0f, 1.0f, (float)win->px_h };
        SDL_RenderFillRect(r, &top);
        SDL_RenderFillRect(r, &bot);
        SDL_RenderFillRect(r, &lft);
        SDL_RenderFillRect(r, &rgt);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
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
