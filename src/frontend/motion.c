#include "terminal/motion.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define UI_CORNER_SEGS   10
#define UI_RRECT_VERTS   (4 * (UI_CORNER_SEGS + 1))
#define UI_CIRCLE_MIN    16
#define UI_CIRCLE_MAX    48

/* --------------------------------------------------------------------------
 * Small math & color helpers
 * -------------------------------------------------------------------------- */

static float clampf(float v, float lo, float hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static float sanitize_dt(float dt_sec)
{
    if (!isfinite(dt_sec) || dt_sec < 0.0f) {
        return 0.0f;
    }
    if (dt_sec > MOTION_MAX_DT_SEC) {
        return MOTION_MAX_DT_SEC;
    }
    return dt_sec;
}

static SDL_FColor to_fcolor(SDL_Color c)
{
    SDL_FColor fc = {
        (float)c.r / 255.0f,
        (float)c.g / 255.0f,
        (float)c.b / 255.0f,
        (float)c.a / 255.0f
    };
    return fc;
}

static SDL_FColor to_fcolor_alpha(SDL_Color c, float alpha)
{
    SDL_FColor fc = {
        (float)c.r / 255.0f,
        (float)c.g / 255.0f,
        (float)c.b / 255.0f,
        clampf(alpha, 0.0f, 1.0f)
    };
    return fc;
}

static void render_geom_blended(SDL_Renderer *r,
                                const SDL_Vertex *verts,
                                int num_verts,
                                const int *indices,
                                int num_indices)
{
    SDL_BlendMode prev = SDL_BLENDMODE_BLEND;
    bool had_prev = SDL_GetRenderDrawBlendMode(r, &prev);
    if (!had_prev || prev != SDL_BLENDMODE_BLEND) {
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    }
    SDL_RenderGeometry(r, NULL, verts, num_verts, indices, num_indices);
    if (had_prev && prev != SDL_BLENDMODE_BLEND) {
        SDL_SetRenderDrawBlendMode(r, prev);
    }
}

/* Emit a rounded-rectangle ring of UI_RRECT_VERTS points using the base corner
 * centers derived from (rect, base_r) displaced outward along the unit normal
 * by `offset`. Because every corner shares its center across rings, straight
 * sides and curved arcs remain strictly parallel with zero self-intersection. */
static void build_rounded_ring(SDL_FRect rect,
                               float base_r,
                               float offset,
                               SDL_FPoint out_pts[UI_RRECT_VERTS])
{
    float rad = base_r + offset;
    float shrink = 0.0f;
    if (rad < 0.0f) {
        shrink = -rad;
        rad = 0.0f;
    }

    float x0 = rect.x + base_r + shrink;
    float y0 = rect.y + base_r + shrink;
    float x1 = rect.x + rect.w - base_r - shrink;
    float y1 = rect.y + rect.h - base_r - shrink;
    if (x0 > x1) {
        float mx = (x0 + x1) * 0.5f;
        x0 = mx;
        x1 = mx;
    }
    if (y0 > y1) {
        float my = (y0 + y1) * 0.5f;
        y0 = my;
        y1 = my;
    }

    /* Clockwise screen-Y-down traversal:
     * BR (0..pi/2), BL (pi/2..pi), TL (pi..3pi/2), TR (3pi/2..2pi). */
    const float start_ang[4] = {
        0.0f,
        (float)(0.5 * M_PI),
        (float)(M_PI),
        (float)(1.5 * M_PI)
    };
    const float corner_cx[4] = { x1, x0, x0, x1 };
    const float corner_cy[4] = { y1, y1, y0, y0 };

    int idx = 0;
    for (int c = 0; c < 4; c++) {
        for (int i = 0; i <= UI_CORNER_SEGS; i++) {
            float t = (float)i / (float)UI_CORNER_SEGS;
            float ang = start_ang[c] + t * (float)(0.5 * M_PI);
            out_pts[idx].x = corner_cx[c] + cosf(ang) * rad;
            out_pts[idx].y = corner_cy[c] + sinf(ang) * rad;
            idx++;
        }
    }
}

static void push_ring_strip_indices(int *indices,
                                    int *io_idx,
                                    int ring_a_base,
                                    int ring_b_base,
                                    int count)
{
    int p = *io_idx;
    for (int i = 0; i < count; i++) {
        int n = (i + 1) % count;
        int a0 = ring_a_base + i;
        int a1 = ring_a_base + n;
        int b0 = ring_b_base + i;
        int b1 = ring_b_base + n;
        indices[p++] = a0;
        indices[p++] = a1;
        indices[p++] = b1;
        indices[p++] = a0;
        indices[p++] = b1;
        indices[p++] = b0;
    }
    *io_idx = p;
}

/* --------------------------------------------------------------------------
 * Smooth Cursor Glide
 * -------------------------------------------------------------------------- */

void motion_cursor_reset(TermSmoothCursor *c)
{
    if (!c) {
        return;
    }
    memset(c, 0, sizeof(*c));
}

void motion_cursor_set_target(TermSmoothCursor *c, float tx, float ty, bool snap)
{
    if (!c || !isfinite(tx) || !isfinite(ty)) {
        return;
    }
    if (!c->initialized || snap) {
        c->x = tx;
        c->y = ty;
        c->target_x = tx;
        c->target_y = ty;
        c->initialized = true;
        c->active = false;
        return;
    }
    c->target_x = tx;
    c->target_y = ty;
    c->active = (fabsf(tx - c->x) >= MOTION_EPSILON_PX ||
                 fabsf(ty - c->y) >= MOTION_EPSILON_PX);
}

bool motion_cursor_step(TermSmoothCursor *c, float dt_sec)
{
    if (!c || !c->initialized || !c->active) {
        return false;
    }
    float dt = sanitize_dt(dt_sec);
    float alpha = 1.0f - expf(-dt * MOTION_CURSOR_STIFFNESS);
    c->x += (c->target_x - c->x) * alpha;
    c->y += (c->target_y - c->y) * alpha;

    if (fabsf(c->target_x - c->x) < MOTION_EPSILON_PX &&
        fabsf(c->target_y - c->y) < MOTION_EPSILON_PX) {
        c->x = c->target_x;
        c->y = c->target_y;
        c->active = false;
        return false;
    }
    return true;
}

/* --------------------------------------------------------------------------
 * Silky Sub-Pixel Momentum Scroll + Overlay Scrollbar
 * -------------------------------------------------------------------------- */

void motion_scroll_reset(TermSmoothScroll *s)
{
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));
}

void motion_scroll_add_delta(TermSmoothScroll *s, float delta_px, float max_px, Uint64 now_ms)
{
    if (!s) {
        return;
    }
    float hi = (isfinite(max_px) && max_px > 0.0f) ? max_px : 0.0f;
    float d = isfinite(delta_px) ? delta_px : 0.0f;
    s->px_cur = clampf(s->px_cur, 0.0f, hi);
    s->px_target = clampf(s->px_target + d, 0.0f, hi);
    s->last_scroll_ms = now_ms;
    s->active = true;
}

void motion_scroll_set_target(TermSmoothScroll *s,
                              float target_px,
                              float max_px,
                              bool snap,
                              Uint64 now_ms)
{
    if (!s) {
        return;
    }
    float hi = (isfinite(max_px) && max_px > 0.0f) ? max_px : 0.0f;
    float t = isfinite(target_px) ? clampf(target_px, 0.0f, hi) : 0.0f;
    if (snap) {
        s->px_cur = t;
        s->px_target = t;
        s->active = (s->scrollbar_alpha > MOTION_SCROLLBAR_EPSILON);
        return;
    }
    s->px_cur = clampf(s->px_cur, 0.0f, hi);
    s->px_target = t;
    s->last_scroll_ms = now_ms;
    s->active = true;
}

void motion_scroll_clamp(TermSmoothScroll *s, float max_px)
{
    if (!s) {
        return;
    }
    float hi = (isfinite(max_px) && max_px > 0.0f) ? max_px : 0.0f;
    s->px_cur = clampf(s->px_cur, 0.0f, hi);
    s->px_target = clampf(s->px_target, 0.0f, hi);
}

bool motion_scroll_step(TermSmoothScroll *s, float dt_sec, Uint64 now_ms)
{
    if (!s || !s->active) {
        return false;
    }
    float dt = sanitize_dt(dt_sec);
    float alpha = 1.0f - expf(-dt * MOTION_SCROLL_STIFFNESS);
    s->px_cur += (s->px_target - s->px_cur) * alpha;

    bool scrolling = true;
    if (fabsf(s->px_target - s->px_cur) < MOTION_EPSILON_PX) {
        s->px_cur = s->px_target;
        scrolling = false;
    }

    Uint64 since_scroll = (now_ms >= s->last_scroll_ms) ? (now_ms - s->last_scroll_ms) : 0u;
    if (scrolling || since_scroll <= MOTION_SCROLLBAR_HOLD_MS) {
        float fade_in = 1.0f - expf(-dt * 18.0f);
        s->scrollbar_alpha += (1.0f - s->scrollbar_alpha) * fade_in;
        if (s->scrollbar_alpha > 0.995f) {
            s->scrollbar_alpha = 1.0f;
        }
    } else {
        s->scrollbar_alpha -= (dt * 1000.0f) / MOTION_SCROLLBAR_FADE_MS;
        if (s->scrollbar_alpha < 0.0f) {
            s->scrollbar_alpha = 0.0f;
        }
    }

    if (!scrolling && s->scrollbar_alpha <= MOTION_SCROLLBAR_EPSILON) {
        s->scrollbar_alpha = 0.0f;
        s->active = false;
        return false;
    }
    return true;
}

/* --------------------------------------------------------------------------
 * Tactile Floating Toast
 * -------------------------------------------------------------------------- */

void motion_toast_show(TermToast *t,
                       const char *text,
                       uint32_t accent_rgb,
                       Uint64 now_ms,
                       Uint64 duration_ms)
{
    if (!t) {
        return;
    }
    memset(t->text, 0, sizeof(t->text));
    if (text) {
        size_t len = strlen(text);
        if (len >= sizeof(t->text)) {
            len = sizeof(t->text) - 1u;
        }
        memcpy(t->text, text, len);
        t->text[len] = '\0';
    }
    t->accent_rgb = accent_rgb;
    t->start_ms = now_ms;
    t->duration_ms = duration_ms;
    t->active = (duration_ms > 0u);
}

float motion_toast_eval(TermToast *t, Uint64 now_ms, float *out_slide_px)
{
    if (out_slide_px) {
        *out_slide_px = 0.0f;
    }
    if (!t || !t->active) {
        return 0.0f;
    }
    if (now_ms < t->start_ms) {
        return 0.0f;
    }

    Uint64 elapsed = now_ms - t->start_ms;
    if (elapsed >= t->duration_ms || t->duration_ms == 0u) {
        t->active = false;
        return 0.0f;
    }

    float dur_f = (float)t->duration_ms;
    float elapsed_f = (float)elapsed;
    float in_ms = (float)MOTION_TOAST_SLIDE_IN_MS;
    float out_ms = (float)MOTION_TOAST_FADE_OUT_MS;
    if (in_ms + out_ms > dur_f) {
        float scale = dur_f / (in_ms + out_ms);
        in_ms *= scale;
        out_ms *= scale;
    }

    float alpha = 1.0f;
    float slide_px = 0.0f;

    if (in_ms > 0.0f && elapsed_f < in_ms) {
        float p = clampf(elapsed_f / in_ms, 0.0f, 1.0f);
        float inv = 1.0f - p;
        float ease = 1.0f - inv * inv * inv; /* cubic ease-out */
        alpha = ease;
        slide_px = (1.0f - ease) * 14.0f;
    } else if (out_ms > 0.0f && elapsed_f > dur_f - out_ms) {
        float p = clampf((elapsed_f - (dur_f - out_ms)) / out_ms, 0.0f, 1.0f);
        float inv = 1.0f - p;
        alpha = inv * inv;
        slide_px = 0.0f;
    }

    if (out_slide_px) {
        *out_slide_px = slide_px;
    }
    return clampf(alpha, 0.0f, 1.0f);
}

/* --------------------------------------------------------------------------
 * Anti-Aliased Rounded Vector UI Drawing Primitives (SDL_RenderGeometry)
 * -------------------------------------------------------------------------- */

void ui_draw_rounded_rect(SDL_Renderer *r, SDL_FRect rect, float radius, SDL_Color fill)
{
    if (!r || fill.a == 0 || !isfinite(rect.x) || !isfinite(rect.y) ||
        !isfinite(rect.w) || !isfinite(rect.h) || rect.w <= 0.0f || rect.h <= 0.0f) {
        return;
    }

    float min_dim = fminf(rect.w, rect.h);
    float rad = isfinite(radius) ? clampf(radius, 0.0f, min_dim * 0.5f) : 0.0f;

    if (rad <= 0.5f) {
        SDL_BlendMode prev = SDL_BLENDMODE_BLEND;
        bool had_prev = SDL_GetRenderDrawBlendMode(r, &prev);
        if (!had_prev || prev != SDL_BLENDMODE_BLEND) {
            SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        }
        SDL_SetRenderDrawColor(r, fill.r, fill.g, fill.b, fill.a);
        SDL_RenderFillRect(r, &rect);
        if (had_prev && prev != SDL_BLENDMODE_BLEND) {
            SDL_SetRenderDrawBlendMode(r, prev);
        }
        return;
    }

    float aa = 0.5f;
    if (aa > min_dim * 0.5f) {
        aa = min_dim * 0.5f;
    }

    SDL_FPoint inner_pts[UI_RRECT_VERTS];
    SDL_FPoint outer_pts[UI_RRECT_VERTS];
    build_rounded_ring(rect, rad, -aa, inner_pts);
    build_rounded_ring(rect, rad, +aa, outer_pts);

    SDL_FColor c_solid = to_fcolor(fill);
    SDL_FColor c_clear = to_fcolor_alpha(fill, 0.0f);

    SDL_Vertex verts[1 + 2 * UI_RRECT_VERTS];
    int indices[9 * UI_RRECT_VERTS];

    verts[0].position.x = rect.x + rect.w * 0.5f;
    verts[0].position.y = rect.y + rect.h * 0.5f;
    verts[0].color = c_solid;
    verts[0].tex_coord.x = 0.0f;
    verts[0].tex_coord.y = 0.0f;

    const int inner_base = 1;
    const int outer_base = 1 + UI_RRECT_VERTS;

    for (int i = 0; i < UI_RRECT_VERTS; i++) {
        verts[inner_base + i].position = inner_pts[i];
        verts[inner_base + i].color = c_solid;
        verts[inner_base + i].tex_coord.x = 0.0f;
        verts[inner_base + i].tex_coord.y = 0.0f;

        verts[outer_base + i].position = outer_pts[i];
        verts[outer_base + i].color = c_clear;
        verts[outer_base + i].tex_coord.x = 0.0f;
        verts[outer_base + i].tex_coord.y = 0.0f;
    }

    int idx = 0;
    for (int i = 0; i < UI_RRECT_VERTS; i++) {
        int n = (i + 1) % UI_RRECT_VERTS;
        indices[idx++] = 0;
        indices[idx++] = inner_base + i;
        indices[idx++] = inner_base + n;
    }
    push_ring_strip_indices(indices, &idx, inner_base, outer_base, UI_RRECT_VERTS);

    render_geom_blended(r, verts, 1 + 2 * UI_RRECT_VERTS, indices, idx);
}

void ui_draw_rounded_border(SDL_Renderer *r,
                            SDL_FRect rect,
                            float radius,
                            float thickness,
                            SDL_Color col)
{
    if (!r || col.a == 0 || !isfinite(rect.x) || !isfinite(rect.y) ||
        !isfinite(rect.w) || !isfinite(rect.h) || !isfinite(thickness) ||
        rect.w <= 0.0f || rect.h <= 0.0f || thickness <= 0.0f) {
        return;
    }

    float min_dim = fminf(rect.w, rect.h);
    float t = clampf(thickness, 0.0f, min_dim);
    float rad = isfinite(radius) ? clampf(radius, 0.0f, min_dim * 0.5f) : 0.0f;
    float half_t = t * 0.5f;
    float aa = 0.5f;

    /* Centerline rounded rect sits inset by half_t so border stays within rect. */
    SDL_FRect mid_rect = {
        rect.x + half_t,
        rect.y + half_t,
        rect.w - t,
        rect.h - t
    };
    if (mid_rect.w < 0.0f) {
        mid_rect.w = 0.0f;
    }
    if (mid_rect.h < 0.0f) {
        mid_rect.h = 0.0f;
    }
    float mid_r = fmaxf(0.0f, rad - half_t);

    /* Ensure corner base_r doesn't exceed half the centerline rect dimensions. */
    float mid_min = fminf(mid_rect.w, mid_rect.h);
    if (mid_r > mid_min * 0.5f) {
        mid_r = mid_min * 0.5f;
    }

    float peak_a = (float)col.a / 255.0f;
    if (t < 1.0f) {
        peak_a *= t;
    }

    SDL_FColor c_solid = to_fcolor_alpha(col, peak_a);
    SDL_FColor c_clear = to_fcolor_alpha(col, 0.0f);

    if (t <= 1.0f) {
        /* 3-ring feather ribbon: clear -> solid centerline -> clear. */
        SDL_FPoint r0[UI_RRECT_VERTS];
        SDL_FPoint r1[UI_RRECT_VERTS];
        SDL_FPoint r2[UI_RRECT_VERTS];
        float spread = aa + half_t;
        build_rounded_ring(mid_rect, mid_r, -spread, r0);
        build_rounded_ring(mid_rect, mid_r, 0.0f, r1);
        build_rounded_ring(mid_rect, mid_r, +spread, r2);

        SDL_Vertex verts[3 * UI_RRECT_VERTS];
        int indices[12 * UI_RRECT_VERTS];
        for (int i = 0; i < UI_RRECT_VERTS; i++) {
            verts[i].position = r0[i];
            verts[i].color = c_clear;
            verts[i].tex_coord.x = 0.0f;
            verts[i].tex_coord.y = 0.0f;

            verts[UI_RRECT_VERTS + i].position = r1[i];
            verts[UI_RRECT_VERTS + i].color = c_solid;
            verts[UI_RRECT_VERTS + i].tex_coord.x = 0.0f;
            verts[UI_RRECT_VERTS + i].tex_coord.y = 0.0f;

            verts[2 * UI_RRECT_VERTS + i].position = r2[i];
            verts[2 * UI_RRECT_VERTS + i].color = c_clear;
            verts[2 * UI_RRECT_VERTS + i].tex_coord.x = 0.0f;
            verts[2 * UI_RRECT_VERTS + i].tex_coord.y = 0.0f;
        }
        int idx = 0;
        push_ring_strip_indices(indices, &idx, 0, UI_RRECT_VERTS, UI_RRECT_VERTS);
        push_ring_strip_indices(indices, &idx, UI_RRECT_VERTS, 2 * UI_RRECT_VERTS, UI_RRECT_VERTS);
        render_geom_blended(r, verts, 3 * UI_RRECT_VERTS, indices, idx);
        return;
    }

    /* 4-ring ribbon: inner AA -> inner solid -> outer solid -> outer AA. */
    float core_half = half_t - aa;
    SDL_FPoint r0[UI_RRECT_VERTS];
    SDL_FPoint r1[UI_RRECT_VERTS];
    SDL_FPoint r2[UI_RRECT_VERTS];
    SDL_FPoint r3[UI_RRECT_VERTS];
    build_rounded_ring(mid_rect, mid_r, -(half_t + aa), r0);
    build_rounded_ring(mid_rect, mid_r, -core_half, r1);
    build_rounded_ring(mid_rect, mid_r, +core_half, r2);
    build_rounded_ring(mid_rect, mid_r, +(half_t + aa), r3);

    SDL_Vertex verts[4 * UI_RRECT_VERTS];
    int indices[18 * UI_RRECT_VERTS];

    for (int i = 0; i < UI_RRECT_VERTS; i++) {
        verts[i].position = r0[i];
        verts[i].color = c_clear;
        verts[i].tex_coord.x = 0.0f;
        verts[i].tex_coord.y = 0.0f;

        verts[UI_RRECT_VERTS + i].position = r1[i];
        verts[UI_RRECT_VERTS + i].color = c_solid;
        verts[UI_RRECT_VERTS + i].tex_coord.x = 0.0f;
        verts[UI_RRECT_VERTS + i].tex_coord.y = 0.0f;

        verts[2 * UI_RRECT_VERTS + i].position = r2[i];
        verts[2 * UI_RRECT_VERTS + i].color = c_solid;
        verts[2 * UI_RRECT_VERTS + i].tex_coord.x = 0.0f;
        verts[2 * UI_RRECT_VERTS + i].tex_coord.y = 0.0f;

        verts[3 * UI_RRECT_VERTS + i].position = r3[i];
        verts[3 * UI_RRECT_VERTS + i].color = c_clear;
        verts[3 * UI_RRECT_VERTS + i].tex_coord.x = 0.0f;
        verts[3 * UI_RRECT_VERTS + i].tex_coord.y = 0.0f;
    }

    int idx = 0;
    push_ring_strip_indices(indices, &idx, 0, UI_RRECT_VERTS, UI_RRECT_VERTS);
    push_ring_strip_indices(indices, &idx, UI_RRECT_VERTS, 2 * UI_RRECT_VERTS, UI_RRECT_VERTS);
    push_ring_strip_indices(indices, &idx, 2 * UI_RRECT_VERTS, 3 * UI_RRECT_VERTS, UI_RRECT_VERTS);
    render_geom_blended(r, verts, 4 * UI_RRECT_VERTS, indices, idx);
}

void ui_draw_circle(SDL_Renderer *r, float cx, float cy, float radius, SDL_Color col)
{
    if (!r || col.a == 0 || !isfinite(cx) || !isfinite(cy) ||
        !isfinite(radius) || radius <= 0.0f) {
        return;
    }

    int segs = (int)ceilf(radius * 2.5f);
    if (segs < UI_CIRCLE_MIN) {
        segs = UI_CIRCLE_MIN;
    }
    if (segs > UI_CIRCLE_MAX) {
        segs = UI_CIRCLE_MAX;
    }

    float r_in = radius - 0.5f;
    float r_out = radius + 0.5f;
    float peak_a = (float)col.a / 255.0f;
    if (r_in < 0.0f) {
        peak_a *= clampf(radius * 2.0f, 0.0f, 1.0f);
        r_in = 0.0f;
    }

    SDL_FColor c_solid = to_fcolor_alpha(col, peak_a);
    SDL_FColor c_clear = to_fcolor_alpha(col, 0.0f);

    SDL_Vertex verts[1 + 2 * UI_CIRCLE_MAX];
    int indices[9 * UI_CIRCLE_MAX];

    verts[0].position.x = cx;
    verts[0].position.y = cy;
    verts[0].color = c_solid;
    verts[0].tex_coord.x = 0.0f;
    verts[0].tex_coord.y = 0.0f;

    const int inner_base = 1;
    const int outer_base = 1 + segs;

    for (int i = 0; i < segs; i++) {
        float ang = (float)(2.0 * M_PI) * ((float)i / (float)segs);
        float dx = cosf(ang);
        float dy = sinf(ang);

        verts[inner_base + i].position.x = cx + dx * r_in;
        verts[inner_base + i].position.y = cy + dy * r_in;
        verts[inner_base + i].color = c_solid;
        verts[inner_base + i].tex_coord.x = 0.0f;
        verts[inner_base + i].tex_coord.y = 0.0f;

        verts[outer_base + i].position.x = cx + dx * r_out;
        verts[outer_base + i].position.y = cy + dy * r_out;
        verts[outer_base + i].color = c_clear;
        verts[outer_base + i].tex_coord.x = 0.0f;
        verts[outer_base + i].tex_coord.y = 0.0f;
    }

    int idx = 0;
    for (int i = 0; i < segs; i++) {
        int n = (i + 1) % segs;
        indices[idx++] = 0;
        indices[idx++] = inner_base + i;
        indices[idx++] = inner_base + n;
    }
    push_ring_strip_indices(indices, &idx, inner_base, outer_base, segs);

    render_geom_blended(r, verts, 1 + 2 * segs, indices, idx);
}

void ui_draw_soft_shadow(SDL_Renderer *r,
                         SDL_FRect rect,
                         float radius,
                         float spread,
                         uint8_t max_alpha)
{
    if (!r || max_alpha == 0 || !isfinite(rect.x) || !isfinite(rect.y) ||
        !isfinite(rect.w) || !isfinite(rect.h) || !isfinite(spread) ||
        rect.w <= 0.0f || rect.h <= 0.0f || spread <= 0.0f) {
        return;
    }

    float min_dim = fminf(rect.w, rect.h);
    float rad = isfinite(radius) ? clampf(radius, 0.0f, min_dim * 0.5f) : 0.0f;

    /* Subtle downward shift for natural top-down ambient shadow feel. */
    SDL_FRect srect = {
        rect.x,
        rect.y + spread * 0.22f,
        rect.w,
        rect.h
    };

    float a0 = (float)max_alpha / 255.0f;
    SDL_Color black = { 0, 0, 0, max_alpha };
    SDL_FColor c_core = to_fcolor_alpha(black, a0);
    SDL_FColor c_mid = to_fcolor_alpha(black, a0 * 0.36f);
    SDL_FColor c_far = to_fcolor_alpha(black, 0.0f);

    SDL_FPoint ring_core[UI_RRECT_VERTS];
    SDL_FPoint ring_mid[UI_RRECT_VERTS];
    SDL_FPoint ring_far[UI_RRECT_VERTS];
    build_rounded_ring(srect, rad, 0.0f, ring_core);
    build_rounded_ring(srect, rad, spread * 0.45f, ring_mid);
    build_rounded_ring(srect, rad, spread, ring_far);

    SDL_Vertex verts[1 + 3 * UI_RRECT_VERTS];
    int indices[15 * UI_RRECT_VERTS];

    verts[0].position.x = srect.x + srect.w * 0.5f;
    verts[0].position.y = srect.y + srect.h * 0.5f;
    verts[0].color = c_core;
    verts[0].tex_coord.x = 0.0f;
    verts[0].tex_coord.y = 0.0f;

    const int b0 = 1;
    const int b1 = 1 + UI_RRECT_VERTS;
    const int b2 = 1 + 2 * UI_RRECT_VERTS;

    for (int i = 0; i < UI_RRECT_VERTS; i++) {
        verts[b0 + i].position = ring_core[i];
        verts[b0 + i].color = c_core;
        verts[b0 + i].tex_coord.x = 0.0f;
        verts[b0 + i].tex_coord.y = 0.0f;

        verts[b1 + i].position = ring_mid[i];
        verts[b1 + i].color = c_mid;
        verts[b1 + i].tex_coord.x = 0.0f;
        verts[b1 + i].tex_coord.y = 0.0f;

        verts[b2 + i].position = ring_far[i];
        verts[b2 + i].color = c_far;
        verts[b2 + i].tex_coord.x = 0.0f;
        verts[b2 + i].tex_coord.y = 0.0f;
    }

    int idx = 0;
    for (int i = 0; i < UI_RRECT_VERTS; i++) {
        int n = (i + 1) % UI_RRECT_VERTS;
        indices[idx++] = 0;
        indices[idx++] = b0 + i;
        indices[idx++] = b0 + n;
    }
    push_ring_strip_indices(indices, &idx, b0, b1, UI_RRECT_VERTS);
    push_ring_strip_indices(indices, &idx, b1, b2, UI_RRECT_VERTS);

    render_geom_blended(r, verts, 1 + 3 * UI_RRECT_VERTS, indices, idx);
}

void ui_draw_vertical_gradient(SDL_Renderer *r,
                               SDL_FRect rect,
                               SDL_Color top,
                               SDL_Color bottom)
{
    if (!r || (top.a == 0 && bottom.a == 0) ||
        !isfinite(rect.x) || !isfinite(rect.y) ||
        !isfinite(rect.w) || !isfinite(rect.h) ||
        rect.w <= 0.0f || rect.h <= 0.0f) {
        return;
    }

    SDL_FColor c_top = to_fcolor(top);
    SDL_FColor c_bot = to_fcolor(bottom);
    float x0 = rect.x;
    float y0 = rect.y;
    float x1 = rect.x + rect.w;
    float y1 = rect.y + rect.h;

    SDL_Vertex verts[4] = {
        { { x0, y0 }, c_top, { 0.0f, 0.0f } },
        { { x1, y0 }, c_top, { 0.0f, 0.0f } },
        { { x1, y1 }, c_bot, { 0.0f, 0.0f } },
        { { x0, y1 }, c_bot, { 0.0f, 0.0f } }
    };
    const int indices[6] = { 0, 1, 2, 0, 2, 3 };
    render_geom_blended(r, verts, 4, indices, 6);
}
