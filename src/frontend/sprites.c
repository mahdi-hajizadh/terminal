#include "terminal/sprites.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * Geometry emission helpers
 * -------------------------------------------------------------------------- */

static void push_rect(SpriteGeometry *g, float x0, float y0, float x1, float y1, uint8_t alpha)
{
    if (g->rect_count >= SPRITE_MAX_RECTS) {
        return;
    }
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    SpriteRect *r = &g->rects[g->rect_count++];
    r->rect.x = x0;
    r->rect.y = y0;
    r->rect.w = x1 - x0;
    r->rect.h = y1 - y0;
    r->alpha = alpha;
}

static void push_tri(SpriteGeometry *g,
                     float x0, float y0,
                     float x1, float y1,
                     float x2, float y2,
                     uint8_t alpha)
{
    if (g->tri_count >= SPRITE_MAX_TRIS) {
        return;
    }
    SpriteTri *t = &g->tris[g->tri_count++];
    t->x0 = x0;
    t->y0 = y0;
    t->x1 = x1;
    t->y1 = y1;
    t->x2 = x2;
    t->y2 = y2;
    t->alpha = alpha;
}

static void push_quad(SpriteGeometry *g,
                      float x0, float y0,
                      float x1, float y1,
                      float x2, float y2,
                      float x3, float y3,
                      uint8_t alpha)
{
    push_tri(g, x0, y0, x1, y1, x2, y2, alpha);
    push_tri(g, x0, y0, x2, y2, x3, y3, alpha);
}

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

/* Compute crisp integer stroke thicknesses for light and heavy lines. */
static void compute_stroke_metrics(float cw, float ch, float scale,
                                   float *out_light, float *out_heavy)
{
    float s = (scale > 0.0f && isfinite(scale)) ? scale : 1.0f;
    float min_dim = (cw < ch) ? cw : ch;
    float light = floorf(s + 0.5f);
    if (light < 1.0f) {
        light = 1.0f;
    }
    if (light > min_dim) {
        light = min_dim;
    }

    float heavy = floorf(2.0f * s + 0.5f);
    if (heavy < light + 1.0f) {
        heavy = light + 1.0f;
    }
    if (heavy > min_dim) {
        heavy = min_dim;
    }

    *out_light = light;
    *out_heavy = heavy;
}

/* Emit a line-segment quad from (ax, ay) to (bx, by) with thickness t,
 * clamping vertex positions cleanly to [min_x, max_x] x [min_y, max_y]. */
static void push_segment_clamped(SpriteGeometry *g,
                                 float ax, float ay,
                                 float bx, float by,
                                 float t,
                                 float min_x, float min_y,
                                 float max_x, float max_y)
{
    float dx = bx - ax;
    float dy = by - ay;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) {
        return;
    }
    float nx = (-dy / len) * (t * 0.5f);
    float ny = (dx / len) * (t * 0.5f);

    float qx0 = clampf(ax + nx, min_x, max_x);
    float qy0 = clampf(ay + ny, min_y, max_y);
    float qx1 = clampf(bx + nx, min_x, max_x);
    float qy1 = clampf(by + ny, min_y, max_y);
    float qx2 = clampf(bx - nx, min_x, max_x);
    float qy2 = clampf(by - ny, min_y, max_y);
    float qx3 = clampf(ax - nx, min_x, max_x);
    float qy3 = clampf(ay - ny, min_y, max_y);

    push_quad(g, qx0, qy0, qx1, qy1, qx2, qy2, qx3, qy3, 255);
}

/* --------------------------------------------------------------------------
 * Box Drawing (U+2500..U+257F)
 * -------------------------------------------------------------------------- */

enum {
    ARM_NONE   = 0,
    ARM_LIGHT  = 1,
    ARM_HEAVY  = 2,
    ARM_DOUBLE = 3
};

typedef struct {
    uint8_t t, r, b, l;
} BoxArms;

static bool lookup_box_arms(uint32_t cp, BoxArms *out)
{
    static const BoxArms table_0c_4b[] = {
        /* 250C..250F ┌ ┍ ┎ ┏ */
        {0, 1, 1, 0}, {0, 2, 1, 0}, {0, 1, 2, 0}, {0, 2, 2, 0},
        /* 2510..2513 ┐ ┑ ┒ ┓ */
        {0, 0, 1, 1}, {0, 0, 1, 2}, {0, 0, 2, 1}, {0, 0, 2, 2},
        /* 2514..2517 └ ┕ ┖ ┗ */
        {1, 1, 0, 0}, {1, 2, 0, 0}, {2, 1, 0, 0}, {2, 2, 0, 0},
        /* 2518..251B ┘ ┙ ┚ ┛ */
        {1, 0, 0, 1}, {1, 0, 0, 2}, {2, 0, 0, 1}, {2, 0, 0, 2},
        /* 251C..2523 ├ ┝ ┞ ┟ ┠ ┡ ┢ ┣ */
        {1, 1, 1, 0}, {1, 2, 1, 0}, {2, 1, 1, 0}, {1, 1, 2, 0},
        {2, 1, 2, 0}, {2, 2, 1, 0}, {1, 2, 2, 0}, {2, 2, 2, 0},
        /* 2524..252B ┤ ┥ ┦ ┧ ┨ ┩ ┪ ┫ */
        {1, 0, 1, 1}, {1, 0, 1, 2}, {2, 0, 1, 1}, {1, 0, 2, 1},
        {2, 0, 2, 1}, {2, 0, 1, 2}, {1, 0, 2, 2}, {2, 0, 2, 2},
        /* 252C..2533 ┬ ┭ ┮ ┯ ┰ ┱ ┲ ┳ */
        {0, 1, 1, 1}, {0, 1, 1, 2}, {0, 2, 1, 1}, {0, 2, 1, 2},
        {0, 1, 2, 1}, {0, 1, 2, 2}, {0, 2, 2, 1}, {0, 2, 2, 2},
        /* 2534..253B ┴ ┵ ┶ ┷ ┸ ┹ ┺ ┻ */
        {1, 1, 0, 1}, {1, 1, 0, 2}, {1, 2, 0, 1}, {1, 2, 0, 2},
        {2, 1, 0, 1}, {2, 1, 0, 2}, {2, 2, 0, 1}, {2, 2, 0, 2},
        /* 253C..254B ┼ ┽ ┾ ┿ ╀ ╁ ╂ ╃ ╄ ╅ ╆ ╇ ╈ ╉ ╊ ╋ */
        {1, 1, 1, 1}, {1, 1, 1, 2}, {1, 2, 1, 1}, {1, 2, 1, 2},
        {2, 1, 1, 1}, {1, 1, 2, 1}, {2, 1, 2, 1}, {2, 1, 1, 2},
        {2, 2, 1, 1}, {1, 1, 2, 2}, {1, 2, 2, 1}, {2, 2, 1, 2},
        {1, 2, 2, 2}, {2, 1, 2, 2}, {2, 2, 2, 1}, {2, 2, 2, 2},
    };

    static const BoxArms table_50_6c[] = {
        /* 2550..2551 ═ ║ */
        {0, 3, 0, 3}, {3, 0, 3, 0},
        /* 2552..2554 ╒ ╓ ╔ */
        {0, 3, 1, 0}, {0, 1, 3, 0}, {0, 3, 3, 0},
        /* 2555..2557 ╕ ╖ ╗ */
        {0, 0, 1, 3}, {0, 0, 3, 1}, {0, 0, 3, 3},
        /* 2558..255A ╘ ╙ ╚ */
        {1, 3, 0, 0}, {3, 1, 0, 0}, {3, 3, 0, 0},
        /* 255B..255D ╛ ╜ ╝ */
        {1, 0, 0, 3}, {3, 0, 0, 1}, {3, 0, 0, 3},
        /* 255E..2560 ╞ ╟ ╠ */
        {1, 3, 1, 0}, {3, 1, 3, 0}, {3, 3, 3, 0},
        /* 2561..2563 ╡ ╢ ╣ */
        {1, 0, 1, 3}, {3, 0, 3, 1}, {3, 0, 3, 3},
        /* 2564..2566 ╤ ╥ ╦ */
        {0, 3, 1, 3}, {0, 1, 3, 1}, {0, 3, 3, 3},
        /* 2567..2569 ╧ ╨ ╩ */
        {1, 3, 0, 3}, {3, 1, 0, 1}, {3, 3, 0, 3},
        /* 256A..256C ╪ ╫ ╬ */
        {1, 3, 1, 3}, {3, 1, 3, 1}, {3, 3, 3, 3},
    };

    static const BoxArms table_74_7f[] = {
        /* 2574..2577 ╴ ╵ ╶ ╷ */
        {0, 0, 0, 1}, {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0},
        /* 2578..257B ╸ ╹ ╺ ╻ */
        {0, 0, 0, 2}, {2, 0, 0, 0}, {0, 2, 0, 0}, {0, 0, 2, 0},
        /* 257C..257F ╼ ╽ ╾ ╿ */
        {0, 2, 0, 1}, {1, 0, 2, 0}, {0, 1, 0, 2}, {2, 0, 1, 0},
    };

    if (cp == 0x2500) { *out = (BoxArms){0, 1, 0, 1}; return true; }
    if (cp == 0x2501) { *out = (BoxArms){0, 2, 0, 2}; return true; }
    if (cp == 0x2502) { *out = (BoxArms){1, 0, 1, 0}; return true; }
    if (cp == 0x2503) { *out = (BoxArms){2, 0, 2, 0}; return true; }

    if (cp >= 0x250C && cp <= 0x254B) {
        *out = table_0c_4b[cp - 0x250C];
        return true;
    }
    if (cp >= 0x2550 && cp <= 0x256C) {
        *out = table_50_6c[cp - 0x2550];
        return true;
    }
    if (cp >= 0x2574 && cp <= 0x257F) {
        *out = table_74_7f[cp - 0x2574];
        return true;
    }
    return false;
}

typedef struct {
    float x0, y0, x1, y1;
    float cw, ch;
    float light, heavy;
    float lv0, lv1, lh0, lh1;
    float hv0, hv1, hh0, hh1;
    float dv_l0, dv_l1, dv_r0, dv_r1;
    float dh_t0, dh_t1, dh_b0, dh_b1;
} BoxMetrics;

static BoxMetrics compute_box_metrics(float x0, float y0, float x1, float y1, float scale)
{
    BoxMetrics m;
    m.x0 = x0;
    m.y0 = y0;
    m.x1 = x1;
    m.y1 = y1;
    m.cw = x1 - x0;
    m.ch = y1 - y0;

    compute_stroke_metrics(m.cw, m.ch, scale, &m.light, &m.heavy);

    /* Center single light & heavy strokes identically so neighbors meet flush. */
    m.lv0 = x0 + floorf((m.cw - m.light) * 0.5f);
    m.lv1 = m.lv0 + m.light;
    m.lh0 = y0 + floorf((m.ch - m.light) * 0.5f);
    m.lh1 = m.lh0 + m.light;

    m.hv0 = x0 + floorf((m.cw - m.heavy) * 0.5f);
    m.hv1 = m.hv0 + m.heavy;
    m.hh0 = y0 + floorf((m.ch - m.heavy) * 0.5f);
    m.hh1 = m.hh0 + m.heavy;

    /* Double lines: two light strokes separated by gap >= light (or 1px on tiny cells). */
    float gap = m.light;
    if (m.cw < 2.0f * m.light + gap) {
        gap = (m.cw > 2.0f * m.light) ? (m.cw - 2.0f * m.light) : 0.0f;
    }
    float dv_total = 2.0f * m.light + gap;
    m.dv_l0 = x0 + floorf((m.cw - dv_total) * 0.5f);
    m.dv_l1 = m.dv_l0 + m.light;
    m.dv_r1 = m.dv_l0 + dv_total;
    m.dv_r0 = m.dv_r1 - m.light;

    gap = m.light;
    if (m.ch < 2.0f * m.light + gap) {
        gap = (m.ch > 2.0f * m.light) ? (m.ch - 2.0f * m.light) : 0.0f;
    }
    float dh_total = 2.0f * m.light + gap;
    m.dh_t0 = y0 + floorf((m.ch - dh_total) * 0.5f);
    m.dh_t1 = m.dh_t0 + m.light;
    m.dh_b1 = m.dh_t0 + dh_total;
    m.dh_b0 = m.dh_b1 - m.light;

    return m;
}

static void emit_box_arms(SpriteGeometry *g, const BoxMetrics *m, BoxArms a)
{
    /* Compute the junction bounds for single (light/heavy) arms. */
    float jx0 = m->lv0, jx1 = m->lv1;
    if (a.t == ARM_DOUBLE || a.b == ARM_DOUBLE) {
        jx0 = m->dv_l0;
        jx1 = m->dv_r1;
    } else if (a.t == ARM_HEAVY || a.b == ARM_HEAVY) {
        jx0 = m->hv0;
        jx1 = m->hv1;
    }

    float jy0 = m->lh0, jy1 = m->lh1;
    if (a.l == ARM_DOUBLE || a.r == ARM_DOUBLE) {
        jy0 = m->dh_t0;
        jy1 = m->dh_b1;
    } else if (a.l == ARM_HEAVY || a.r == ARM_HEAVY) {
        jy0 = m->hh0;
        jy1 = m->hh1;
    }

    /* Full straight single strokes when opposing arms match cleanly. */
    if (a.l == ARM_LIGHT && a.r == ARM_LIGHT && a.t != ARM_DOUBLE && a.b != ARM_DOUBLE) {
        push_rect(g, m->x0, m->lh0, m->x1, m->lh1, 255);
    } else if (a.l == ARM_HEAVY && a.r == ARM_HEAVY && a.t != ARM_DOUBLE && a.b != ARM_DOUBLE) {
        push_rect(g, m->x0, m->hh0, m->x1, m->hh1, 255);
    } else {
        if (a.l == ARM_LIGHT) {
            push_rect(g, m->x0, m->lh0, jx1, m->lh1, 255);
        } else if (a.l == ARM_HEAVY) {
            push_rect(g, m->x0, m->hh0, jx1, m->hh1, 255);
        }
        if (a.r == ARM_LIGHT) {
            push_rect(g, jx0, m->lh0, m->x1, m->lh1, 255);
        } else if (a.r == ARM_HEAVY) {
            push_rect(g, jx0, m->hh0, m->x1, m->hh1, 255);
        }
    }

    if (a.t == ARM_LIGHT && a.b == ARM_LIGHT && a.l != ARM_DOUBLE && a.r != ARM_DOUBLE) {
        push_rect(g, m->lv0, m->y0, m->lv1, m->y1, 255);
    } else if (a.t == ARM_HEAVY && a.b == ARM_HEAVY && a.l != ARM_DOUBLE && a.r != ARM_DOUBLE) {
        push_rect(g, m->hv0, m->y0, m->hv1, m->y1, 255);
    } else {
        if (a.t == ARM_LIGHT) {
            push_rect(g, m->lv0, m->y0, m->lv1, jy1, 255);
        } else if (a.t == ARM_HEAVY) {
            push_rect(g, m->hv0, m->y0, m->hv1, jy1, 255);
        }
        if (a.b == ARM_LIGHT) {
            push_rect(g, m->lv0, jy0, m->lv1, m->y1, 255);
        } else if (a.b == ARM_HEAVY) {
            push_rect(g, m->hv0, jy0, m->hv1, m->y1, 255);
        }
    }

    /* Double-line horizontal arms (top rail dh_t, bottom rail dh_b). */
    bool h_both_double = (a.l == ARM_DOUBLE && a.r == ARM_DOUBLE);
    bool v_both_double = (a.t == ARM_DOUBLE && a.b == ARM_DOUBLE);

    if (h_both_double && a.t != ARM_DOUBLE && a.b != ARM_DOUBLE) {
        /* ═, ╤, ╧, ╪: continuous horizontal double rails across full cell. */
        push_rect(g, m->x0, m->dh_t0, m->x1, m->dh_t1, 255);
        push_rect(g, m->x0, m->dh_b0, m->x1, m->dh_b1, 255);
        if (a.t == ARM_LIGHT) {
            push_rect(g, m->lv0, m->y0, m->lv1, m->dh_t1, 255);
        }
        if (a.b == ARM_LIGHT) {
            push_rect(g, m->lv0, m->dh_b0, m->lv1, m->y1, 255);
        }
        if (a.t == ARM_LIGHT && a.b == ARM_LIGHT) {
            /* ╪: single vertical line passes cleanly through center gap. */
            push_rect(g, m->lv0, m->dh_t1, m->lv1, m->dh_b0, 255);
        }
    } else {
        if (a.l == ARM_DOUBLE) {
            float tx1 = (a.t == ARM_DOUBLE) ? m->dv_l1 : jx1;
            float bx1 = (a.b == ARM_DOUBLE) ? m->dv_l1 : jx1;
            push_rect(g, m->x0, m->dh_t0, tx1, m->dh_t1, 255);
            push_rect(g, m->x0, m->dh_b0, bx1, m->dh_b1, 255);
        }
        if (a.r == ARM_DOUBLE) {
            float tx0 = (a.t == ARM_DOUBLE) ? m->dv_r0 : jx0;
            float bx0 = (a.b == ARM_DOUBLE) ? m->dv_r0 : jx0;
            push_rect(g, tx0, m->dh_t0, m->x1, m->dh_t1, 255);
            push_rect(g, bx0, m->dh_b0, m->x1, m->dh_b1, 255);
        }
    }

    /* Double-line vertical arms (left rail dv_l, right rail dv_r). */
    if (v_both_double && a.l != ARM_DOUBLE && a.r != ARM_DOUBLE) {
        /* ║, ╟, ╢, ╫: continuous vertical double rails across full cell. */
        push_rect(g, m->dv_l0, m->y0, m->dv_l1, m->y1, 255);
        push_rect(g, m->dv_r0, m->y0, m->dv_r1, m->y1, 255);
        if (a.l == ARM_LIGHT) {
            push_rect(g, m->x0, m->lh0, m->dv_l1, m->lh1, 255);
        }
        if (a.r == ARM_LIGHT) {
            push_rect(g, m->dv_r0, m->lh0, m->x1, m->lh1, 255);
        }
        if (a.l == ARM_LIGHT && a.r == ARM_LIGHT) {
            /* ╫: single horizontal line passes cleanly through center gap. */
            push_rect(g, m->dv_l1, m->lh0, m->dv_r0, m->lh1, 255);
        }
    } else {
        if (a.t == ARM_DOUBLE) {
            float ly1 = (a.l == ARM_DOUBLE) ? m->dh_t1 : jy1;
            float ry1 = (a.r == ARM_DOUBLE) ? m->dh_t1 : jy1;
            push_rect(g, m->dv_l0, m->y0, m->dv_l1, ly1, 255);
            push_rect(g, m->dv_r0, m->y0, m->dv_r1, ry1, 255);
        }
        if (a.b == ARM_DOUBLE) {
            float ly0 = (a.l == ARM_DOUBLE) ? m->dh_b0 : jy0;
            float ry0 = (a.r == ARM_DOUBLE) ? m->dh_b0 : jy0;
            push_rect(g, m->dv_l0, ly0, m->dv_l1, m->y1, 255);
            push_rect(g, m->dv_r0, ry0, m->dv_r1, m->y1, 255);
        }
    }
}

static void emit_dashed_line(SpriteGeometry *g, const BoxMetrics *m,
                             bool vertical, bool heavy, int dashes)
{
    float t = heavy ? m->heavy : m->light;
    float span = vertical ? m->ch : m->cw;
    if (dashes < 1 || span <= 0.0f) {
        return;
    }

    float step = span / (float)dashes;
    float dash_len = floorf(step * 0.6f + 0.5f);
    if (dash_len < 1.0f) {
        dash_len = 1.0f;
    }
    if (dash_len > step) {
        dash_len = step;
    }

    float perp0 = vertical ? (heavy ? m->hv0 : m->lv0) : (heavy ? m->hh0 : m->lh0);
    float perp1 = perp0 + t;
    float start = vertical ? m->y0 : m->x0;

    for (int i = 0; i < dashes; i++) {
        float d0 = start + floorf(((float)i + 0.2f) * step + 0.5f);
        float d1 = d0 + dash_len;
        if (i == 0 && d0 < start) {
            d0 = start;
        }
        float end_bound = vertical ? m->y1 : m->x1;
        if (d1 > end_bound) {
            d1 = end_bound;
        }
        if (vertical) {
            push_rect(g, perp0, d0, perp1, d1, 255);
        } else {
            push_rect(g, d0, perp0, d1, perp1, 255);
        }
    }
}

/* Rounded corners (╭ ╮ ╯ ╰ U+256D..U+2570) with flush straight lead-ins so
 * they connect seamlessly to neighboring ─ and │ cells. */
static void emit_rounded_corner(SpriteGeometry *g, const BoxMetrics *m, uint32_t cp)
{
    float cx = (m->lv0 + m->lv1) * 0.5f;
    float cy = (m->lh0 + m->lh1) * 0.5f;
    float max_r = (m->cw < m->ch ? m->cw : m->ch) * 0.5f;
    float r = max_r * 0.85f;
    if (r < m->light) {
        /* Cell too tiny for curve: fall back to flush square corner. */
        BoxArms a = {0, 0, 0, 0};
        if (cp == 0x256D) { a.r = ARM_LIGHT; a.b = ARM_LIGHT; }
        if (cp == 0x256E) { a.l = ARM_LIGHT; a.b = ARM_LIGHT; }
        if (cp == 0x256F) { a.l = ARM_LIGHT; a.t = ARM_LIGHT; }
        if (cp == 0x2570) { a.r = ARM_LIGHT; a.t = ARM_LIGHT; }
        emit_box_arms(g, m, a);
        return;
    }

    float half_t = m->light * 0.5f;
    float r_in = r - half_t;
    float r_out = r + half_t;
    if (r_in < 0.0f) {
        r_in = 0.0f;
    }

    /* Arc center (ox, oy) and angle range [a0, a1]. */
    float ox = cx, oy = cy;
    float a0 = 0.0f, a1 = 0.0f;
    const float pi = 3.14159265358979323846f;

    if (cp == 0x256D) { /* ╭ right + bottom */
        ox = cx + r;
        oy = cy + r;
        a0 = pi;
        a1 = 1.5f * pi;
        push_rect(g, ox, m->lh0, m->x1, m->lh1, 255);
        push_rect(g, m->lv0, oy, m->lv1, m->y1, 255);
    } else if (cp == 0x256E) { /* ╮ left + bottom */
        ox = cx - r;
        oy = cy + r;
        a0 = 1.5f * pi;
        a1 = 2.0f * pi;
        push_rect(g, m->x0, m->lh0, ox, m->lh1, 255);
        push_rect(g, m->lv0, oy, m->lv1, m->y1, 255);
    } else if (cp == 0x256F) { /* ╯ left + top */
        ox = cx - r;
        oy = cy - r;
        a0 = 0.0f;
        a1 = 0.5f * pi;
        push_rect(g, m->x0, m->lh0, ox, m->lh1, 255);
        push_rect(g, m->lv0, m->y0, m->lv1, oy, 255);
    } else { /* 2570 ╰ right + top */
        ox = cx + r;
        oy = cy - r;
        a0 = 0.5f * pi;
        a1 = pi;
        push_rect(g, ox, m->lh0, m->x1, m->lh1, 255);
        push_rect(g, m->lv0, m->y0, m->lv1, oy, 255);
    }

    const int segs = 10; /* 20 triangles <= SPRITE_MAX_TRIS (32) */
    for (int i = 0; i < segs; i++) {
        float t0 = a0 + (a1 - a0) * ((float)i / (float)segs);
        float t1 = a0 + (a1 - a0) * ((float)(i + 1) / (float)segs);
        float c0 = cosf(t0), s0 = sinf(t0);
        float c1 = cosf(t1), s1 = sinf(t1);

        push_quad(g,
                  ox + r_in * c0, oy + r_in * s0,
                  ox + r_out * c0, oy + r_out * s0,
                  ox + r_out * c1, oy + r_out * s1,
                  ox + r_in * c1, oy + r_in * s1,
                  255);
    }
}

static void build_box_drawing(SpriteGeometry *g, uint32_t cp,
                              float x0, float y0, float x1, float y1,
                              float scale)
{
    BoxMetrics m = compute_box_metrics(x0, y0, x1, y1, scale);

    /* Dashed lines */
    if (cp >= 0x2504 && cp <= 0x250B) {
        bool heavy = (cp & 1u) != 0;
        bool vertical = (cp == 0x2506 || cp == 0x2507 || cp == 0x250A || cp == 0x250B);
        int dashes = (cp >= 0x2508) ? 4 : 3;
        emit_dashed_line(g, &m, vertical, heavy, dashes);
        return;
    }
    if (cp >= 0x254C && cp <= 0x254F) {
        bool heavy = (cp & 1u) != 0;
        bool vertical = (cp >= 0x254E);
        emit_dashed_line(g, &m, vertical, heavy, 2);
        return;
    }

    /* Rounded corners */
    if (cp >= 0x256D && cp <= 0x2570) {
        emit_rounded_corner(g, &m, cp);
        return;
    }

    /* Diagonals */
    if (cp == 0x2571 || cp == 0x2573) { /* ╱ or ╳ */
        push_segment_clamped(g, x0, y1, x1, y0, m.light, x0, y0, x1, y1);
    }
    if (cp == 0x2572 || cp == 0x2573) { /* ╲ or ╳ */
        push_segment_clamped(g, x0, y0, x1, y1, m.light, x0, y0, x1, y1);
    }
    if (cp >= 0x2571 && cp <= 0x2573) {
        return;
    }

    BoxArms arms;
    if (lookup_box_arms(cp, &arms)) {
        emit_box_arms(g, &m, arms);
    }
}

/* --------------------------------------------------------------------------
 * Block Elements (U+2580..U+259F)
 * -------------------------------------------------------------------------- */

static void build_block_element(SpriteGeometry *g, uint32_t cp,
                                float x0, float y0, float x1, float y1)
{
    float cw = x1 - x0;
    float ch = y1 - y0;
    float mx = x0 + floorf(cw * 0.5f + 0.5f);
    float my = y0 + floorf(ch * 0.5f + 0.5f);

    if (cp == 0x2580) { /* ▀ upper half */
        push_rect(g, x0, y0, x1, my, 255);
        return;
    }
    if (cp >= 0x2581 && cp <= 0x2587) { /* ▁..▇ lower 1/8..7/8 */
        float frac = (float)(cp - 0x2580u) / 8.0f;
        float top = y1 - floorf(ch * frac + 0.5f);
        if (top < y0) {
            top = y0;
        }
        push_rect(g, x0, top, x1, y1, 255);
        return;
    }
    if (cp == 0x2588) { /* █ full block */
        push_rect(g, x0, y0, x1, y1, 255);
        return;
    }
    if (cp >= 0x2589 && cp <= 0x258F) { /* ▉..▏ left 7/8..1/8 */
        float frac = (float)(0x2590u - cp) / 8.0f;
        float right = x0 + floorf(cw * frac + 0.5f);
        if (right > x1) {
            right = x1;
        }
        push_rect(g, x0, y0, right, y1, 255);
        return;
    }
    if (cp == 0x2590) { /* ▐ right half */
        push_rect(g, mx, y0, x1, y1, 255);
        return;
    }
    if (cp == 0x2591) { /* ░ light shade 25% */
        push_rect(g, x0, y0, x1, y1, 64);
        return;
    }
    if (cp == 0x2592) { /* ▒ medium shade 50% */
        push_rect(g, x0, y0, x1, y1, 128);
        return;
    }
    if (cp == 0x2593) { /* ▓ dark shade 75% */
        push_rect(g, x0, y0, x1, y1, 192);
        return;
    }
    if (cp == 0x2594) { /* ▔ upper 1/8 */
        float h8 = floorf(ch / 8.0f + 0.5f);
        if (h8 < 1.0f) {
            h8 = 1.0f;
        }
        push_rect(g, x0, y0, x1, y0 + h8, 255);
        return;
    }
    if (cp == 0x2595) { /* ▕ right 1/8 */
        float w8 = floorf(cw / 8.0f + 0.5f);
        if (w8 < 1.0f) {
            w8 = 1.0f;
        }
        push_rect(g, x1 - w8, y0, x1, y1, 255);
        return;
    }

    /* Quadrants (U+2596..U+259F) */
    uint8_t mask = 0; /* bit 0=TL, 1=TR, 2=BL, 3=BR */
    switch (cp) {
    case 0x2596: mask = 0x4; break; /* ▖ BL */
    case 0x2597: mask = 0x8; break; /* ▗ BR */
    case 0x2598: mask = 0x1; break; /* ▘ TL */
    case 0x2599: mask = 0xD; break; /* ▙ TL+BL+BR */
    case 0x259A: mask = 0x9; break; /* ▚ TL+BR */
    case 0x259B: mask = 0x7; break; /* ▛ TL+TR+BL */
    case 0x259C: mask = 0xB; break; /* ▜ TL+TR+BR */
    case 0x259D: mask = 0x2; break; /* ▝ TR */
    case 0x259E: mask = 0x6; break; /* ▞ TR+BL */
    case 0x259F: mask = 0xE; break; /* ▟ TR+BL+BR */
    default: return;
    }
    if (mask & 0x1) { push_rect(g, x0, y0, mx, my, 255); }
    if (mask & 0x2) { push_rect(g, mx, y0, x1, my, 255); }
    if (mask & 0x4) { push_rect(g, x0, my, mx, y1, 255); }
    if (mask & 0x8) { push_rect(g, mx, my, x1, y1, 255); }
}

/* --------------------------------------------------------------------------
 * Braille Patterns (U+2800..U+28FF)
 * -------------------------------------------------------------------------- */

static void build_braille(SpriteGeometry *g, uint32_t cp,
                          float x0, float y0, float x1, float y1)
{
    uint32_t bits = cp - 0x2800u;
    if (bits == 0) {
        return;
    }

    float cw = x1 - x0;
    float ch = y1 - y0;
    if (cw <= 0.0f || ch <= 0.0f) {
        return;
    }

    /* Partition cell into 2 cols x 4 rows with crisp inter-dot gaps. */
    float col_step = cw / 2.0f;
    float row_step = ch / 4.0f;
    float dot_w = floorf(col_step * 0.6f);
    float dot_h = floorf(row_step * 0.6f);
    if (dot_w < 1.0f) {
        dot_w = 1.0f;
    }
    if (dot_h < 1.0f) {
        dot_h = 1.0f;
    }
    if (dot_w > col_step) {
        dot_w = col_step;
    }
    if (dot_h > row_step) {
        dot_h = row_step;
    }

    float col_x[2];
    col_x[0] = x0 + floorf((col_step - dot_w) * 0.5f);
    col_x[1] = x0 + floorf(col_step + (col_step - dot_w) * 0.5f);

    float row_y[4];
    for (int r = 0; r < 4; r++) {
        row_y[r] = y0 + floorf((float)r * row_step + (row_step - dot_h) * 0.5f);
    }

    /* Standard Unicode Braille bit -> (col, row) mapping:
     * bit 0 (dot 1): (0, 0), bit 1 (dot 2): (0, 1), bit 2 (dot 3): (0, 2)
     * bit 3 (dot 4): (1, 0), bit 4 (dot 5): (1, 1), bit 5 (dot 6): (1, 2)
     * bit 6 (dot 7): (0, 3), bit 7 (dot 8): (1, 3) */
    static const uint8_t dot_col[8] = {0, 0, 0, 1, 1, 1, 0, 1};
    static const uint8_t dot_row[8] = {0, 1, 2, 0, 1, 2, 3, 3};

    for (int i = 0; i < 8; i++) {
        if ((bits & (1u << i)) != 0) {
            float dx = col_x[dot_col[i]];
            float dy = row_y[dot_row[i]];
            push_rect(g, dx, dy, dx + dot_w, dy + dot_h, 255);
        }
    }
}

/* --------------------------------------------------------------------------
 * Powerline Triangles, Chevrons & Rounded Pill Caps (U+E0B0..U+E0B7)
 * -------------------------------------------------------------------------- */

static void emit_powerline_pill_filled(SpriteGeometry *g,
                                       float x0, float y0,
                                       float x1, float y1,
                                       bool right_side)
{
    const float pi = 3.14159265358979323846f;
    const int segs = 16; /* 16 triangles <= SPRITE_MAX_TRIS (32) */
    float cw = x1 - x0;
    float ch = y1 - y0;
    float my = y0 + ch * 0.5f;
    float ry = ch * 0.5f;
    float anchor_x = right_side ? x0 : x1;
    float dir = right_side ? 1.0f : -1.0f;

    float prev_x = anchor_x;
    float prev_y = y0;
    for (int i = 1; i <= segs; i++) {
        float px, py;
        if (i == segs) {
            px = anchor_x;
            py = y1;
        } else if (i == segs / 2) {
            px = right_side ? x1 : x0;
            py = my;
        } else {
            float a = -0.5f * pi + pi * ((float)i / (float)segs);
            px = clampf(anchor_x + dir * cw * cosf(a), x0, x1);
            py = clampf(my + ry * sinf(a), y0, y1);
        }
        push_tri(g, anchor_x, my, prev_x, prev_y, px, py, 255);
        prev_x = px;
        prev_y = py;
    }
}

static void emit_powerline_pill_line(SpriteGeometry *g,
                                     float x0, float y0,
                                     float x1, float y1,
                                     float thickness,
                                     bool right_side)
{
    const float pi = 3.14159265358979323846f;
    const int segs = 16; /* 16 quads = 32 triangles <= SPRITE_MAX_TRIS (32) */
    float cw = x1 - x0;
    float ch = y1 - y0;
    float my = y0 + ch * 0.5f;
    float half_t = thickness * 0.5f;
    float rx_c = (cw > half_t) ? (cw - half_t) : 0.0f;
    float ry_c = (ch * 0.5f > half_t) ? (ch * 0.5f - half_t) : 0.0f;
    float anchor_x = right_side ? x0 : x1;
    float dir = right_side ? 1.0f : -1.0f;

    float prev_ix = 0.0f, prev_iy = 0.0f;
    float prev_ox = 0.0f, prev_oy = 0.0f;

    for (int i = 0; i <= segs; i++) {
        float px, py, nx, ny;
        if (i == 0) {
            px = anchor_x;
            py = my - ry_c;
            nx = 0.0f;
            ny = -1.0f;
        } else if (i == segs) {
            px = anchor_x;
            py = my + ry_c;
            nx = 0.0f;
            ny = 1.0f;
        } else if (i == segs / 2) {
            px = anchor_x + dir * rx_c;
            py = my;
            nx = dir;
            ny = 0.0f;
        } else {
            float a = -0.5f * pi + pi * ((float)i / (float)segs);
            float ca = cosf(a);
            float sa = sinf(a);
            px = anchor_x + dir * rx_c * ca;
            py = my + ry_c * sa;
            /* Outward normal for ellipse (dir*rx_c*cos(a), ry_c*sin(a)) */
            nx = dir * ry_c * ca;
            ny = rx_c * sa;
            float nlen = sqrtf(nx * nx + ny * ny);
            if (nlen > 1e-5f) {
                nx /= nlen;
                ny /= nlen;
            } else {
                nx = dir;
                ny = 0.0f;
            }
        }

        float ox = clampf(px + nx * half_t, x0, x1);
        float oy = clampf(py + ny * half_t, y0, y1);
        float ix = clampf(px - nx * half_t, x0, x1);
        float iy = clampf(py - ny * half_t, y0, y1);

        if (i > 0) {
            push_quad(g, prev_ix, prev_iy, prev_ox, prev_oy, ox, oy, ix, iy, 255);
        }
        prev_ix = ix;
        prev_iy = iy;
        prev_ox = ox;
        prev_oy = oy;
    }
}

static void build_powerline(SpriteGeometry *g, uint32_t cp,
                            float x0, float y0, float x1, float y1,
                            float scale)
{
    float cw = x1 - x0;
    float ch = y1 - y0;
    float my = y0 + ch * 0.5f;
    float light = 1.0f;
    float heavy = 2.0f;
    compute_stroke_metrics(cw, ch, scale, &light, &heavy);
    (void)heavy;

    switch (cp) {
    case 0xE0B0: /*  filled right triangle */
        push_tri(g, x0, y0, x1, my, x0, y1, 255);
        break;
    case 0xE0B1: /*  right chevron */
        push_segment_clamped(g, x0, y0, x1, my, light, x0, y0, x1, y1);
        push_segment_clamped(g, x1, my, x0, y1, light, x0, y0, x1, y1);
        break;
    case 0xE0B2: /*  filled left triangle */
        push_tri(g, x1, y0, x0, my, x1, y1, 255);
        break;
    case 0xE0B3: /*  left chevron */
        push_segment_clamped(g, x1, y0, x0, my, light, x0, y0, x1, y1);
        push_segment_clamped(g, x0, my, x1, y1, light, x0, y0, x1, y1);
        break;
    case 0xE0B4: /*  filled right half-circle pill */
        emit_powerline_pill_filled(g, x0, y0, x1, y1, true);
        break;
    case 0xE0B5: /*  right curved thin line */
        emit_powerline_pill_line(g, x0, y0, x1, y1, light, true);
        break;
    case 0xE0B6: /*  filled left half-circle pill */
        emit_powerline_pill_filled(g, x0, y0, x1, y1, false);
        break;
    case 0xE0B7: /*  left curved thin line */
        emit_powerline_pill_line(g, x0, y0, x1, y1, light, false);
        break;
    default:
        break;
    }
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

bool sprite_is_supported(uint32_t codepoint)
{
    return (codepoint >= 0x2500u && codepoint <= 0x257Fu) ||
           (codepoint >= 0x2580u && codepoint <= 0x259Fu) ||
           (codepoint >= 0x2800u && codepoint <= 0x28FFu) ||
           (codepoint >= 0xE0B0u && codepoint <= 0xE0B7u);
}

bool sprite_build_geometry(uint32_t cp,
                           float x,
                           float y,
                           float w,
                           float h,
                           float scale,
                           SpriteGeometry *out)
{
    if (out == NULL || !sprite_is_supported(cp)) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    if (w <= 0.0f || h <= 0.0f) {
        return true;
    }

    /* Snap cell boundaries using edge rounding so adjacent cells share the
     * exact same integer boundary coordinate (zero 1px seams). */
    float x0 = floorf(x + 0.5f);
    float y0 = floorf(y + 0.5f);
    float x1 = floorf(x + w + 0.5f);
    float y1 = floorf(y + h + 0.5f);
    if (x1 <= x0 || y1 <= y0) {
        return true;
    }

    if (cp >= 0x2500u && cp <= 0x257Fu) {
        build_box_drawing(out, cp, x0, y0, x1, y1, scale);
    } else if (cp >= 0x2580u && cp <= 0x259Fu) {
        build_block_element(out, cp, x0, y0, x1, y1);
    } else if (cp >= 0x2800u && cp <= 0x28FFu) {
        build_braille(out, cp, x0, y0, x1, y1);
    } else if (cp >= 0xE0B0u && cp <= 0xE0B7u) {
        build_powerline(out, cp, x0, y0, x1, y1, scale);
    }

    return true;
}

int sprite_build_rects(uint32_t cp,
                       float x,
                       float y,
                       float w,
                       float h,
                       float scale,
                       SDL_FRect *out_rects,
                       int max_rects)
{
    if (out_rects == NULL || max_rects <= 0) {
        return 0;
    }
    SpriteGeometry g;
    if (!sprite_build_geometry(cp, x, y, w, h, scale, &g)) {
        return 0;
    }
    int n = (g.rect_count < max_rects) ? g.rect_count : max_rects;
    for (int i = 0; i < n; i++) {
        out_rects[i] = g.rects[i].rect;
    }
    return n;
}

bool sprite_draw(SDL_Renderer *ren,
                 uint32_t cp,
                 SDL_FRect cell_rect,
                 SDL_Color fg,
                 float scale)
{
    if (!sprite_is_supported(cp)) {
        return false;
    }
    if (ren == NULL) {
        return true;
    }

    SpriteGeometry g;
    if (!sprite_build_geometry(cp, cell_rect.x, cell_rect.y,
                               cell_rect.w, cell_rect.h, scale, &g)) {
        return false;
    }

    if (g.rect_count > 0) {
        bool need_blend = false;
        for (int i = 0; i < g.rect_count; i++) {
            if (g.rects[i].alpha < 255) {
                need_blend = true;
                break;
            }
        }
        if (need_blend || fg.a < 255) {
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        }

        uint8_t cur_alpha = 255;
        bool alpha_set = false;
        for (int i = 0; i < g.rect_count; i++) {
            uint8_t eff_a = (uint8_t)(((unsigned)fg.a * (unsigned)g.rects[i].alpha) / 255u);
            if (!alpha_set || eff_a != cur_alpha) {
                SDL_SetRenderDrawColor(ren, fg.r, fg.g, fg.b, eff_a);
                cur_alpha = eff_a;
                alpha_set = true;
            }
            SDL_RenderFillRect(ren, &g.rects[i].rect);
        }
    }

    if (g.tri_count > 0) {
        SDL_Vertex verts[SPRITE_MAX_TRIS * 3];
        int vc = 0;
        for (int i = 0; i < g.tri_count; i++) {
            const SpriteTri *t = &g.tris[i];
            float eff_a = ((float)fg.a * (float)t->alpha) / (255.0f * 255.0f);
            SDL_FColor col = {
                (float)fg.r / 255.0f,
                (float)fg.g / 255.0f,
                (float)fg.b / 255.0f,
                eff_a
            };
            verts[vc].position.x = t->x0;
            verts[vc].position.y = t->y0;
            verts[vc].color = col;
            verts[vc].tex_coord.x = 0.0f;
            verts[vc].tex_coord.y = 0.0f;
            vc++;

            verts[vc].position.x = t->x1;
            verts[vc].position.y = t->y1;
            verts[vc].color = col;
            verts[vc].tex_coord.x = 0.0f;
            verts[vc].tex_coord.y = 0.0f;
            vc++;

            verts[vc].position.x = t->x2;
            verts[vc].position.y = t->y2;
            verts[vc].color = col;
            verts[vc].tex_coord.x = 0.0f;
            verts[vc].tex_coord.y = 0.0f;
            vc++;
        }
        if (fg.a < 255) {
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        }
        SDL_RenderGeometry(ren, NULL, verts, vc, NULL, 0);
    }

    return true;
}
