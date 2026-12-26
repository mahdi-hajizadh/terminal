#include "terminal/motion.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static bool nearly_eq(float a, float b, float eps)
{
    return fabsf(a - b) <= eps;
}

static void test_cursor_glide_and_snap(void)
{
    TermSmoothCursor c;
    motion_cursor_reset(&c);
    CHECK(!c.initialized && !c.active);
    CHECK(!motion_cursor_step(&c, 0.008f));

    /* First target initializes immediately with no animation. */
    motion_cursor_set_target(&c, 100.0f, 200.0f, false);
    CHECK(c.initialized && !c.active);
    CHECK(nearly_eq(c.x, 100.0f, 1e-4f) && nearly_eq(c.y, 200.0f, 1e-4f));

    /* Sub-epsilon move stays inactive. */
    motion_cursor_set_target(&c, 100.1f, 200.1f, false);
    CHECK(!c.active);

    /* Larger move activates smooth glide. */
    motion_cursor_set_target(&c, 200.0f, 240.0f, false);
    CHECK(c.active);
    CHECK(nearly_eq(c.target_x, 200.0f, 1e-4f));
    CHECK(nearly_eq(c.target_y, 240.0f, 1e-4f));

    /* Frame-rate independence: two 8ms steps match one 16ms step. */
    TermSmoothCursor a = c;
    TermSmoothCursor b = c;
    CHECK(motion_cursor_step(&a, 0.008f));
    CHECK(motion_cursor_step(&a, 0.008f));
    CHECK(motion_cursor_step(&b, 0.016f));
    CHECK(nearly_eq(a.x, b.x, 1e-3f) && nearly_eq(a.y, b.y, 1e-3f));

    /* Progress is monotonic and dt clamping caps huge spikes to 0.05s. */
    TermSmoothCursor huge = c;
    CHECK(motion_cursor_step(&huge, 10.0f));
    TermSmoothCursor clamped = c;
    CHECK(motion_cursor_step(&clamped, 0.05f));
    CHECK(nearly_eq(huge.x, clamped.x, 1e-4f));
    CHECK(huge.x > c.x && huge.x < c.target_x);

    /* Converges cleanly and settles to active=false (0% idle CPU). */
    int steps = 0;
    while (motion_cursor_step(&c, 0.008333f) && steps < 200) {
        steps++;
    }
    CHECK(!c.active);
    CHECK(steps > 5 && steps < 100);
    CHECK(nearly_eq(c.x, 200.0f, 1e-5f) && nearly_eq(c.y, 240.0f, 1e-5f));

    /* Explicit snap jumps instantly and clears active. */
    motion_cursor_set_target(&c, 10.0f, 20.0f, false);
    CHECK(c.active);
    motion_cursor_set_target(&c, 50.0f, 60.0f, true);
    CHECK(!c.active);
    CHECK(nearly_eq(c.x, 50.0f, 1e-5f) && nearly_eq(c.y, 60.0f, 1e-5f));

    /* Negative / NaN dt safety. */
    motion_cursor_set_target(&c, 150.0f, 60.0f, false);
    CHECK(motion_cursor_step(&c, -1.0f));
    CHECK(nearly_eq(c.x, 50.0f, 1e-5f));
    CHECK(motion_cursor_step(&c, (float)NAN));
    CHECK(nearly_eq(c.x, 50.0f, 1e-5f));

    /* NULL safety. */
    motion_cursor_reset(NULL);
    motion_cursor_set_target(NULL, 1.0f, 2.0f, false);
    CHECK(!motion_cursor_step(NULL, 0.008f));

    printf("PASS: test_cursor_glide_and_snap\n");
}

static void test_scroll_momentum_and_fade(void)
{
    TermSmoothScroll s;
    motion_scroll_reset(&s);
    CHECK(!s.active);
    CHECK(nearly_eq(s.px_cur, 0.0f, 1e-5f));
    CHECK(nearly_eq(s.scrollbar_alpha, 0.0f, 1e-5f));

    /* Clamping on add_delta (upper and lower bounds). */
    motion_scroll_add_delta(&s, 800.0f, 500.0f, 1000u);
    CHECK(s.active);
    CHECK(nearly_eq(s.px_target, 500.0f, 1e-5f));
    motion_scroll_add_delta(&s, -900.0f, 500.0f, 1000u);
    CHECK(nearly_eq(s.px_target, 0.0f, 1e-5f));

    /* Smooth scroll upward toward 300px. */
    motion_scroll_add_delta(&s, 300.0f, 500.0f, 1000u);
    Uint64 now = 1000u;
    CHECK(motion_scroll_step(&s, 0.008f, now));
    CHECK(s.px_cur > 0.0f && s.px_cur < 300.0f);
    CHECK(s.scrollbar_alpha > 0.0f);

    /* Advance until scroll position settles, verifying scrollbar stays visible during hold. */
    for (int i = 0; i < 60; i++) {
        now += 8u;
        CHECK(motion_scroll_step(&s, 0.008f, now));
    }
    CHECK(nearly_eq(s.px_cur, 300.0f, 1e-4f));
    CHECK(s.scrollbar_alpha > 0.9f);
    CHECK(s.active);

    /* Advance past 750ms hold -> scrollbar fades smoothly to 0 and settles. */
    now = 1000u + 760u;
    float prev_alpha = s.scrollbar_alpha;
    int fade_steps = 0;
    while (motion_scroll_step(&s, 0.016f, now) && fade_steps < 100) {
        now += 16u;
        CHECK(s.scrollbar_alpha <= prev_alpha + 1e-5f);
        prev_alpha = s.scrollbar_alpha;
        fade_steps++;
    }
    CHECK(!s.active);
    CHECK(nearly_eq(s.scrollbar_alpha, 0.0f, 1e-5f));
    CHECK(fade_steps >= 15 && fade_steps <= 35);

    /* Clamp helper shrinks both cur and target safely. */
    motion_scroll_set_target(&s, 400.0f, 500.0f, true, 2000u);
    CHECK(nearly_eq(s.px_cur, 400.0f, 1e-5f));
    CHECK(nearly_eq(s.px_target, 400.0f, 1e-5f));
    motion_scroll_clamp(&s, 150.0f);
    CHECK(nearly_eq(s.px_cur, 150.0f, 1e-5f));
    CHECK(nearly_eq(s.px_target, 150.0f, 1e-5f));

    /* Non-snap set_target activates motion. */
    motion_scroll_set_target(&s, 0.0f, 500.0f, false, 2000u);
    CHECK(s.active);
    CHECK(nearly_eq(s.px_target, 0.0f, 1e-5f));

    /* Negative max_px clamps safely to 0. */
    motion_scroll_add_delta(&s, 50.0f, -10.0f, 2000u);
    CHECK(nearly_eq(s.px_cur, 0.0f, 1e-5f));
    CHECK(nearly_eq(s.px_target, 0.0f, 1e-5f));

    /* NULL safety. */
    motion_scroll_reset(NULL);
    motion_scroll_add_delta(NULL, 10.0f, 100.0f, 0u);
    motion_scroll_set_target(NULL, 10.0f, 100.0f, false, 0u);
    motion_scroll_clamp(NULL, 100.0f);
    CHECK(!motion_scroll_step(NULL, 0.008f, 0u));

    printf("PASS: test_scroll_momentum_and_fade\n");
}

static void test_toast_lifecycle(void)
{
    TermToast t;
    memset(&t, 0, sizeof(t));
    float slide = 99.0f;
    CHECK(nearly_eq(motion_toast_eval(&t, 0u, &slide), 0.0f, 1e-5f));
    CHECK(nearly_eq(slide, 0.0f, 1e-5f));

    /* Show toast for 1000ms. */
    motion_toast_show(&t, "Copied", 0x89B4FAu, 1000u, 1000u);
    CHECK(t.active);
    CHECK(strcmp(t.text, "Copied") == 0);
    CHECK(t.accent_rgb == 0x89B4FAu);

    /* At t=0ms: alpha=0, full slide offset > 0. */
    float a0 = motion_toast_eval(&t, 1000u, &slide);
    CHECK(nearly_eq(a0, 0.0f, 1e-4f));
    CHECK(slide > 10.0f);

    /* Mid slide-in (80ms): monotonically rising alpha, decreasing slide. */
    float slide_mid = 0.0f;
    float a_mid = motion_toast_eval(&t, 1080u, &slide_mid);
    CHECK(a_mid > 0.5f && a_mid < 1.0f); /* cubic ease-out is > 0.5 at t=0.5 */
    CHECK(slide_mid > 0.0f && slide_mid < slide);

    /* Hold phase (400ms): alpha=1, slide=0. */
    float a_hold = motion_toast_eval(&t, 1400u, &slide);
    CHECK(nearly_eq(a_hold, 1.0f, 1e-4f));
    CHECK(nearly_eq(slide, 0.0f, 1e-4f));
    CHECK(t.active);

    /* Fade-out phase (870ms -> halfway through 260ms fade-out). */
    float a_out1 = motion_toast_eval(&t, 1870u, &slide);
    float a_out2 = motion_toast_eval(&t, 1950u, &slide);
    CHECK(a_out1 > 0.0f && a_out1 < 1.0f);
    CHECK(a_out2 > 0.0f && a_out2 < a_out1);
    CHECK(t.active);

    /* Finished (1000ms): alpha=0, active=false. */
    float a_done = motion_toast_eval(&t, 2000u, &slide);
    CHECK(nearly_eq(a_done, 0.0f, 1e-5f));
    CHECK(!t.active);

    /* Long text truncation safety (must remain NUL-terminated). */
    char long_msg[200];
    memset(long_msg, 'X', sizeof(long_msg) - 1u);
    long_msg[sizeof(long_msg) - 1u] = '\0';
    motion_toast_show(&t, long_msg, 0xA6E3A1u, 0u, 200u);
    CHECK(strlen(t.text) == MOTION_TOAST_TEXT_CAP - 1u);
    CHECK(t.text[MOTION_TOAST_TEXT_CAP - 1u] == '\0');

    /* Short duration scales slide-in and fade-out safely without NaN. */
    float a_short = motion_toast_eval(&t, 100u, &slide);
    CHECK(isfinite(a_short) && a_short >= 0.0f && a_short <= 1.0f);
    CHECK(isfinite(slide));

    /* NULL safety. */
    motion_toast_show(NULL, "ignored", 0u, 0u, 100u);
    CHECK(nearly_eq(motion_toast_eval(NULL, 0u, NULL), 0.0f, 1e-5f));

    printf("PASS: test_toast_lifecycle\n");
}

static void test_draw_null_safety(void)
{
    SDL_FRect rect = { 10.0f, 20.0f, 120.0f, 40.0f };
    SDL_Color c1 = { 137, 180, 250, 200 };
    SDL_Color c2 = { 30, 30, 46, 0 };

    ui_draw_rounded_rect(NULL, rect, 8.0f, c1);
    ui_draw_rounded_border(NULL, rect, 8.0f, 1.5f, c1);
    ui_draw_circle(NULL, 50.0f, 50.0f, 6.0f, c1);
    ui_draw_soft_shadow(NULL, rect, 8.0f, 12.0f, 128);
    ui_draw_vertical_gradient(NULL, rect, c1, c2);

    printf("PASS: test_draw_null_safety\n");
}

int main(void)
{
    test_cursor_glide_and_snap();
    test_scroll_momentum_and_fade();
    test_toast_lifecycle();
    test_draw_null_safety();
    printf("ALL MOTION TESTS PASSED\n");
    return 0;
}
