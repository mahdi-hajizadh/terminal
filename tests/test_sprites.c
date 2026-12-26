#include "terminal/sprites.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static bool nearly_eq(float a, float b)
{
    return fabsf(a - b) < 1e-3f;
}

static bool has_edge_rect(const SpriteGeometry *g,
                          float edge_x0, float edge_y0,
                          float edge_x1, float edge_y1,
                          bool match_left, bool match_right,
                          bool match_top, bool match_bottom)
{
    for (int i = 0; i < g->rect_count; i++) {
        SDL_FRect r = g->rects[i].rect;
        if (match_left && !nearly_eq(r.x, edge_x0)) { continue; }
        if (match_right && !nearly_eq(r.x + r.w, edge_x1)) { continue; }
        if (match_top && !nearly_eq(r.y, edge_y0)) { continue; }
        if (match_bottom && !nearly_eq(r.y + r.h, edge_y1)) { continue; }
        return true;
    }
    return false;
}

static void check_in_bounds(const SpriteGeometry *g,
                            float x0, float y0, float x1, float y1)
{
    for (int i = 0; i < g->rect_count; i++) {
        SDL_FRect r = g->rects[i].rect;
        CHECK(r.w > 0.0f && r.h > 0.0f);
        CHECK(r.x >= x0 - 1e-3f);
        CHECK(r.y >= y0 - 1e-3f);
        CHECK(r.x + r.w <= x1 + 1e-3f);
        CHECK(r.y + r.h <= y1 + 1e-3f);
    }
    for (int i = 0; i < g->tri_count; i++) {
        const SpriteTri *t = &g->tris[i];
        CHECK(t->x0 >= x0 - 1e-3f && t->x0 <= x1 + 1e-3f);
        CHECK(t->x1 >= x0 - 1e-3f && t->x1 <= x1 + 1e-3f);
        CHECK(t->x2 >= x0 - 1e-3f && t->x2 <= x1 + 1e-3f);
        CHECK(t->y0 >= y0 - 1e-3f && t->y0 <= y1 + 1e-3f);
        CHECK(t->y1 >= y0 - 1e-3f && t->y1 <= y1 + 1e-3f);
        CHECK(t->y2 >= y0 - 1e-3f && t->y2 <= y1 + 1e-3f);
    }
}

static void test_supported_ranges(void)
{
    /* All supported ranges */
    for (uint32_t cp = 0x2500u; cp <= 0x257Fu; cp++) {
        CHECK(sprite_is_supported(cp));
    }
    for (uint32_t cp = 0x2580u; cp <= 0x259Fu; cp++) {
        CHECK(sprite_is_supported(cp));
    }
    for (uint32_t cp = 0x2800u; cp <= 0x28FFu; cp++) {
        CHECK(sprite_is_supported(cp));
    }
    for (uint32_t cp = 0xE0B0u; cp <= 0xE0B7u; cp++) {
        CHECK(sprite_is_supported(cp));
    }

    /* Non-supported codepoints (ASCII, Persian/Arabic, neighbors, emoji) */
    CHECK(!sprite_is_supported('A'));
    CHECK(!sprite_is_supported(' '));
    CHECK(!sprite_is_supported('0'));
    CHECK(!sprite_is_supported(0x0633u)); /* س */
    CHECK(!sprite_is_supported(0x0644u)); /* ل */
    CHECK(!sprite_is_supported(0x0627u)); /* ا */
    CHECK(!sprite_is_supported(0x0645u)); /* م */
    CHECK(!sprite_is_supported(0x24FFu));
    CHECK(!sprite_is_supported(0x25A0u)); /* geometric shapes */
    CHECK(!sprite_is_supported(0x27FFu));
    CHECK(!sprite_is_supported(0x2900u));
    CHECK(!sprite_is_supported(0xE0AFu));
    CHECK(!sprite_is_supported(0xE0B8u));
    CHECK(!sprite_is_supported(0x1F600u));

    /* NULL renderer safety for unsupported returns false */
    SDL_Color fg = {255, 255, 255, 255};
    SDL_FRect cell = {0.0f, 0.0f, 10.0f, 20.0f};
    CHECK(!sprite_draw(NULL, 'A', cell, fg, 1.0f));
    CHECK(sprite_draw(NULL, 0x2500u, cell, fg, 1.0f));

    printf("PASS: test_supported_ranges\n");
}

static void test_all_sprites_build_in_bounds(void)
{
    const float scales[] = {1.0f, 1.25f, 1.5f, 2.0f};
    const float widths[] = {9.0f, 10.0f, 15.0f, 20.0f};
    const float heights[] = {18.0f, 20.0f, 30.0f, 40.0f};

    for (size_t s = 0; s < 4; s++) {
        float sc = scales[s];
        float w = widths[s];
        float h = heights[s];
        float x0 = 13.0f;
        float y0 = 27.0f;

        for (uint32_t cp = 0x2500u; cp <= 0x257Fu; cp++) {
            SpriteGeometry g;
            CHECK(sprite_build_geometry(cp, x0, y0, w, h, sc, &g));
            CHECK(g.rect_count + g.tri_count > 0);
            check_in_bounds(&g, x0, y0, x0 + w, y0 + h);
        }
        for (uint32_t cp = 0x2580u; cp <= 0x259Fu; cp++) {
            SpriteGeometry g;
            CHECK(sprite_build_geometry(cp, x0, y0, w, h, sc, &g));
            CHECK(g.rect_count > 0);
            check_in_bounds(&g, x0, y0, x0 + w, y0 + h);
        }
        for (uint32_t cp = 0x2800u; cp <= 0x28FFu; cp++) {
            SpriteGeometry g;
            CHECK(sprite_build_geometry(cp, x0, y0, w, h, sc, &g));
            int expected_dots = __builtin_popcount(cp - 0x2800u);
            CHECK(g.rect_count == expected_dots);
            check_in_bounds(&g, x0, y0, x0 + w, y0 + h);
        }
        for (uint32_t cp = 0xE0B0u; cp <= 0xE0B7u; cp++) {
            SpriteGeometry g;
            CHECK(sprite_build_geometry(cp, x0, y0, w, h, sc, &g));
            CHECK(g.tri_count > 0);
            check_in_bounds(&g, x0, y0, x0 + w, y0 + h);
        }
    }

    printf("PASS: test_all_sprites_build_in_bounds\n");
}

static void test_box_seams_and_thickness(void)
{
    const float w = 10.0f;
    const float h = 20.0f;
    const float x = 0.0f;
    const float y = 0.0f;

    /* At scale=1.0: light=1px, heavy=2px. At scale=2.0: light=2px, heavy=4px. */
    SpriteGeometry g_l1, g_h1, g_l2, g_h2;
    CHECK(sprite_build_geometry(0x2500u, x, y, w, h, 1.0f, &g_l1));
    CHECK(sprite_build_geometry(0x2501u, x, y, w, h, 1.0f, &g_h1));
    CHECK(sprite_build_geometry(0x2500u, x, y, w, h, 2.0f, &g_l2));
    CHECK(sprite_build_geometry(0x2501u, x, y, w, h, 2.0f, &g_h2));
    CHECK(g_l1.rect_count == 1 && nearly_eq(g_l1.rects[0].rect.h, 1.0f));
    CHECK(g_h1.rect_count == 1 && nearly_eq(g_h1.rects[0].rect.h, 2.0f));
    CHECK(g_l2.rect_count == 1 && nearly_eq(g_l2.rects[0].rect.h, 2.0f));
    CHECK(g_h2.rect_count == 1 && nearly_eq(g_h2.rects[0].rect.h, 4.0f));

    /* Adjacent horizontal box drawing: ┌ ─ ┐ meet flush with zero gap. */
    SpriteGeometry tl, horiz, tr, vert, bl, br;
    CHECK(sprite_build_geometry(0x250Cu, 0.0f, 0.0f, w, h, 1.0f, &tl));
    CHECK(sprite_build_geometry(0x2500u, w, 0.0f, w, h, 1.0f, &horiz));
    CHECK(sprite_build_geometry(0x2510u, 2.0f * w, 0.0f, w, h, 1.0f, &tr));
    CHECK(sprite_build_geometry(0x2502u, 0.0f, h, w, h, 1.0f, &vert));
    CHECK(sprite_build_geometry(0x2514u, 0.0f, 2.0f * h, w, h, 1.0f, &bl));
    CHECK(sprite_build_geometry(0x2518u, 2.0f * w, 2.0f * h, w, h, 1.0f, &br));

    /* ┌ right edge meets ─ left edge on the exact same Y span. */
    CHECK(has_edge_rect(&tl, 0.0f, 0.0f, w, h, false, true, false, false));
    CHECK(has_edge_rect(&horiz, w, 0.0f, 2.0f * w, h, true, true, false, false));
    CHECK(has_edge_rect(&tr, 2.0f * w, 0.0f, 3.0f * w, h, true, false, false, false));

    /* Find horizontal stroke Y of ─ and verify corners share exact Y. */
    float hy = horiz.rects[0].rect.y;
    float hh = horiz.rects[0].rect.h;
    bool tl_matched = false;
    for (int i = 0; i < tl.rect_count; i++) {
        SDL_FRect r = tl.rects[i].rect;
        if (nearly_eq(r.x + r.w, w) && nearly_eq(r.y, hy) && nearly_eq(r.h, hh)) {
            tl_matched = true;
        }
    }
    CHECK(tl_matched);

    /* ┌ bottom edge meets │ top edge on the exact same X span. */
    float vx = vert.rects[0].rect.x;
    float vw = vert.rects[0].rect.w;
    bool tl_v_matched = false;
    bool bl_v_matched = false;
    for (int i = 0; i < tl.rect_count; i++) {
        SDL_FRect r = tl.rects[i].rect;
        if (nearly_eq(r.y + r.h, h) && nearly_eq(r.x, vx) && nearly_eq(r.w, vw)) {
            tl_v_matched = true;
        }
    }
    for (int i = 0; i < bl.rect_count; i++) {
        SDL_FRect r = bl.rects[i].rect;
        if (nearly_eq(r.y, 2.0f * h) && nearly_eq(r.x, vx) && nearly_eq(r.w, vw)) {
            bl_v_matched = true;
        }
    }
    CHECK(tl_v_matched);
    CHECK(bl_v_matched);

    /* Fractional cell width seam test: adjacent cells share exact snapped edge. */
    SpriteGeometry f0, f1;
    CHECK(sprite_build_geometry(0x2500u, 0.0f, 0.0f, 10.4f, 20.0f, 1.0f, &f0));
    CHECK(sprite_build_geometry(0x2500u, 10.4f, 0.0f, 10.4f, 20.0f, 1.0f, &f1));
    CHECK(nearly_eq(f0.rects[0].rect.x + f0.rects[0].rect.w, f1.rects[0].rect.x));

    /* Rounded corners also meet neighbors flush on exact centerline. */
    SpriteGeometry rc;
    CHECK(sprite_build_geometry(0x256Du, 0.0f, 0.0f, w, h, 1.0f, &rc));
    bool rc_right = false, rc_bottom = false;
    for (int i = 0; i < rc.rect_count; i++) {
        SDL_FRect r = rc.rects[i].rect;
        if (nearly_eq(r.x + r.w, w) && nearly_eq(r.y, hy) && nearly_eq(r.h, hh)) {
            rc_right = true;
        }
        if (nearly_eq(r.y + r.h, h) && nearly_eq(r.x, vx) && nearly_eq(r.w, vw)) {
            rc_bottom = true;
        }
    }
    CHECK(rc_right && rc_bottom);
    CHECK(rc.tri_count > 0);

    /* Double-line corners and cross */
    SpriteGeometry d_tl, d_h, d_x;
    CHECK(sprite_build_geometry(0x2554u, 0.0f, 0.0f, w, h, 1.0f, &d_tl));
    CHECK(sprite_build_geometry(0x2550u, w, 0.0f, w, h, 1.0f, &d_h));
    CHECK(sprite_build_geometry(0x256Cu, 0.0f, 0.0f, w, h, 1.0f, &d_x));
    CHECK(d_h.rect_count == 2);
    CHECK(d_tl.rect_count == 4);
    CHECK(d_x.rect_count == 8);

    /* Check sprite_build_rects convenience helper */
    SDL_FRect rects[8];
    CHECK(sprite_build_rects(0x2550u, 0.0f, 0.0f, w, h, 1.0f, rects, 8) == 2);
    CHECK(sprite_build_rects('Z', 0.0f, 0.0f, w, h, 1.0f, rects, 8) == 0);
    CHECK(sprite_build_rects(0xE0B0u, 0.0f, 0.0f, w, h, 1.0f, rects, 8) == 0);

    printf("PASS: test_box_seams_and_thickness\n");
}

static void test_blocks_shades_and_quadrants(void)
{
    const float w = 16.0f;
    const float h = 32.0f;
    SpriteGeometry g;

    /* Full block fills exact cell */
    CHECK(sprite_build_geometry(0x2588u, 4.0f, 8.0f, w, h, 1.0f, &g));
    CHECK(g.rect_count == 1);
    CHECK(nearly_eq(g.rects[0].rect.x, 4.0f));
    CHECK(nearly_eq(g.rects[0].rect.y, 8.0f));
    CHECK(nearly_eq(g.rects[0].rect.w, w));
    CHECK(nearly_eq(g.rects[0].rect.h, h));
    CHECK(g.rects[0].alpha == 255);

    /* Lower 4/8 == bottom half, upper half == top half; meet flush */
    SpriteGeometry top, bot;
    CHECK(sprite_build_geometry(0x2580u, 0.0f, 0.0f, w, h, 1.0f, &top));
    CHECK(sprite_build_geometry(0x2584u, 0.0f, 0.0f, w, h, 1.0f, &bot));
    CHECK(nearly_eq(top.rects[0].rect.y + top.rects[0].rect.h, bot.rects[0].rect.y));

    /* Shades modulate alpha monotonically */
    SpriteGeometry s1, s2, s3;
    CHECK(sprite_build_geometry(0x2591u, 0.0f, 0.0f, w, h, 1.0f, &s1));
    CHECK(sprite_build_geometry(0x2592u, 0.0f, 0.0f, w, h, 1.0f, &s2));
    CHECK(sprite_build_geometry(0x2593u, 0.0f, 0.0f, w, h, 1.0f, &s3));
    CHECK(s1.rects[0].alpha < s2.rects[0].alpha);
    CHECK(s2.rects[0].alpha < s3.rects[0].alpha);
    CHECK(s3.rects[0].alpha < 255);

    /* Quadrants TL+TR+BL+BR sum to exact cell area */
    float area = 0.0f;
    const uint32_t quads[4] = {0x2598u, 0x259Du, 0x2596u, 0x2597u};
    for (int i = 0; i < 4; i++) {
        CHECK(sprite_build_geometry(quads[i], 0.0f, 0.0f, w, h, 1.0f, &g));
        CHECK(g.rect_count == 1);
        area += g.rects[0].rect.w * g.rects[0].rect.h;
    }
    CHECK(nearly_eq(area, w * h));

    printf("PASS: test_blocks_shades_and_quadrants\n");
}

static void test_braille_and_powerline(void)
{
    const float w = 10.0f;
    const float h = 20.0f;
    SpriteGeometry g;

    /* U+2800 blank Braille emits 0 rects; U+28FF full Braille emits 8 distinct dots. */
    CHECK(sprite_build_geometry(0x2800u, 0.0f, 0.0f, w, h, 1.0f, &g));
    CHECK(g.rect_count == 0);

    CHECK(sprite_build_geometry(0x28FFu, 0.0f, 0.0f, w, h, 1.0f, &g));
    CHECK(g.rect_count == 8);
    /* Verify no two dots overlap */
    for (int i = 0; i < 8; i++) {
        SDL_FRect a = g.rects[i].rect;
        for (int j = i + 1; j < 8; j++) {
            SDL_FRect b = g.rects[j].rect;
            bool sep = (a.x + a.w <= b.x + 1e-3f) || (b.x + b.w <= a.x + 1e-3f) ||
                       (a.y + a.h <= b.y + 1e-3f) || (b.y + b.h <= a.y + 1e-3f);
            CHECK(sep);
        }
    }

    /* Dot 1 (bit 0) is top-left; dot 8 (bit 7) is bottom-right. */
    SpriteGeometry d1, d8;
    CHECK(sprite_build_geometry(0x2801u, 0.0f, 0.0f, w, h, 1.0f, &d1));
    CHECK(sprite_build_geometry(0x2880u, 0.0f, 0.0f, w, h, 1.0f, &d8));
    CHECK(d1.rect_count == 1 && d8.rect_count == 1);
    CHECK(d1.rects[0].rect.x < d8.rects[0].rect.x);
    CHECK(d1.rects[0].rect.y < d8.rects[0].rect.y);

    /* Powerline filled right/left triangles span exact cell edges. */
    CHECK(sprite_build_geometry(0xE0B0u, 5.0f, 10.0f, w, h, 1.0f, &g));
    CHECK(g.tri_count == 1);
    CHECK(nearly_eq(g.tris[0].x0, 5.0f) && nearly_eq(g.tris[0].y0, 10.0f));
    CHECK(nearly_eq(g.tris[0].x1, 5.0f + w) && nearly_eq(g.tris[0].y1, 10.0f + h * 0.5f));
    CHECK(nearly_eq(g.tris[0].x2, 5.0f) && nearly_eq(g.tris[0].y2, 10.0f + h));

    CHECK(sprite_build_geometry(0xE0B2u, 5.0f, 10.0f, w, h, 1.0f, &g));
    CHECK(g.tri_count == 1);
    CHECK(nearly_eq(g.tris[0].x0, 5.0f + w) && nearly_eq(g.tris[0].y0, 10.0f));
    CHECK(nearly_eq(g.tris[0].x1, 5.0f) && nearly_eq(g.tris[0].y1, 10.0f + h * 0.5f));
    CHECK(nearly_eq(g.tris[0].x2, 5.0f + w) && nearly_eq(g.tris[0].y2, 10.0f + h));

    /* Powerline chevrons emit 4 triangles (2 quads). */
    CHECK(sprite_build_geometry(0xE0B1u, 0.0f, 0.0f, w, h, 1.0f, &g));
    CHECK(g.tri_count == 4);
    CHECK(sprite_build_geometry(0xE0B3u, 0.0f, 0.0f, w, h, 1.0f, &g));
    CHECK(g.tri_count == 4);

    /* Powerline rounded pill caps (Starship U+E0B4..U+E0B7). */
    const uint32_t pills[4] = {0xE0B4u, 0xE0B5u, 0xE0B6u, 0xE0B7u};
    for (int p = 0; p < 4; p++) {
        uint32_t cp = pills[p];
        float px0 = 5.0f, py0 = 10.0f;
        float px1 = px0 + w, py1 = py0 + h;
        CHECK(sprite_build_geometry(cp, px0, py0, w, h, 1.0f, &g));
        bool filled = (cp == 0xE0B4u || cp == 0xE0B6u);
        bool right_side = (cp == 0xE0B4u || cp == 0xE0B5u);
        CHECK(g.rect_count == 0);
        CHECK(filled ? (g.tri_count == 16) : (g.tri_count == 32));
        check_in_bounds(&g, px0, py0, px1, py1);

        /* Verify exact edge contact on top, bottom, anchor edge, and apex. */
        bool hit_top = false, hit_bot = false, hit_left = false, hit_right = false;
        bool hit_apex = false;
        for (int i = 0; i < g.tri_count; i++) {
            float xs[3] = {g.tris[i].x0, g.tris[i].x1, g.tris[i].x2};
            float ys[3] = {g.tris[i].y0, g.tris[i].y1, g.tris[i].y2};
            for (int k = 0; k < 3; k++) {
                if (nearly_eq(ys[k], py0)) { hit_top = true; }
                if (nearly_eq(ys[k], py1)) { hit_bot = true; }
                if (nearly_eq(xs[k], px0)) { hit_left = true; }
                if (nearly_eq(xs[k], px1)) { hit_right = true; }
                float apex_x = right_side ? px1 : px0;
                if (nearly_eq(xs[k], apex_x) && nearly_eq(ys[k], py0 + h * 0.5f)) {
                    hit_apex = true;
                }
            }
        }
        CHECK(hit_top && hit_bot && hit_left && hit_right && hit_apex);
    }

    printf("PASS: test_braille_and_powerline\n");
}

int main(void)
{
    test_supported_ranges();
    test_all_sprites_build_in_bounds();
    test_box_seams_and_thickness();
    test_blocks_shades_and_quadrants();
    test_braille_and_powerline();
    printf("ALL SPRITES TESTS PASSED\n");
    return 0;
}
