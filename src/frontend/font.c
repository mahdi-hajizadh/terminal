#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const char *regular;
    const char *bold;
} FontCandidate;

static const FontCandidate kPrimaryCandidates[] = {
    { "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf" },
    { "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSansMono-Bold.ttf" },
    { "/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf",
      "/usr/share/fonts/truetype/ubuntu/UbuntuMono-B.ttf" },
    { "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf" },
    { "/usr/share/fonts/truetype/freefont/FreeMono.ttf",
      "/usr/share/fonts/truetype/freefont/FreeMonoBold.ttf" },
    { "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-Regular.otf",
      "/usr/share/fonts/opentype/urw-base35/NimbusMonoPS-Bold.otf" },
};

static const FontCandidate kFallbackCandidates[] = {
    /* Arabic / Persian */
    { "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Bold.ttf" },
    { "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSansArabic-Bold.ttf" },
    /* Broad Latin / Greek / Cyrillic / box-drawing / arrows / math */
    { "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" },
    /* CJK */
    { "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
      "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc" },
    /* Symbols / box-drawing fallback */
    { "/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf", NULL },
    { "/usr/share/fonts/truetype/noto/NotoSansSymbols-Regular.ttf", NULL },
};

static bool file_readable(const char *path)
{
    return path != NULL && path[0] != '\0' && access(path, R_OK) == 0;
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

static uint32_t hash_key(const TermGlyphKey *k)
{
    uint32_t h = 2166136261u;
    h = (h ^ k->codepoint) * 16777619u;
    h = (h ^ k->combining[0]) * 16777619u;
    h = (h ^ k->combining[1]) * 16777619u;
    h = (h ^ ((uint32_t)k->bold << 8 | k->width)) * 16777619u;
    return h;
}

static bool keys_equal(const TermGlyphKey *a, const TermGlyphKey *b)
{
    return a->codepoint == b->codepoint &&
           a->combining[0] == b->combining[0] &&
           a->combining[1] == b->combining[1] &&
           a->bold == b->bold &&
           a->width == b->width;
}

static void lru_remove(TermFont *font, TermGlyphEntry *e)
{
    if (e->lru_prev) {
        e->lru_prev->lru_next = e->lru_next;
    } else if (font->lru_head == e) {
        font->lru_head = e->lru_next;
    }
    if (e->lru_next) {
        e->lru_next->lru_prev = e->lru_prev;
    } else if (font->lru_tail == e) {
        font->lru_tail = e->lru_prev;
    }
    e->lru_prev = NULL;
    e->lru_next = NULL;
}

static void lru_push_front(TermFont *font, TermGlyphEntry *e)
{
    e->lru_prev = NULL;
    e->lru_next = font->lru_head;
    if (font->lru_head) {
        font->lru_head->lru_prev = e;
    } else {
        font->lru_tail = e;
    }
    font->lru_head = e;
}

static void evict_tail(TermFont *font)
{
    TermGlyphEntry *victim = font->lru_tail;
    if (!victim) {
        return;
    }
    lru_remove(font, victim);

    uint32_t idx = hash_key(&victim->key) & (TERM_GLYPH_CACHE_BUCKETS - 1u);
    TermGlyphEntry **pp = &font->buckets[idx];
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
    font->cache_count--;
}

void font_clear_cache(TermFont *font)
{
    if (!font) {
        return;
    }
    for (size_t i = 0; i < TERM_GLYPH_CACHE_BUCKETS; i++) {
        TermGlyphEntry *e = font->buckets[i];
        while (e) {
            TermGlyphEntry *next = e->hash_next;
            if (e->texture) {
                SDL_DestroyTexture(e->texture);
            }
            free(e);
            e = next;
        }
        font->buckets[i] = NULL;
    }
    font->lru_head = NULL;
    font->lru_tail = NULL;
    font->cache_count = 0;
}

static void close_fonts(TermFont *font)
{
    if (font->regular) {
        TTF_ClearFallbackFonts(font->regular);
    }
    if (font->bold) {
        TTF_ClearFallbackFonts(font->bold);
    }
    if (font->bold) {
        TTF_CloseFont(font->bold);
        font->bold = NULL;
    }
    if (font->regular) {
        TTF_CloseFont(font->regular);
        font->regular = NULL;
    }
    for (size_t i = 0; i < font->fallback_count_reg; i++) {
        if (font->fallbacks_reg[i]) {
            TTF_CloseFont(font->fallbacks_reg[i]);
            font->fallbacks_reg[i] = NULL;
        }
    }
    for (size_t i = 0; i < font->fallback_count_bold; i++) {
        if (font->fallbacks_bold[i]) {
            TTF_CloseFont(font->fallbacks_bold[i]);
            font->fallbacks_bold[i] = NULL;
        }
    }
    font->fallback_count_reg = 0;
    font->fallback_count_bold = 0;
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

static bool open_fonts_at_scale(TermFont *font, float display_scale)
{
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    float scaled = font->base_pt_size * display_scale;
    if (scaled < 8.0f) {
        scaled = 8.0f;
    }
    if (scaled > 96.0f) {
        scaled = 96.0f;
    }
    int px_pt = (int)lroundf(scaled);

    close_fonts(font);

    font->regular = TTF_OpenFont(font->primary_path, (float)px_pt);
    if (!font->regular) {
        fprintf(stderr, "terminal: failed to open font %s: %s\n",
                font->primary_path, SDL_GetError());
        return false;
    }

    if (font->bold_path[0] != '\0') {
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

    /* Attach fallback fonts for Persian/Arabic, CJK, and symbols/box-drawing */
    for (size_t i = 0; i < sizeof(kFallbackCandidates) / sizeof(kFallbackCandidates[0]); i++) {
        const FontCandidate *cand = &kFallbackCandidates[i];
        if (!file_readable(cand->regular)) {
            continue;
        }
        if (font->fallback_count_reg < sizeof(font->fallbacks_reg) / sizeof(font->fallbacks_reg[0])) {
            TTF_Font *fb = TTF_OpenFont(cand->regular, (float)px_pt);
            if (fb) {
                if (TTF_AddFallbackFont(font->regular, fb)) {
                    font->fallbacks_reg[font->fallback_count_reg++] = fb;
                } else {
                    TTF_CloseFont(fb);
                }
            }
        }
        if (font->bold &&
            font->fallback_count_bold < sizeof(font->fallbacks_bold) / sizeof(font->fallbacks_bold[0])) {
            const char *bpath = (cand->bold && file_readable(cand->bold)) ? cand->bold : cand->regular;
            TTF_Font *fbb = TTF_OpenFont(bpath, (float)px_pt);
            if (fbb) {
                if (TTF_AddFallbackFont(font->bold, fbb)) {
                    font->fallbacks_bold[font->fallback_count_bold++] = fbb;
                } else {
                    TTF_CloseFont(fbb);
                }
            }
        }
    }

    font->display_scale = display_scale;
    font->pixel_pt_size = px_pt;
    compute_metrics(font);
    return true;
}

bool font_init(TermFont *font, SDL_Renderer *renderer, float base_pt, float display_scale)
{
    memset(font, 0, sizeof(*font));
    font->renderer = renderer;
    font->base_pt_size = base_pt > 0.0f ? base_pt : TERM_DEFAULT_FONT_PT;

    bool found = false;
    for (size_t i = 0; i < sizeof(kPrimaryCandidates) / sizeof(kPrimaryCandidates[0]); i++) {
        const FontCandidate *cand = &kPrimaryCandidates[i];
        if (file_readable(cand->regular)) {
            snprintf(font->primary_path, sizeof(font->primary_path), "%s", cand->regular);
            if (cand->bold && file_readable(cand->bold)) {
                snprintf(font->bold_path, sizeof(font->bold_path), "%s", cand->bold);
            }
            found = true;
            break;
        }
    }

    if (!found) {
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
    int new_px = (int)lroundf(font->base_pt_size * display_scale);
    if (new_px < 8) {
        new_px = 8;
    }
    if (new_px > 96) {
        new_px = 96;
    }
    if (new_px == font->pixel_pt_size && fabsf(display_scale - font->display_scale) < 0.01f) {
        return false;
    }

    font_clear_cache(font);
    return open_fonts_at_scale(font, display_scale);
}

void font_destroy(TermFont *font)
{
    if (!font) {
        return;
    }
    font_clear_cache(font);
    close_fonts(font);
    memset(font, 0, sizeof(*font));
}

const TermGlyphEntry *font_get_glyph(TermFont *font,
                                     uint32_t codepoint,
                                     const uint32_t combining[2],
                                     bool bold,
                                     uint8_t width)
{
    if (!font || !font->regular || codepoint == 0 || codepoint == ' ') {
        return NULL;
    }

    TermGlyphKey key;
    key.codepoint = codepoint;
    key.combining[0] = combining ? combining[0] : 0u;
    key.combining[1] = combining ? combining[1] : 0u;
    key.bold = bold ? 1u : 0u;
    key.width = width == 2u ? 2u : 1u;

    uint32_t idx = hash_key(&key) & (TERM_GLYPH_CACHE_BUCKETS - 1u);
    TermGlyphEntry *e = font->buckets[idx];
    while (e) {
        if (keys_equal(&e->key, &key)) {
            if (font->lru_head != e) {
                lru_remove(font, e);
                lru_push_front(font, e);
            }
            return e;
        }
        e = e->hash_next;
    }

    /* Miss: evict if full */
    if (font->cache_count >= TERM_GLYPH_CACHE_CAP) {
        evict_tail(font);
    }

    e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    e->key = key;

    char utf8[16];
    size_t len = encode_utf8(key.codepoint, utf8);
    if (key.combining[0] != 0) {
        len += encode_utf8(key.combining[0], utf8 + len);
    }
    if (key.combining[1] != 0) {
        len += encode_utf8(key.combining[1], utf8 + len);
    }
    utf8[len] = '\0';

    TTF_Font *face = (key.bold && font->bold) ? font->bold : font->regular;
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *surf = TTF_RenderText_Blended(face, utf8, len, white);
    if (surf && surf->w > 0 && surf->h > 0) {
        SDL_Texture *tex = SDL_CreateTextureFromSurface(font->renderer, surf);
        if (tex) {
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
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

    e->hash_next = font->buckets[idx];
    font->buckets[idx] = e;
    lru_push_front(font, e);
    font->cache_count++;
    return e;
}
