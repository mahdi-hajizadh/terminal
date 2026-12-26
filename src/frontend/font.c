#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const char *regular;
    const char *bold;
    const char *italic;
    const char *bold_italic;
} FontCandidate;

static const FontCandidate kPrimaryCandidates[] = {
    { "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Oblique.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-BoldOblique.ttf" },
    { "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSansMono-Bold.ttf",
      NULL, NULL },
    { "/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf",
      "/usr/share/fonts/truetype/ubuntu/UbuntuMono-B.ttf",
      "/usr/share/fonts/truetype/ubuntu/UbuntuMono-RI.ttf",
      "/usr/share/fonts/truetype/ubuntu/UbuntuMono-BI.ttf" },
    { "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationMono-Italic.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationMono-BoldItalic.ttf" },
    { "/usr/share/fonts/truetype/freefont/FreeMono.ttf",
      "/usr/share/fonts/truetype/freefont/FreeMonoBold.ttf",
      "/usr/share/fonts/truetype/freefont/FreeMonoOblique.ttf",
      "/usr/share/fonts/truetype/freefont/FreeMonoBoldOblique.ttf" },
    { "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-Regular.otf",
      "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-Bold.otf",
      "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-Italic.otf",
      "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-BoldItalic.otf" },
};

static const FontCandidate kArabicCandidates[] = {
    { "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Bold.ttf",
      NULL, NULL },
    { "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSansArabic-Bold.ttf",
      NULL, NULL },
    { "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
      NULL, NULL },
};

static const char kEmojiFontPath[] = "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf";

static const FontCandidate kFallbackCandidates[] = {
    { "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Bold.ttf",
      NULL, NULL },
    { "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSansArabic-Bold.ttf",
      NULL, NULL },
    { "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Oblique.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-BoldOblique.ttf" },
    { "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
      "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
      NULL, NULL },
    { "/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf", NULL, NULL, NULL },
    { "/usr/share/fonts/truetype/noto/NotoSansSymbols-Regular.ttf", NULL, NULL, NULL },
};

static bool file_readable(const char *path)
{
    return path != NULL && path[0] != '\0' && access(path, R_OK) == 0;
}

static bool find_nerd_font_path(char *out, size_t cap)
{
    if (!out || cap == 0) {
        return false;
    }
    out[0] = '\0';

    char cand[1024];
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] != '\0') {
        int n = snprintf(cand, sizeof(cand), "%s/fonts/SymbolsNerdFontMono-Regular.ttf", xdg);
        if (n > 0 && (size_t)n < sizeof(cand) && file_readable(cand)) {
            snprintf(out, cap, "%s", cand);
            return true;
        }
    }

    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        static const char *const kHomeRel[] = {
            ".local/share/fonts/SymbolsNerdFontMono-Regular.ttf",
            ".local/share/fonts/SymbolsNerdFont-Regular.ttf",
        };
        for (size_t i = 0; i < sizeof(kHomeRel) / sizeof(kHomeRel[0]); i++) {
            int n = snprintf(cand, sizeof(cand), "%s/%s", home, kHomeRel[i]);
            if (n > 0 && (size_t)n < sizeof(cand) && file_readable(cand)) {
                snprintf(out, cap, "%s", cand);
                return true;
            }
        }
    }

    static const char *const kSysPaths[] = {
        "/usr/share/fonts/truetype/nerd-fonts/SymbolsNerdFontMono-Regular.ttf",
        "/usr/local/share/fonts/SymbolsNerdFontMono-Regular.ttf",
    };
    for (size_t i = 0; i < sizeof(kSysPaths) / sizeof(kSysPaths[0]); i++) {
        if (file_readable(kSysPaths[i])) {
            snprintf(out, cap, "%s", kSysPaths[i]);
            return true;
        }
    }
    return false;
}

static size_t encode_utf8(uint32_t cp, char out[4])
{
    if (cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        cp = 0xFFFDu;
    }
    if (cp <= 0x7Fu) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FFu) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* --------------------------------------------------------------------------
 * Single 2048x2048 shelf-packed GPU glyph atlas
 * -------------------------------------------------------------------------- */

static uint32_t hash_key(const TermGlyphKey *k)
{
    uint32_t h = 2166136261u;
    h = (h ^ k->codepoint) * 16777619u;
    h = (h ^ k->combining[0]) * 16777619u;
    h = (h ^ k->combining[1]) * 16777619u;
    h = (h ^ (((uint32_t)k->style << 8) | k->width)) * 16777619u;
    return h;
}

static bool keys_equal(const TermGlyphKey *a, const TermGlyphKey *b)
{
    return a->codepoint == b->codepoint &&
           a->combining[0] == b->combining[0] &&
           a->combining[1] == b->combining[1] &&
           a->style == b->style &&
           a->width == b->width;
}

static bool ensure_atlas(TermFont *font)
{
    if (font->atlas) {
        return true;
    }
    if (!font->renderer) {
        return false;
    }
    SDL_Texture *tex = SDL_CreateTexture(font->renderer,
                                         SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STREAMING,
                                         TERM_ATLAS_SIZE,
                                         TERM_ATLAS_SIZE);
    if (!tex) {
        return false;
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    (void)SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    font->atlas = tex;
    font->atlas_w = TERM_ATLAS_SIZE;
    font->atlas_h = TERM_ATLAS_SIZE;
    font->atlas_cursor_x = TERM_ATLAS_PAD;
    font->atlas_cursor_y = TERM_ATLAS_PAD;
    font->atlas_shelf_h = 0;
    return true;
}

static void clear_glyph_table(TermFont *font)
{
    for (size_t i = 0; i < TERM_GLYPH_CACHE_BUCKETS; i++) {
        TermGlyphEntry *e = font->buckets[i];
        while (e) {
            TermGlyphEntry *next = e->hash_next;
            free(e);
            e = next;
        }
        font->buckets[i] = NULL;
    }
    font->cache_count = 0;
    font->atlas_cursor_x = TERM_ATLAS_PAD;
    font->atlas_cursor_y = TERM_ATLAS_PAD;
    font->atlas_shelf_h = 0;
    font->atlas_used_px = 0;
}

void font_reset_atlas(TermFont *font)
{
    if (!font) {
        return;
    }
    clear_glyph_table(font);
    font->atlas_gen++;
}

static bool atlas_alloc(TermFont *font, int w, int h, int *out_x, int *out_y)
{
    if (!ensure_atlas(font)) {
        return false;
    }
    if (w <= 0 || h <= 0 ||
        w + 2 * TERM_ATLAS_PAD > font->atlas_w ||
        h + 2 * TERM_ATLAS_PAD > font->atlas_h) {
        return false;
    }
    if (font->atlas_cursor_x + w + TERM_ATLAS_PAD > font->atlas_w) {
        font->atlas_cursor_x = TERM_ATLAS_PAD;
        font->atlas_cursor_y += font->atlas_shelf_h + TERM_ATLAS_PAD;
        font->atlas_shelf_h = 0;
    }
    if (font->atlas_cursor_y + h + TERM_ATLAS_PAD > font->atlas_h) {
        /* Atlas full: flush and start fresh. */
        font_reset_atlas(font);
    }
    *out_x = font->atlas_cursor_x;
    *out_y = font->atlas_cursor_y;
    font->atlas_cursor_x += w + TERM_ATLAS_PAD;
    if (h > font->atlas_shelf_h) {
        font->atlas_shelf_h = h;
    }
    return true;
}

/* --------------------------------------------------------------------------
 * Shaped BiDi/RTL & LTR ligature run LRU cache
 * -------------------------------------------------------------------------- */

static uint64_t hash_run(const char *utf8, size_t len, uint8_t style, uint8_t is_rtl)
{
    uint64_t h = 14695981039346656037ULL;
    h = (h ^ style) * 1099511628211ULL;
    h = (h ^ is_rtl) * 1099511628211ULL;
    for (size_t i = 0; i < len; i++) {
        h = (h ^ (uint8_t)utf8[i]) * 1099511628211ULL;
    }
    return h;
}

static void run_lru_remove(TermFont *font, TermRunEntry *e)
{
    if (e->lru_prev) {
        e->lru_prev->lru_next = e->lru_next;
    } else if (font->run_lru_head == e) {
        font->run_lru_head = e->lru_next;
    }
    if (e->lru_next) {
        e->lru_next->lru_prev = e->lru_prev;
    } else if (font->run_lru_tail == e) {
        font->run_lru_tail = e->lru_prev;
    }
    e->lru_prev = NULL;
    e->lru_next = NULL;
}

static void run_lru_push_front(TermFont *font, TermRunEntry *e)
{
    e->lru_prev = NULL;
    e->lru_next = font->run_lru_head;
    if (font->run_lru_head) {
        font->run_lru_head->lru_prev = e;
    } else {
        font->run_lru_tail = e;
    }
    font->run_lru_head = e;
}

static void run_evict_tail(TermFont *font)
{
    TermRunEntry *victim = font->run_lru_tail;
    if (!victim) {
        return;
    }
    run_lru_remove(font, victim);

    uint32_t idx = (uint32_t)(victim->hash & (TERM_RUN_CACHE_BUCKETS - 1u));
    TermRunEntry **pp = &font->run_buckets[idx];
    while (*pp) {
        if (*pp == victim) {
            *pp = victim->hash_next;
            break;
        }
        pp = &(*pp)->hash_next;
    }

    if (victim->texture) {
        SDL_DestroyTexture(victim->texture);
    }
    free(victim->utf8);
    free(victim);
    font->run_cache_count--;
}

static uint64_t hash_emoji(const char *utf8, size_t len, int px_pt)
{
    uint64_t h = 14695981039346656037ULL;
    h = (h ^ (uint32_t)px_pt) * 1099511628211ULL;
    for (size_t i = 0; i < len; i++) {
        h = (h ^ (uint8_t)utf8[i]) * 1099511628211ULL;
    }
    return h;
}

static void emoji_lru_remove(TermFont *font, TermEmojiEntry *e)
{
    if (e->lru_prev) {
        e->lru_prev->lru_next = e->lru_next;
    } else if (font->emoji_lru_head == e) {
        font->emoji_lru_head = e->lru_next;
    }
    if (e->lru_next) {
        e->lru_next->lru_prev = e->lru_prev;
    } else if (font->emoji_lru_tail == e) {
        font->emoji_lru_tail = e->lru_prev;
    }
    e->lru_prev = NULL;
    e->lru_next = NULL;
}

static void emoji_lru_push_front(TermFont *font, TermEmojiEntry *e)
{
    e->lru_prev = NULL;
    e->lru_next = font->emoji_lru_head;
    if (font->emoji_lru_head) {
        font->emoji_lru_head->lru_prev = e;
    } else {
        font->emoji_lru_tail = e;
    }
    font->emoji_lru_head = e;
}

static void emoji_evict_tail(TermFont *font)
{
    TermEmojiEntry *victim = font->emoji_lru_tail;
    if (!victim) {
        return;
    }
    emoji_lru_remove(font, victim);

    uint32_t idx = (uint32_t)(victim->hash & (TERM_EMOJI_CACHE_BUCKETS - 1u));
    TermEmojiEntry **pp = &font->emoji_buckets[idx];
    while (*pp) {
        if (*pp == victim) {
            *pp = victim->hash_next;
            break;
        }
        pp = &(*pp)->hash_next;
    }

    if (victim->texture) {
        SDL_DestroyTexture(victim->texture);
    }
    free(victim);
    font->emoji_cache_count--;
}

static void clear_emoji_cache(TermFont *font)
{
    for (size_t i = 0; i < TERM_EMOJI_CACHE_BUCKETS; i++) {
        TermEmojiEntry *e = font->emoji_buckets[i];
        while (e) {
            TermEmojiEntry *next = e->hash_next;
            if (e->texture) {
                SDL_DestroyTexture(e->texture);
            }
            free(e);
            e = next;
        }
        font->emoji_buckets[i] = NULL;
    }
    font->emoji_lru_head = NULL;
    font->emoji_lru_tail = NULL;
    font->emoji_cache_count = 0;
}

void font_clear_cache(TermFont *font)
{
    if (!font) {
        return;
    }
    clear_glyph_table(font);
    clear_emoji_cache(font);
    for (size_t i = 0; i < TERM_RUN_CACHE_BUCKETS; i++) {
        TermRunEntry *e = font->run_buckets[i];
        while (e) {
            TermRunEntry *next = e->hash_next;
            if (e->texture) {
                SDL_DestroyTexture(e->texture);
            }
            free(e->utf8);
            free(e);
            e = next;
        }
        font->run_buckets[i] = NULL;
    }
    font->run_lru_head = NULL;
    font->run_lru_tail = NULL;
    font->run_cache_count = 0;
}

static void close_fallback_list(TTF_Font *primary, TTF_Font **fbs, size_t *count)
{
    if (primary) {
        TTF_ClearFallbackFonts(primary);
    }
    for (size_t i = 0; i < *count; i++) {
        if (fbs[i]) {
            TTF_CloseFont(fbs[i]);
            fbs[i] = NULL;
        }
    }
    *count = 0;
}

static void close_fonts(TermFont *font)
{
    close_fallback_list(font->regular, font->fallbacks_reg, &font->fallback_count_reg);
    close_fallback_list(font->bold, font->fallbacks_bold, &font->fallback_count_bold);
    close_fallback_list(font->italic, font->fallbacks_italic, &font->fallback_count_italic);
    close_fallback_list(font->bold_italic, font->fallbacks_bold_italic, &font->fallback_count_bold_italic);
    close_fallback_list(font->arabic_reg, font->arabic_fallbacks_reg, &font->arabic_fb_count_reg);
    close_fallback_list(font->arabic_bold, font->arabic_fallbacks_bold, &font->arabic_fb_count_bold);

    if (font->arabic_bold) { TTF_CloseFont(font->arabic_bold); font->arabic_bold = NULL; }
    if (font->arabic_reg)  { TTF_CloseFont(font->arabic_reg);  font->arabic_reg = NULL; }
    if (font->emoji_face)  { TTF_CloseFont(font->emoji_face);  font->emoji_face = NULL; }
    if (font->bold_italic) { TTF_CloseFont(font->bold_italic); font->bold_italic = NULL; }
    if (font->italic)      { TTF_CloseFont(font->italic);      font->italic = NULL; }
    if (font->bold)        { TTF_CloseFont(font->bold);        font->bold = NULL; }
    if (font->regular)     { TTF_CloseFont(font->regular);     font->regular = NULL; }
}

static void open_emoji_face(TermFont *font, int px_pt)
{
    if (font->emoji_face) {
        TTF_CloseFont(font->emoji_face);
        font->emoji_face = NULL;
    }
    if (!font->color_emoji || !file_readable(kEmojiFontPath)) {
        return;
    }
    font->emoji_face = TTF_OpenFont(kEmojiFontPath, (float)px_pt);
    if (!font->emoji_face) {
        /* Fallback to NotoColorEmoji native CBDT bitmap strike size (109px) */
        font->emoji_face = TTF_OpenFont(kEmojiFontPath, 109.0f);
    }
}

static void attach_fallbacks(TTF_Font *face,
                             TTF_Font **fbs,
                             size_t *count,
                             size_t max_count,
                             int px_pt,
                             uint8_t style)
{
    if (!face) {
        return;
    }
    bool want_bold = (style & TERM_FONT_STYLE_BOLD) != 0;
    bool want_italic = (style & TERM_FONT_STYLE_ITALIC) != 0;

    /* Attach Nerd Font Symbols first so PUA icons (U+E000..U+F8FF and
     * U+F0000..U+FFFFD) resolve consistently without being shadowed by
     * partial PUA coverage in general-purpose fallback fonts. */
    char nerd_path[1024];
    if (*count < max_count && find_nerd_font_path(nerd_path, sizeof(nerd_path))) {
        TTF_Font *fb = TTF_OpenFont(nerd_path, (float)px_pt);
        if (fb) {
            if (TTF_AddFallbackFont(face, fb)) {
                fbs[(*count)++] = fb;
            } else {
                TTF_CloseFont(fb);
            }
        }
    }

    for (size_t i = 0; i < sizeof(kFallbackCandidates) / sizeof(kFallbackCandidates[0]); i++) {
        if (*count >= max_count) {
            break;
        }
        const FontCandidate *cand = &kFallbackCandidates[i];
        const char *path = cand->regular;
        if (want_bold && want_italic && file_readable(cand->bold_italic)) {
            path = cand->bold_italic;
        } else if (want_italic && file_readable(cand->italic)) {
            path = cand->italic;
        } else if (want_bold && file_readable(cand->bold)) {
            path = cand->bold;
        }
        if (!file_readable(path)) {
            continue;
        }
        TTF_Font *fb = TTF_OpenFont(path, (float)px_pt);
        if (fb) {
            if (TTF_AddFallbackFont(face, fb)) {
                fbs[(*count)++] = fb;
            } else {
                TTF_CloseFont(fb);
            }
        }
    }
}

static void attach_arabic_fallbacks(TTF_Font *arabic_face,
                                    TTF_Font **fbs,
                                    size_t *count,
                                    size_t max_count,
                                    int px_pt,
                                    const char *primary_mono,
                                    const char *bold_mono,
                                    bool want_bold)
{
    if (!arabic_face) {
        return;
    }
    const char *extra_paths[3];
    size_t n = 0;
    if (want_bold && file_readable(bold_mono)) {
        extra_paths[n++] = bold_mono;
    } else if (file_readable(primary_mono)) {
        extra_paths[n++] = primary_mono;
    }
    extra_paths[n++] = want_bold ? "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
                                 : "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
    extra_paths[n++] = "/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf";

    for (size_t i = 0; i < n && *count < max_count; i++) {
        if (!file_readable(extra_paths[i])) {
            continue;
        }
        TTF_Font *fb = TTF_OpenFont(extra_paths[i], (float)px_pt);
        if (fb) {
            if (TTF_AddFallbackFont(arabic_face, fb)) {
                fbs[(*count)++] = fb;
            } else {
                TTF_CloseFont(fb);
            }
        }
    }
}

static void compute_metrics(TermFont *font)
{
    int advance = 0;
    if (TTF_GetGlyphMetrics(font->regular, (Uint32)'M', NULL, NULL, NULL, NULL, &advance) &&
        advance > 0) {
        font->cell_w = advance;
    } else {
        int w = 0, h = 0;
        if (TTF_GetStringSize(font->regular, "M", 1, &w, &h) && w > 0) {
            font->cell_w = w;
        } else {
            font->cell_w = (int)lroundf((float)font->pixel_pt_size * 0.6f);
        }
    }
    if (font->cell_w < 1) {
        font->cell_w = 1;
    }

    int line_skip = TTF_GetFontLineSkip(font->regular);
    int font_h = TTF_GetFontHeight(font->regular);
    font->cell_h = line_skip >= font_h ? line_skip : font_h;
    if (font->cell_h < 1) {
        font->cell_h = font->pixel_pt_size > 0 ? font->pixel_pt_size : 16;
    }
    font->ascent = TTF_GetFontAscent(font->regular);
}

static int compute_px_pt(float base_pt, float display_scale)
{
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    /* SDL3_ttf sizes fonts at 72 DPI; Linux desktop terminals render at 96 DPI. */
    float scaled = base_pt * (96.0f / 72.0f) * display_scale;
    if (scaled < 8.0f) scaled = 8.0f;
    if (scaled > 128.0f) scaled = 128.0f;
    return (int)lroundf(scaled);
}

static void configure_face_rendering(TTF_Font *face)
{
    if (!face) {
        return;
    }
    TTF_SetFontHinting(face, TTF_HINTING_LIGHT_SUBPIXEL);
}

static bool open_fonts_at_scale(TermFont *font, float display_scale)
{
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    int px_pt = compute_px_pt(font->base_pt_size, display_scale);

    close_fonts(font);

    font->regular = TTF_OpenFont(font->primary_path, (float)px_pt);
    if (!font->regular) {
        fprintf(stderr, "terminal: failed to open font %s: %s\n",
                font->primary_path, SDL_GetError());
        return false;
    }
    configure_face_rendering(font->regular);

    if (file_readable(font->bold_path)) {
        font->bold = TTF_OpenFont(font->bold_path, (float)px_pt);
        font->bold_is_synthetic = false;
    }
    if (!font->bold) {
        font->bold = TTF_OpenFont(font->primary_path, (float)px_pt);
        if (font->bold) {
            TTF_SetFontStyle(font->bold, TTF_STYLE_BOLD);
            font->bold_is_synthetic = true;
        }
    }
    configure_face_rendering(font->bold);

    if (file_readable(font->italic_path)) {
        font->italic = TTF_OpenFont(font->italic_path, (float)px_pt);
        font->italic_is_synthetic = false;
    }
    if (!font->italic) {
        font->italic = TTF_OpenFont(font->primary_path, (float)px_pt);
        if (font->italic) {
            TTF_SetFontStyle(font->italic, TTF_STYLE_ITALIC);
            font->italic_is_synthetic = true;
        }
    }
    configure_face_rendering(font->italic);

    if (file_readable(font->bold_italic_path)) {
        font->bold_italic = TTF_OpenFont(font->bold_italic_path, (float)px_pt);
        font->bold_italic_is_synthetic = false;
    }
    if (!font->bold_italic) {
        font->bold_italic = TTF_OpenFont(font->primary_path, (float)px_pt);
        if (font->bold_italic) {
            TTF_SetFontStyle(font->bold_italic, TTF_STYLE_BOLD | TTF_STYLE_ITALIC);
            font->bold_italic_is_synthetic = true;
        }
    }
    configure_face_rendering(font->bold_italic);

    attach_fallbacks(font->regular, font->fallbacks_reg, &font->fallback_count_reg,
                     sizeof(font->fallbacks_reg) / sizeof(font->fallbacks_reg[0]),
                     px_pt, 0);
    attach_fallbacks(font->bold, font->fallbacks_bold, &font->fallback_count_bold,
                     sizeof(font->fallbacks_bold) / sizeof(font->fallbacks_bold[0]),
                     px_pt, TERM_FONT_STYLE_BOLD);
    attach_fallbacks(font->italic, font->fallbacks_italic, &font->fallback_count_italic,
                     sizeof(font->fallbacks_italic) / sizeof(font->fallbacks_italic[0]),
                     px_pt, TERM_FONT_STYLE_ITALIC);
    attach_fallbacks(font->bold_italic, font->fallbacks_bold_italic, &font->fallback_count_bold_italic,
                     sizeof(font->fallbacks_bold_italic) / sizeof(font->fallbacks_bold_italic[0]),
                     px_pt, TERM_FONT_STYLE_BOLD | TERM_FONT_STYLE_ITALIC);

    for (size_t i = 0; i < sizeof(kArabicCandidates) / sizeof(kArabicCandidates[0]); i++) {
        const FontCandidate *ac = &kArabicCandidates[i];
        if (file_readable(ac->regular)) {
            font->arabic_reg = TTF_OpenFont(ac->regular, (float)px_pt);
            if (font->arabic_reg) {
                const char *ab = (ac->bold && file_readable(ac->bold)) ? ac->bold : ac->regular;
                font->arabic_bold = TTF_OpenFont(ab, (float)px_pt);
                if (font->arabic_bold && ab == ac->regular) {
                    TTF_SetFontStyle(font->arabic_bold, TTF_STYLE_BOLD);
                }
                attach_arabic_fallbacks(font->arabic_reg,
                                        font->arabic_fallbacks_reg,
                                        &font->arabic_fb_count_reg,
                                        sizeof(font->arabic_fallbacks_reg) / sizeof(font->arabic_fallbacks_reg[0]),
                                        px_pt, font->primary_path, font->bold_path, false);
                attach_arabic_fallbacks(font->arabic_bold,
                                        font->arabic_fallbacks_bold,
                                        &font->arabic_fb_count_bold,
                                        sizeof(font->arabic_fallbacks_bold) / sizeof(font->arabic_fallbacks_bold[0]),
                                        px_pt, font->primary_path, font->bold_path, true);
                break;
            }
        }
    }

    font->display_scale = display_scale;
    font->pixel_pt_size = px_pt;
    open_emoji_face(font, px_pt);
    compute_metrics(font);
    return true;
}

static void resolve_font_paths(TermFont *font, const char *font_path_override)
{
    font->configured_path[0] = '\0';
    font->primary_path[0] = '\0';
    font->bold_path[0] = '\0';
    font->italic_path[0] = '\0';
    font->bold_italic_path[0] = '\0';

    if (font_path_override && font_path_override[0] != '\0') {
        snprintf(font->configured_path, sizeof(font->configured_path), "%s", font_path_override);
        if (file_readable(font_path_override)) {
            snprintf(font->primary_path, sizeof(font->primary_path), "%s", font_path_override);
            /* Prefer user-installed high-craft coding Nerd Fonts (JetBrainsMono, etc.) */
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        static const FontCandidate kUserRelCandidates[] = {
            { ".local/share/fonts/JetBrainsMonoNerdFontMono-Regular.ttf",
              ".local/share/fonts/JetBrainsMonoNerdFontMono-Bold.ttf",
              ".local/share/fonts/JetBrainsMonoNerdFontMono-Italic.ttf",
              ".local/share/fonts/JetBrainsMonoNerdFontMono-BoldItalic.ttf" },
            { ".local/share/fonts/JetBrainsMono-Regular.ttf",
              ".local/share/fonts/JetBrainsMono-Bold.ttf",
              ".local/share/fonts/JetBrainsMono-Italic.ttf",
              ".local/share/fonts/JetBrainsMono-BoldItalic.ttf" },
            { ".local/share/fonts/FiraCodeNerdFontMono-Regular.ttf",
              ".local/share/fonts/FiraCodeNerdFontMono-Bold.ttf",
              NULL, NULL },
        };
        char p_reg[1024], p_bld[1024], p_itl[1024], p_bit[1024];
        for (size_t i = 0; i < sizeof(kUserRelCandidates) / sizeof(kUserRelCandidates[0]); i++) {
            const FontCandidate *c = &kUserRelCandidates[i];
            int n = snprintf(p_reg, sizeof(p_reg), "%s/%s", home, c->regular);
            if (n > 0 && (size_t)n < sizeof(p_reg) && file_readable(p_reg)) {
                snprintf(font->primary_path, sizeof(font->primary_path), "%s", p_reg);
                if (c->bold) {
                    int nb = snprintf(p_bld, sizeof(p_bld), "%s/%s", home, c->bold);
                    if (nb > 0 && (size_t)nb < sizeof(p_bld) && file_readable(p_bld))
                        snprintf(font->bold_path, sizeof(font->bold_path), "%s", p_bld);
                }
                if (c->italic) {
                    int ni = snprintf(p_itl, sizeof(p_itl), "%s/%s", home, c->italic);
                    if (ni > 0 && (size_t)ni < sizeof(p_itl) && file_readable(p_itl))
                        snprintf(font->italic_path, sizeof(font->italic_path), "%s", p_itl);
                }
                if (c->bold_italic) {
                    int nbi = snprintf(p_bit, sizeof(p_bit), "%s/%s", home, c->bold_italic);
                    if (nbi > 0 && (size_t)nbi < sizeof(p_bit) && file_readable(p_bit))
                        snprintf(font->bold_italic_path, sizeof(font->bold_italic_path), "%s", p_bit);
                }
                return;
            }
        }
    }

    for (size_t i = 0; i < sizeof(kPrimaryCandidates) / sizeof(kPrimaryCandidates[0]); i++) {
                const FontCandidate *cand = &kPrimaryCandidates[i];
                if (strcmp(font_path_override, cand->regular) == 0) {
                    if (file_readable(cand->bold)) snprintf(font->bold_path, sizeof(font->bold_path), "%s", cand->bold);
                    if (file_readable(cand->italic)) snprintf(font->italic_path, sizeof(font->italic_path), "%s", cand->italic);
                    if (file_readable(cand->bold_italic)) snprintf(font->bold_italic_path, sizeof(font->bold_italic_path), "%s", cand->bold_italic);
                    break;
                }
            }
            return;
        }
        fprintf(stderr, "terminal: configured font_path '%s' unreadable, falling back to auto-discovery\n",
                font_path_override);
    }

    /* Prefer user-installed high-craft coding Nerd Fonts (JetBrainsMono, etc.) */
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        static const FontCandidate kUserRelCandidates[] = {
            { ".local/share/fonts/JetBrainsMonoNerdFontMono-Regular.ttf",
              ".local/share/fonts/JetBrainsMonoNerdFontMono-Bold.ttf",
              ".local/share/fonts/JetBrainsMonoNerdFontMono-Italic.ttf",
              ".local/share/fonts/JetBrainsMonoNerdFontMono-BoldItalic.ttf" },
            { ".local/share/fonts/JetBrainsMono-Regular.ttf",
              ".local/share/fonts/JetBrainsMono-Bold.ttf",
              ".local/share/fonts/JetBrainsMono-Italic.ttf",
              ".local/share/fonts/JetBrainsMono-BoldItalic.ttf" },
            { ".local/share/fonts/FiraCodeNerdFontMono-Regular.ttf",
              ".local/share/fonts/FiraCodeNerdFontMono-Bold.ttf",
              NULL, NULL },
        };
        char p_reg[1024], p_bld[1024], p_itl[1024], p_bit[1024];
        for (size_t i = 0; i < sizeof(kUserRelCandidates) / sizeof(kUserRelCandidates[0]); i++) {
            const FontCandidate *c = &kUserRelCandidates[i];
            int n = snprintf(p_reg, sizeof(p_reg), "%s/%s", home, c->regular);
            if (n > 0 && (size_t)n < sizeof(p_reg) && file_readable(p_reg)) {
                snprintf(font->primary_path, sizeof(font->primary_path), "%s", p_reg);
                if (c->bold) {
                    int nb = snprintf(p_bld, sizeof(p_bld), "%s/%s", home, c->bold);
                    if (nb > 0 && (size_t)nb < sizeof(p_bld) && file_readable(p_bld))
                        snprintf(font->bold_path, sizeof(font->bold_path), "%s", p_bld);
                }
                if (c->italic) {
                    int ni = snprintf(p_itl, sizeof(p_itl), "%s/%s", home, c->italic);
                    if (ni > 0 && (size_t)ni < sizeof(p_itl) && file_readable(p_itl))
                        snprintf(font->italic_path, sizeof(font->italic_path), "%s", p_itl);
                }
                if (c->bold_italic) {
                    int nbi = snprintf(p_bit, sizeof(p_bit), "%s/%s", home, c->bold_italic);
                    if (nbi > 0 && (size_t)nbi < sizeof(p_bit) && file_readable(p_bit))
                        snprintf(font->bold_italic_path, sizeof(font->bold_italic_path), "%s", p_bit);
                }
                return;
            }
        }
    }

    for (size_t i = 0; i < sizeof(kPrimaryCandidates) / sizeof(kPrimaryCandidates[0]); i++) {
        const FontCandidate *cand = &kPrimaryCandidates[i];
        if (file_readable(cand->regular)) {
            snprintf(font->primary_path, sizeof(font->primary_path), "%s", cand->regular);
            if (file_readable(cand->bold)) snprintf(font->bold_path, sizeof(font->bold_path), "%s", cand->bold);
            if (file_readable(cand->italic)) snprintf(font->italic_path, sizeof(font->italic_path), "%s", cand->italic);
            if (file_readable(cand->bold_italic)) snprintf(font->bold_italic_path, sizeof(font->bold_italic_path), "%s", cand->bold_italic);
            return;
        }
    }
}

bool font_init(TermFont *font,
               SDL_Renderer *renderer,
               const char *font_path_override,
               float base_pt,
               float display_scale)
{
    memset(font, 0, sizeof(*font));
    font->renderer = renderer;
    font->color_emoji = true;
    font->base_pt_size = base_pt > 0.0f ? base_pt : TERM_DEFAULT_FONT_PT;

    resolve_font_paths(font, font_path_override);
    if (font->primary_path[0] == '\0') {
        fprintf(stderr,
                "terminal: error: no installed monospace font found. "
                "Install fonts-dejavu-core, fonts-noto-mono, or fonts-liberation.\n");
        return false;
    }

    return open_fonts_at_scale(font, display_scale);
}

bool font_set_scale(TermFont *font, float display_scale)
{
    if (!font || !font->primary_path[0]) {
        return false;
    }
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    int new_px = compute_px_pt(font->base_pt_size, display_scale);
    if (new_px == font->pixel_pt_size && fabsf(display_scale - font->display_scale) < 0.01f) {
        return false;
    }

    font_clear_cache(font);
    return open_fonts_at_scale(font, display_scale);
}

bool font_set_base_size(TermFont *font, float base_pt)
{
    if (!font || !font->primary_path[0]) {
        return false;
    }
    if (base_pt < TERM_CFG_MIN_FONT_SIZE) base_pt = TERM_CFG_MIN_FONT_SIZE;
    if (base_pt > TERM_CFG_MAX_FONT_SIZE) base_pt = TERM_CFG_MAX_FONT_SIZE;
    if (fabsf(base_pt - font->base_pt_size) < 0.05f) {
        return false;
    }
    font->base_pt_size = base_pt;
    font_clear_cache(font);
    return open_fonts_at_scale(font, font->display_scale);
}

bool font_set_color_emoji(TermFont *font, bool enabled)
{
    if (!font || font->color_emoji == enabled) {
        return false;
    }
    font->color_emoji = enabled;
    clear_emoji_cache(font);
    open_emoji_face(font, font->pixel_pt_size > 0 ? font->pixel_pt_size : (int)TERM_DEFAULT_FONT_PT);
    return true;
}

bool font_reload(TermFont *font, const char *font_path_override, float base_pt, float display_scale)
{
    if (!font) {
        return false;
    }
    const char *ov = font_path_override ? font_path_override : "";
    bool path_changed = strcmp(font->configured_path, ov) != 0;
    bool size_changed = fabsf(font->base_pt_size - base_pt) >= 0.05f;
    bool scale_changed = fabsf(font->display_scale - display_scale) >= 0.01f;
    if (!path_changed && !size_changed && !scale_changed) {
        return false;
    }

    char old_cfg[sizeof(font->configured_path)];
    char old_pri[sizeof(font->primary_path)];
    char old_bld[sizeof(font->bold_path)];
    char old_itl[sizeof(font->italic_path)];
    char old_bit[sizeof(font->bold_italic_path)];
    memcpy(old_cfg, font->configured_path, sizeof(old_cfg));
    memcpy(old_pri, font->primary_path, sizeof(old_pri));
    memcpy(old_bld, font->bold_path, sizeof(old_bld));
    memcpy(old_itl, font->italic_path, sizeof(old_itl));
    memcpy(old_bit, font->bold_italic_path, sizeof(old_bit));
    float old_base_pt = font->base_pt_size;
    float old_scale = font->display_scale;

    if (path_changed) {
        resolve_font_paths(font, ov);
    }
    font->base_pt_size = base_pt > 0.0f ? base_pt : TERM_DEFAULT_FONT_PT;
    font_clear_cache(font);
    if (open_fonts_at_scale(font, display_scale)) {
        return true;
    }

    if (ov[0] != '\0') {
        fprintf(stderr, "terminal: font_reload failed for '%s', falling back to auto-discovery\n", ov);
        resolve_font_paths(font, NULL);
        if (font->primary_path[0] != '\0' && open_fonts_at_scale(font, display_scale)) {
            return true;
        }
    }

    memcpy(font->configured_path, old_cfg, sizeof(old_cfg));
    memcpy(font->primary_path, old_pri, sizeof(old_pri));
    memcpy(font->bold_path, old_bld, sizeof(old_bld));
    memcpy(font->italic_path, old_itl, sizeof(old_itl));
    memcpy(font->bold_italic_path, old_bit, sizeof(old_bit));
    font->base_pt_size = old_base_pt;
    if (font->primary_path[0] != '\0') {
        (void)open_fonts_at_scale(font, old_scale);
    }
    return false;
}

void font_destroy(TermFont *font)
{
    if (!font) {
        return;
    }
    font_clear_cache(font);
    if (font->atlas) {
        SDL_DestroyTexture(font->atlas);
        font->atlas = NULL;
    }
    close_fonts(font);
    memset(font, 0, sizeof(*font));
}

static TTF_Font *pick_face(const TermFont *font, uint8_t style)
{
    bool bold = (style & TERM_FONT_STYLE_BOLD) != 0;
    bool italic = (style & TERM_FONT_STYLE_ITALIC) != 0;
    if (bold && italic && font->bold_italic) return font->bold_italic;
    if (italic && font->italic) return font->italic;
    if (bold && font->bold) return font->bold;
    return font->regular;
}

const TermGlyphEntry *font_get_glyph(TermFont *font,
                                     uint32_t codepoint,
                                     const uint32_t combining[2],
                                     uint8_t style,
                                     uint8_t width)
{
    if (!font || !font->regular || codepoint == 0 || codepoint == ' ') {
        return NULL;
    }

    TermGlyphKey key;
    key.codepoint = codepoint;
    key.combining[0] = combining ? combining[0] : 0u;
    key.combining[1] = combining ? combining[1] : 0u;
    key.style = style & (TERM_FONT_STYLE_BOLD | TERM_FONT_STYLE_ITALIC);
    key.width = width == 2u ? 2u : 1u;

    uint32_t idx = hash_key(&key) & (TERM_GLYPH_CACHE_BUCKETS - 1u);
    TermGlyphEntry *e = font->buckets[idx];
    while (e) {
        if (keys_equal(&e->key, &key)) {
            return e;
        }
        e = e->hash_next;
    }

    if (font->cache_count >= TERM_GLYPH_CACHE_CAP) {
        font_reset_atlas(font);
    }

    char utf8[16];
    size_t len = encode_utf8(key.codepoint, utf8);
    if (key.combining[0] != 0) len += encode_utf8(key.combining[0], utf8 + len);
    if (key.combining[1] != 0) len += encode_utf8(key.combining[1], utf8 + len);
    utf8[len] = '\0';

    TTF_Font *face = pick_face(font, key.style);
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *surf = TTF_RenderText_Blended(face, utf8, len, white);

    int ax = 0, ay = 0;
    int gw = 0, gh = 0;
    bool uploaded = false;
    if (surf && surf->w > 0 && surf->h > 0) {
        SDL_Surface *rgba = surf;
        if (surf->format != SDL_PIXELFORMAT_RGBA32) {
            rgba = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
        }
        if (rgba && atlas_alloc(font, rgba->w, rgba->h, &ax, &ay)) {
            SDL_Rect dst = { ax, ay, rgba->w, rgba->h };
            if (SDL_UpdateTexture(font->atlas, &dst, rgba->pixels, rgba->pitch)) {
                gw = rgba->w;
                gh = rgba->h;
                uploaded = true;
            }
        }
        if (rgba && rgba != surf) {
            SDL_DestroySurface(rgba);
        }
    }
    if (surf) {
        SDL_DestroySurface(surf);
    }

    /* Recompute bucket idx in case atlas_alloc flushed the table */
    idx = hash_key(&key) & (TERM_GLYPH_CACHE_BUCKETS - 1u);
    e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    e->key = key;
    if (uploaded) {
        float inv_w = 1.0f / (float)font->atlas_w;
        float inv_h = 1.0f / (float)font->atlas_h;
        e->u0 = (float)ax * inv_w;
        e->v0 = (float)ay * inv_h;
        e->u1 = (float)(ax + gw) * inv_w;
        e->v1 = (float)(ay + gh) * inv_h;
        e->tex_w = gw;
        e->tex_h = gh;
        e->empty = false;
        font->atlas_used_px += (size_t)gw * (size_t)gh;
    } else {
        e->empty = true;
    }

    e->hash_next = font->buckets[idx];
    font->buckets[idx] = e;
    font->cache_count++;
    return e;
}

const TermRunEntry *font_get_shaped_run(TermFont *font,
                                        const char *utf8,
                                        size_t len,
                                        uint8_t style,
                                        bool is_rtl)
{
    if (!font || !font->regular || !utf8 || len == 0) {
        return NULL;
    }

    uint8_t st = style & (TERM_FONT_STYLE_BOLD | TERM_FONT_STYLE_ITALIC);
    uint8_t rtl_byte = is_rtl ? 1u : 0u;
    uint64_t h = hash_run(utf8, len, st, rtl_byte);
    uint32_t idx = (uint32_t)(h & (TERM_RUN_CACHE_BUCKETS - 1u));

    TermRunEntry *e = font->run_buckets[idx];
    while (e) {
        if (e->hash == h && e->len == len && e->style == st && e->is_rtl == rtl_byte &&
            memcmp(e->utf8, utf8, len) == 0) {
            if (font->run_lru_head != e) {
                run_lru_remove(font, e);
                run_lru_push_front(font, e);
            }
            return e;
        }
        e = e->hash_next;
    }

    if (font->run_cache_count >= TERM_RUN_CACHE_CAP) {
        run_evict_tail(font);
    }

    e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    e->utf8 = malloc(len + 1);
    if (!e->utf8) {
        free(e);
        return NULL;
    }
    memcpy(e->utf8, utf8, len);
    e->utf8[len] = '\0';
    e->len = len;
    e->hash = h;
    e->style = st;
    e->is_rtl = rtl_byte;

    bool bold = (st & TERM_FONT_STYLE_BOLD) != 0;
    bool italic = (st & TERM_FONT_STYLE_ITALIC) != 0;
    TTF_Font *face = NULL;
    if (is_rtl && font->arabic_reg) {
        face = (bold && font->arabic_bold) ? font->arabic_bold : font->arabic_reg;
    } else {
        face = pick_face(font, st);
    }

    TTF_FontStyleFlags orig_style = TTF_GetFontStyle(face);
    bool changed_style = false;
    if (is_rtl && italic && font->arabic_reg && (face == font->arabic_reg || face == font->arabic_bold)) {
        TTF_SetFontStyle(face, orig_style | TTF_STYLE_ITALIC);
        changed_style = true;
    }

    (void)TTF_SetFontDirection(face, is_rtl ? TTF_DIRECTION_RTL : TTF_DIRECTION_LTR);
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *surf = TTF_RenderText_Blended(face, e->utf8, len, white);
    (void)TTF_SetFontDirection(face, TTF_DIRECTION_LTR);
    if (changed_style) {
        TTF_SetFontStyle(face, orig_style);
    }

    if (surf && surf->w > 0 && surf->h > 0) {
        SDL_Texture *tex = SDL_CreateTextureFromSurface(font->renderer, surf);
        if (tex) {
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
            (void)SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
            e->texture = tex;
            e->tex_w = surf->w;
            e->tex_h = surf->h;
            e->empty = false;
        } else {
            e->empty = true;
        }
    } else {
        e->empty = true;
    }
    if (surf) {
        SDL_DestroySurface(surf);
    }

    e->hash_next = font->run_buckets[idx];
    font->run_buckets[idx] = e;
    run_lru_push_front(font, e);
    font->run_cache_count++;
    return e;
}

const TermEmojiEntry *font_get_emoji(TermFont *font,
                                     const char *utf8,
                                     size_t len)
{
    if (!font || !font->emoji_face || !font->renderer || !utf8 || len == 0 ||
        len >= sizeof(((TermEmojiEntry *)0)->utf8)) {
        return NULL;
    }

    /* Decode leading codepoint and verify NotoColorEmoji actually has a glyph
     * so we never render an invisible .notdef square instead of falling back. */
    uint32_t lead_cp = 0;
    const unsigned char *u = (const unsigned char *)utf8;
    if (u[0] < 0x80u) {
        lead_cp = u[0];
    } else if ((u[0] & 0xE0u) == 0xC0u && len >= 2) {
        lead_cp = ((uint32_t)(u[0] & 0x1Fu) << 6) | (uint32_t)(u[1] & 0x3Fu);
    } else if ((u[0] & 0xF0u) == 0xE0u && len >= 3) {
        lead_cp = ((uint32_t)(u[0] & 0x0Fu) << 12) |
                  ((uint32_t)(u[1] & 0x3Fu) << 6) |
                  (uint32_t)(u[2] & 0x3Fu);
    } else if ((u[0] & 0xF8u) == 0xF0u && len >= 4) {
        lead_cp = ((uint32_t)(u[0] & 0x07u) << 18) |
                  ((uint32_t)(u[1] & 0x3Fu) << 12) |
                  ((uint32_t)(u[2] & 0x3Fu) << 6) |
                  (uint32_t)(u[3] & 0x3Fu);
    }
    if (lead_cp == 0 || !TTF_FontHasGlyph(font->emoji_face, lead_cp)) {
        return NULL;
    }

    int px_pt = font->pixel_pt_size;
    uint64_t h = hash_emoji(utf8, len, px_pt);
    uint32_t idx = (uint32_t)(h & (TERM_EMOJI_CACHE_BUCKETS - 1u));

    TermEmojiEntry *e = font->emoji_buckets[idx];
    while (e) {
        if (e->hash == h && e->pixel_pt_size == px_pt && e->len == len &&
            memcmp(e->utf8, utf8, len) == 0) {
            if (font->emoji_lru_head != e) {
                emoji_lru_remove(font, e);
                emoji_lru_push_front(font, e);
            }
            return e;
        }
        e = e->hash_next;
    }

    if (font->emoji_cache_count >= TERM_EMOJI_CACHE_CAP) {
        emoji_evict_tail(font);
    }

    e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    memcpy(e->utf8, utf8, len);
    e->utf8[len] = '\0';
    e->len = len;
    e->hash = h;
    e->pixel_pt_size = px_pt;

    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *surf = TTF_RenderText_Blended(font->emoji_face, e->utf8, len, white);
    if (surf && surf->w > 0 && surf->h > 0) {
        SDL_Texture *tex = SDL_CreateTextureFromSurface(font->renderer, surf);
        if (tex) {
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
            (void)SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
            e->texture = tex;
            e->tex_w = surf->w;
            e->tex_h = surf->h;
            e->empty = false;
        } else {
            e->empty = true;
        }
    } else {
        e->empty = true;
    }
    if (surf) {
        SDL_DestroySurface(surf);
    }

    e->hash_next = font->emoji_buckets[idx];
    font->emoji_buckets[idx] = e;
    emoji_lru_push_front(font, e);
    font->emoji_cache_count++;
    return e;
}
