#pragma once

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Motion physics & timing constants (120Hz frame-rate-independent)
 * -------------------------------------------------------------------------- */

#define MOTION_CURSOR_STIFFNESS       28.0f
#define MOTION_SCROLL_STIFFNESS       20.0f
#define MOTION_EPSILON_PX             0.25f
#define MOTION_MAX_DT_SEC             0.05f
#define MOTION_SCROLLBAR_HOLD_MS      750u
#define MOTION_SCROLLBAR_FADE_MS      350.0f
#define MOTION_SCROLLBAR_EPSILON      0.005f
#define MOTION_TOAST_TEXT_CAP         96u
#define MOTION_TOAST_SLIDE_IN_MS      160u
#define MOTION_TOAST_FADE_OUT_MS      260u

/* --------------------------------------------------------------------------
 * Smooth Cursor Glide
 * -------------------------------------------------------------------------- */

typedef struct {
    float x;
    float y;
    float target_x;
    float target_y;
    bool initialized;
    bool active;
} TermSmoothCursor;

void motion_cursor_reset(TermSmoothCursor *c);
void motion_cursor_set_target(TermSmoothCursor *c, float tx, float ty, bool snap);
bool motion_cursor_step(TermSmoothCursor *c, float dt_sec);

/* --------------------------------------------------------------------------
 * Silky Sub-Pixel Momentum Scroll + Overlay Scrollbar
 * -------------------------------------------------------------------------- */

typedef struct {
    float px_cur;
    float px_target;
    float scrollbar_alpha;
    Uint64 last_scroll_ms;
    bool active;
} TermSmoothScroll;

void motion_scroll_reset(TermSmoothScroll *s);
void motion_scroll_add_delta(TermSmoothScroll *s, float delta_px, float max_px, Uint64 now_ms);
void motion_scroll_set_target(TermSmoothScroll *s, float target_px, float max_px, bool snap, Uint64 now_ms);
void motion_scroll_clamp(TermSmoothScroll *s, float max_px);
bool motion_scroll_step(TermSmoothScroll *s, float dt_sec, Uint64 now_ms);

/* --------------------------------------------------------------------------
 * Tactile Floating Toast
 * -------------------------------------------------------------------------- */

typedef struct {
    char text[MOTION_TOAST_TEXT_CAP];
    uint32_t accent_rgb;
    Uint64 start_ms;
    Uint64 duration_ms;
    bool active;
} TermToast;

void motion_toast_show(TermToast *t,
                       const char *text,
                       uint32_t accent_rgb,
                       Uint64 now_ms,
                       Uint64 duration_ms);
float motion_toast_eval(TermToast *t, Uint64 now_ms, float *out_slide_px);

/* --------------------------------------------------------------------------
 * Anti-Aliased Rounded Vector UI Drawing Primitives (SDL_RenderGeometry)
 * -------------------------------------------------------------------------- */

void ui_draw_rounded_rect(SDL_Renderer *r, SDL_FRect rect, float radius, SDL_Color fill);
void ui_draw_rounded_border(SDL_Renderer *r, SDL_FRect rect, float radius, float thickness, SDL_Color col);
void ui_draw_circle(SDL_Renderer *r, float cx, float cy, float radius, SDL_Color col);
void ui_draw_soft_shadow(SDL_Renderer *r, SDL_FRect rect, float radius, float spread, uint8_t max_alpha);
void ui_draw_vertical_gradient(SDL_Renderer *r, SDL_FRect rect, SDL_Color top, SDL_Color bottom);

#ifdef __cplusplus
}
#endif
