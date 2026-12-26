#pragma once

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum geometric primitives emitted for any single sprite codepoint. */
#define SPRITE_MAX_RECTS 32
#define SPRITE_MAX_TRIS  32

typedef struct {
    SDL_FRect rect;
    uint8_t alpha; /* 0..255 opacity multiplier (255 = solid) */
} SpriteRect;

typedef struct {
    float x0, y0;
    float x1, y1;
    float x2, y2;
    uint8_t alpha; /* 0..255 opacity multiplier (255 = solid) */
} SpriteTri;

typedef struct {
    SpriteRect rects[SPRITE_MAX_RECTS];
    int rect_count;
    SpriteTri tris[SPRITE_MAX_TRIS];
    int tri_count;
} SpriteGeometry;

/* Returns true if codepoint is a supported geometric sprite:
 *   - Box Drawing:      U+2500..U+257F
 *   - Block Elements:   U+2580..U+259F
 *   - Braille Patterns: U+2800..U+28FF
 *   - Powerline:        U+E0B0..U+E0B3
 */
bool sprite_is_supported(uint32_t codepoint);

/* Pure geometry builder (testable without SDL_Renderer).
 * Computes pixel-aligned rectangles and triangles within cell (x, y, w, h)
 * at DPI scale. Adjacent cells share snapped boundaries (zero 1px seams).
 * Returns true if cp is supported and out was populated; false otherwise. */
bool sprite_build_geometry(uint32_t cp,
                           float x,
                           float y,
                           float w,
                           float h,
                           float scale,
                           SpriteGeometry *out);

/* Pure rectangle convenience helper (testable without SDL_Renderer).
 * Copies up to max_rects rectangles from sprite_build_geometry() into
 * out_rects and returns the count written (0 if unsupported or triangle-only). */
int sprite_build_rects(uint32_t cp,
                       float x,
                       float y,
                       float w,
                       float h,
                       float scale,
                       SDL_FRect *out_rects,
                       int max_rects);

/* Draw a supported geometric sprite into ren within cell_rect using fg color
 * and DPI scale. Returns true if drawn, false if cp is not a sprite (caller
 * should fall back to font/atlas rendering). */
bool sprite_draw(SDL_Renderer *ren,
                 uint32_t cp,
                 SDL_FRect cell_rect,
                 SDL_Color fg,
                 float scale);

#ifdef __cplusplus
}
#endif
