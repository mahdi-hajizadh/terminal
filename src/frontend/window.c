#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

bool window_create_ex(TermWindow *win,
                      const char *title,
                      int init_w,
                      int init_h,
                      bool integrated_titlebar)
{
    memset(win, 0, sizeof(*win));

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (integrated_titlebar) {
        flags |= SDL_WINDOW_BORDERLESS;
    }
    const char *eff_title = (title && title[0] != '\0') ? title : "Native Terminal";
    if (!SDL_CreateWindowAndRenderer(eff_title,
                                    init_w > 0 ? init_w : TERM_CFG_DEFAULT_WINDOW_WIDTH,
                                    init_h > 0 ? init_h : TERM_CFG_DEFAULT_WINDOW_HEIGHT,
                                    flags,
                                    &win->window,
                                    &win->renderer)) {
        fprintf(stderr, "terminal: SDL_CreateWindowAndRenderer failed: %s\n", SDL_GetError());
        return false;
    }

    /* Best-effort vsync (dummy/software renderers may decline). */
    (void)SDL_SetRenderVSync(win->renderer, 1);

    win->cursor_default = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    win->cursor_pointer = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    win->cursor_ew_resize = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
    win->cursor_ns_resize = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NS_RESIZE);
    win->cursor_kind = TERM_CURSOR_KIND_DEFAULT;
    win->integrated_titlebar = integrated_titlebar;
    snprintf(win->title, sizeof(win->title), "%s", eff_title);

    window_update_metrics(win);
    win->active = true;
    win->focused = true;
    return true;
}

bool window_create(TermWindow *win, const char *title, int init_w, int init_h)
{
    return window_create_ex(win, title, init_w, init_h, false);
}

void window_set_hit_test(TermWindow *win, SDL_HitTest callback, void *user)
{
    if (!win || !win->window) {
        return;
    }
    if (!SDL_SetWindowHitTest(win->window, callback, user)) {
        fprintf(stderr, "terminal: SDL_SetWindowHitTest warning: %s\n", SDL_GetError());
    }
}

float window_refresh_hz(const TermWindow *win)
{
    if (!win || !win->window) {
        return 60.0f;
    }
    SDL_DisplayID disp = SDL_GetDisplayForWindow(win->window);
    if (disp != 0) {
        const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(disp);
        if (mode && mode->refresh_rate >= 30.0f && mode->refresh_rate <= 1000.0f) {
            return mode->refresh_rate;
        }
    }
    return 60.0f;
}

bool window_is_maximized(const TermWindow *win)
{
    if (!win || !win->window) {
        return false;
    }
    return (SDL_GetWindowFlags(win->window) & SDL_WINDOW_MAXIMIZED) != 0;
}

void window_toggle_maximize(TermWindow *win)
{
    if (!win || !win->window) {
        return;
    }
    if (window_is_maximized(win)) {
        (void)SDL_RestoreWindow(win->window);
    } else {
        (void)SDL_MaximizeWindow(win->window);
    }
}

void window_minimize(TermWindow *win)
{
    if (!win || !win->window) {
        return;
    }
    (void)SDL_MinimizeWindow(win->window);
}

void window_set_cursor_kind(TermWindow *win, TermCursorKind kind)
{
    if (!win || win->cursor_kind == kind) {
        return;
    }
    SDL_Cursor *target = win->cursor_default;
    switch (kind) {
    case TERM_CURSOR_KIND_POINTER:
        target = win->cursor_pointer ? win->cursor_pointer : win->cursor_default;
        break;
    case TERM_CURSOR_KIND_EW_RESIZE:
        target = win->cursor_ew_resize ? win->cursor_ew_resize : win->cursor_default;
        break;
    case TERM_CURSOR_KIND_NS_RESIZE:
        target = win->cursor_ns_resize ? win->cursor_ns_resize : win->cursor_default;
        break;
    case TERM_CURSOR_KIND_DEFAULT:
    default:
        target = win->cursor_default;
        break;
    }
    if (target) {
        (void)SDL_SetCursor(target);
        win->cursor_kind = kind;
    }
}

void window_set_pointer_cursor(TermWindow *win, bool pointer)
{
    window_set_cursor_kind(win, pointer ? TERM_CURSOR_KIND_POINTER : TERM_CURSOR_KIND_DEFAULT);
}

void window_update_metrics(TermWindow *win)
{
    if (!win || !win->window) {
        return;
    }

    int lw = 0, lh = 0;
    if (SDL_GetWindowSize(win->window, &lw, &lh) && lw > 0 && lh > 0) {
        win->log_w = lw;
        win->log_h = lh;
    }

    int pw = 0, ph = 0;
    if (SDL_GetWindowSizeInPixels(win->window, &pw, &ph) && pw > 0 && ph > 0) {
        win->px_w = pw;
        win->px_h = ph;
    } else {
        win->px_w = win->log_w;
        win->px_h = win->log_h;
    }

    /* Prefer backing pixel density (exact 1:1 physical pixels on Wayland
     * fractional scaling), falling back to display scale. */
    float scale = SDL_GetWindowPixelDensity(win->window);
    if (scale <= 0.0f) {
        scale = SDL_GetWindowDisplayScale(win->window);
    }
    if (scale <= 0.0f) {
        scale = (win->log_w > 0) ? ((float)win->px_w / (float)win->log_w) : 1.0f;
    }
    if (scale <= 0.0f) {
        scale = 1.0f;
    }
    win->display_scale = scale;
}

void window_log_to_px(const TermWindow *win,
                      float log_x,
                      float log_y,
                      float *out_px_x,
                      float *out_px_y)
{
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    if (win) {
        scale_x = (win->log_w > 0) ? ((float)win->px_w / (float)win->log_w) : win->display_scale;
        scale_y = (win->log_h > 0) ? ((float)win->px_h / (float)win->log_h) : win->display_scale;
    }
    if (out_px_x) {
        *out_px_x = log_x * scale_x;
    }
    if (out_px_y) {
        *out_px_y = log_y * scale_y;
    }
}

void window_compute_grid_in_rect(SDL_Rect px_rect,
                                 const TermFont *font,
                                 int pad_x_px,
                                 int pad_y_px,
                                 int *out_cols,
                                 int *out_rows)
{
    int usable_w = px_rect.w - 2 * pad_x_px;
    int usable_h = px_rect.h - 2 * pad_y_px;

    int cols = (font && font->cell_w > 0) ? (usable_w / font->cell_w) : 80;
    int rows = (font && font->cell_h > 0) ? (usable_h / font->cell_h) : 24;

    if (cols < 2) cols = 2;
    if (rows < 1) rows = 1;
    if (out_cols) *out_cols = cols;
    if (out_rows) *out_rows = rows;
}

void window_pixel_to_cell_in_rect(SDL_Rect px_rect,
                                  const TermFont *font,
                                  int pad_x_px,
                                  int pad_y_px,
                                  int cols,
                                  int rows,
                                  float px_x,
                                  float px_y,
                                  int *out_row,
                                  int *out_col)
{
    float lx = px_x - (float)(px_rect.x + pad_x_px);
    float ly = px_y - (float)(px_rect.y + pad_y_px);

    int col = (font && font->cell_w > 0) ? (int)floorf(lx / (float)font->cell_w) : 0;
    int row = (font && font->cell_h > 0) ? (int)floorf(ly / (float)font->cell_h) : 0;

    if (col < 0) col = 0;
    if (cols > 0 && col >= cols) col = cols - 1;
    if (row < 0) row = 0;
    if (rows > 0 && row >= rows) row = rows - 1;

    if (out_row) *out_row = row;
    if (out_col) *out_col = col;
}

void window_set_title(TermWindow *win, const char *utf8_title)
{
    if (!win || !win->window) {
        return;
    }
    const char *title = (utf8_title && utf8_title[0] != '\0') ? utf8_title : "Native Terminal";
    snprintf(win->title, sizeof(win->title), "%s", title);
    (void)SDL_SetWindowTitle(win->window, title);
}

void window_destroy(TermWindow *win)
{
    if (!win) {
        return;
    }
    if (win->cursor_default) {
        SDL_DestroyCursor(win->cursor_default);
        win->cursor_default = NULL;
    }
    if (win->cursor_pointer) {
        SDL_DestroyCursor(win->cursor_pointer);
        win->cursor_pointer = NULL;
    }
    if (win->cursor_ew_resize) {
        SDL_DestroyCursor(win->cursor_ew_resize);
        win->cursor_ew_resize = NULL;
    }
    if (win->cursor_ns_resize) {
        SDL_DestroyCursor(win->cursor_ns_resize);
        win->cursor_ns_resize = NULL;
    }
    if (win->renderer) {
        SDL_DestroyRenderer(win->renderer);
        win->renderer = NULL;
    }
    if (win->window) {
        SDL_DestroyWindow(win->window);
        win->window = NULL;
    }
    memset(win, 0, sizeof(*win));
}
