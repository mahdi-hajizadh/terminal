#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

bool window_create(TermWindow *win, const char *title, int init_w, int init_h)
{
    memset(win, 0, sizeof(*win));

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (!SDL_CreateWindowAndRenderer(title ? title : "terminal",
                                    init_w > 0 ? init_w : 800,
                                    init_h > 0 ? init_h : 520,
                                    flags,
                                    &win->window,
                                    &win->renderer)) {
        fprintf(stderr, "terminal: SDL_CreateWindowAndRenderer failed: %s\n", SDL_GetError());
        return false;
    }

    /* Best-effort vsync (dummy/software renderers may decline). */
    (void)SDL_SetRenderVSync(win->renderer, 1);

    window_update_metrics(win);
    win->active = true;
    return true;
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

    float scale = SDL_GetWindowDisplayScale(win->window);
    if (scale <= 0.0f) {
        scale = (win->log_w > 0) ? ((float)win->px_w / (float)win->log_w) : 1.0f;
    }
    if (scale <= 0.0f) {
        scale = 1.0f;
    }
    win->display_scale = scale;
}

void window_compute_grid(const TermWindow *win, const TermFont *font, int *out_cols, int *out_rows)
{
    int pad_x = (int)lroundf((float)TERM_PADDING_X * win->display_scale);
    int pad_y = (int)lroundf((float)TERM_PADDING_Y * win->display_scale);

    int usable_w = win->px_w - 2 * pad_x;
    int usable_h = win->px_h - 2 * pad_y;

    int cols = (font->cell_w > 0) ? (usable_w / font->cell_w) : 80;
    int rows = (font->cell_h > 0) ? (usable_h / font->cell_h) : 24;

    if (cols < 2) {
        cols = 2;
    }
    if (rows < 1) {
        rows = 1;
    }
    if (out_cols) {
        *out_cols = cols;
    }
    if (out_rows) {
        *out_rows = rows;
    }
}

void window_pixel_to_cell(const TermWindow *win,
                          const TermFont *font,
                          int cols,
                          int rows,
                          float mouse_log_x,
                          float mouse_log_y,
                          int *out_row,
                          int *out_col)
{
    float scale_x = (win->log_w > 0) ? ((float)win->px_w / (float)win->log_w) : win->display_scale;
    float scale_y = (win->log_h > 0) ? ((float)win->px_h / (float)win->log_h) : win->display_scale;

    float px = mouse_log_x * scale_x - (float)TERM_PADDING_X * win->display_scale;
    float py = mouse_log_y * scale_y - (float)TERM_PADDING_Y * win->display_scale;

    int col = (font->cell_w > 0) ? (int)(px / (float)font->cell_w) : 0;
    int row = (font->cell_h > 0) ? (int)(py / (float)font->cell_h) : 0;

    if (col < 0) {
        col = 0;
    }
    if (cols > 0 && col >= cols) {
        col = cols - 1;
    }
    if (row < 0) {
        row = 0;
    }
    if (rows > 0 && row >= rows) {
        row = rows - 1;
    }

    if (out_row) {
        *out_row = row;
    }
    if (out_col) {
        *out_col = col;
    }
}

void window_set_title(TermWindow *win, const char *utf8_title)
{
    if (!win || !win->window) {
        return;
    }
    const char *title = (utf8_title && utf8_title[0] != '\0') ? utf8_title : "terminal";
    (void)SDL_SetWindowTitle(win->window, title);
}

void window_destroy(TermWindow *win)
{
    if (!win) {
        return;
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
