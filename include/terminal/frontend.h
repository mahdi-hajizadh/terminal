#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "terminal/pty.h"
#include "terminal/terminal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dark charcoal theme with restrained accent */
#define TERM_PADDING_X 8
#define TERM_PADDING_Y 6
#define TERM_DEFAULT_FONT_PT 14.0f
#define TERM_GLYPH_CACHE_CAP 2048u
#define TERM_GLYPH_CACHE_BUCKETS 4096u
#define TERM_FRAME_INTERVAL_MS 16u

/* --------------------------------------------------------------------------
 * Font & glyph cache (src/frontend/font.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    uint32_t codepoint;
    uint32_t combining[2];
    uint8_t bold;
    uint8_t width; /* 1 or 2 */
} TermGlyphKey;

typedef struct TermGlyphEntry {
    TermGlyphKey key;
    SDL_Texture *texture;
    int tex_w;
    int tex_h;
    bool empty;
    struct TermGlyphEntry *hash_next;
    struct TermGlyphEntry *lru_prev; /* more recently used */
    struct TermGlyphEntry *lru_next; /* less recently used */
} TermGlyphEntry;

typedef struct {
    SDL_Renderer *renderer;
    TTF_Font *regular;
    TTF_Font *bold;
    bool bold_is_synthetic;
    char primary_path[512];
    char bold_path[512];

    TTF_Font *fallbacks_reg[8];
    TTF_Font *fallbacks_bold[8];
    size_t fallback_count_reg;
    size_t fallback_count_bold;

    float base_pt_size;
    float display_scale;
    int pixel_pt_size;

    int cell_w;
    int cell_h;
    int ascent;

    /* Chained hash table + intrusive LRU list */
    TermGlyphEntry *buckets[TERM_GLYPH_CACHE_BUCKETS];
    TermGlyphEntry *lru_head;
    TermGlyphEntry *lru_tail;
    size_t cache_count;
} TermFont;

bool font_init(TermFont *font, SDL_Renderer *renderer, float base_pt, float display_scale);
bool font_set_scale(TermFont *font, float display_scale);
void font_clear_cache(TermFont *font);
void font_destroy(TermFont *font);

const TermGlyphEntry *font_get_glyph(TermFont *font,
                                     uint32_t codepoint,
                                     const uint32_t combining[2],
                                     bool bold,
                                     uint8_t width);

/* --------------------------------------------------------------------------
 * Window & geometry (src/frontend/window.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    int px_w;
    int px_h;
    int log_w;
    int log_h;
    float display_scale;
    bool active;
} TermWindow;

bool window_create(TermWindow *win, const char *title, int init_w, int init_h);
void window_update_metrics(TermWindow *win);
void window_compute_grid(const TermWindow *win, const TermFont *font, int *out_cols, int *out_rows);
void window_pixel_to_cell(const TermWindow *win,
                          const TermFont *font,
                          int cols,
                          int rows,
                          float mouse_log_x,
                          float mouse_log_y,
                          int *out_row,
                          int *out_col);
void window_set_title(TermWindow *win, const char *utf8_title);
void window_destroy(TermWindow *win);

/* --------------------------------------------------------------------------
 * Selection, scrollback, and chunked paste queue
 * -------------------------------------------------------------------------- */

typedef struct {
    bool active;        /* mouse drag in progress */
    bool has_selection; /* valid highlighted range exists */
    int anchor_abs_row;
    int anchor_col;
    int end_abs_row;
    int end_col;
} TermSelection;

typedef struct {
    uint8_t *data;
    size_t len;
    size_t offset;
    size_t cap;
} TermPasteQueue;

void paste_queue_init(TermPasteQueue *q);
bool paste_queue_append(TermPasteQueue *q, const uint8_t *data, size_t len);
size_t paste_queue_flush(TermPasteQueue *q, TerminalIoThread *io);
bool paste_queue_pending(const TermPasteQueue *q);
void paste_queue_free(TermPasteQueue *q);

/* Normalize \r\n and \n -> \r, strip C0 (keep \t), DEL (0x7F), and C1
 * (U+0080..U+009F). Optionally wrap in ESC[200~ .. ESC[201~.
 * Sets *out_multiline = true if any line break was normalized.
 * Returns malloc'd NUL-terminated buffer (caller calls free()). */
char *input_sanitize_paste(const char *src,
                           size_t len,
                           bool bracketed,
                           size_t *out_len,
                           bool *out_multiline);

/* --------------------------------------------------------------------------
 * Renderer (src/frontend/renderer.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    uint64_t last_generation;
    int last_scrollback_offset;
    bool last_has_selection;
    int last_sel_r0, last_sel_c0, last_sel_r1, last_sel_c1;
    int last_px_w, last_px_h;
    float last_scale;
    bool force_redraw;
} TermRenderState;

void renderer_init(TermRenderState *rs);
void renderer_invalidate(TermRenderState *rs);
bool renderer_needs_draw(const TermRenderState *rs,
                         const Terminal *term,
                         const TermWindow *win,
                         int scrollback_offset,
                         const TermSelection *sel);
void renderer_draw(TermRenderState *rs,
                   TermWindow *win,
                   TermFont *font,
                   Terminal *term,
                   int scrollback_offset,
                   const TermSelection *sel);

/* --------------------------------------------------------------------------
 * Input handling (src/frontend/input.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    Terminal *term;
    TerminalIoThread *io;
    TermWindow *win;
    TermFont *font;
    TermSelection *sel;
    TermPasteQueue *paste;
    int *scrollback_offset;
    bool *needs_redraw;
} TermInputCtx;

void input_handle_key_down(TermInputCtx *ctx, const SDL_KeyboardEvent *ev);
void input_handle_text_input(TermInputCtx *ctx, const SDL_TextInputEvent *ev);
void input_handle_mouse_button_down(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev);
void input_handle_mouse_motion(TermInputCtx *ctx, const SDL_MouseMotionEvent *ev);
void input_handle_mouse_button_up(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev);
void input_handle_mouse_wheel(TermInputCtx *ctx, const SDL_MouseWheelEvent *ev);

void input_copy_selection(TermInputCtx *ctx);
void input_paste_clipboard(TermInputCtx *ctx);

#ifdef __cplusplus
}
#endif
