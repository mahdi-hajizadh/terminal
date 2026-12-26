#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "terminal/bidi.h"
#include "terminal/config.h"
#include "terminal/pty.h"
#include "terminal/terminal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Cache and timing constants */
#define TERM_DEFAULT_FONT_PT     15.0f
#define TERM_GLYPH_CACHE_CAP     2048u
#define TERM_GLYPH_CACHE_BUCKETS 4096u
#define TERM_RUN_CACHE_CAP       256u
#define TERM_RUN_CACHE_BUCKETS   512u
#define TERM_FRAME_INTERVAL_MS   16u
#define TERM_CURSOR_BLINK_MS     530u
#define TERM_SYNC_TIMEOUT_MS     200u
#define TERM_MAX_TABS            16
#define TERM_MAX_TOTAL_PANES     64
#define TERM_TAB_BAR_LOGICAL_H   28

/* Glyph style bits for font caches */
#define TERM_FONT_STYLE_BOLD   (1u << 0)
#define TERM_FONT_STYLE_ITALIC (1u << 1)

static inline SDL_Color term_cfg_color(uint32_t rgb, uint8_t alpha)
{
    SDL_Color c = {
        TERM_CFG_COLOR_R(rgb),
        TERM_CFG_COLOR_G(rgb),
        TERM_CFG_COLOR_B(rgb),
        alpha
    };
    return c;
}

/* --------------------------------------------------------------------------
 * Font, glyph cache, and shaped-run LRU cache (src/frontend/font.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    uint32_t codepoint;
    uint32_t combining[2];
    uint8_t  style; /* TERM_FONT_STYLE_BOLD | TERM_FONT_STYLE_ITALIC */
    uint8_t  width; /* 1 or 2 */
} TermGlyphKey;

typedef struct TermGlyphEntry {
    TermGlyphKey key;
    SDL_Texture *texture;
    int tex_w;
    int tex_h;
    bool empty;
    struct TermGlyphEntry *hash_next;
    struct TermGlyphEntry *lru_prev;
    struct TermGlyphEntry *lru_next;
} TermGlyphEntry;

typedef struct TermRunEntry {
    uint64_t hash;
    char *utf8;
    size_t len;
    uint8_t style;
    uint8_t is_rtl;
    SDL_Texture *texture;
    int tex_w;
    int tex_h;
    bool empty;
    struct TermRunEntry *hash_next;
    struct TermRunEntry *lru_prev;
    struct TermRunEntry *lru_next;
} TermRunEntry;

typedef struct {
    SDL_Renderer *renderer;
    TTF_Font *regular;
    TTF_Font *bold;
    TTF_Font *italic;
    TTF_Font *bold_italic;
    bool bold_is_synthetic;
    bool italic_is_synthetic;
    bool bold_italic_is_synthetic;

    /* Dedicated Arabic/Persian primary faces (with monospace fallback) for
     * accurate HarfBuzz RTL shaping in SDL3_ttf. May be NULL if unavailable. */
    TTF_Font *arabic_reg;
    TTF_Font *arabic_bold;
    TTF_Font *arabic_fallbacks_reg[4];
    TTF_Font *arabic_fallbacks_bold[4];
    size_t arabic_fb_count_reg;
    size_t arabic_fb_count_bold;

    char configured_path[512];
    char primary_path[512];
    char bold_path[512];
    char italic_path[512];
    char bold_italic_path[512];

    TTF_Font *fallbacks_reg[8];
    TTF_Font *fallbacks_bold[8];
    TTF_Font *fallbacks_italic[8];
    TTF_Font *fallbacks_bold_italic[8];
    size_t fallback_count_reg;
    size_t fallback_count_bold;
    size_t fallback_count_italic;
    size_t fallback_count_bold_italic;

    float base_pt_size;
    float display_scale;
    int pixel_pt_size;

    int cell_w;
    int cell_h;
    int ascent;

    /* Per-cell glyph cache */
    TermGlyphEntry *buckets[TERM_GLYPH_CACHE_BUCKETS];
    TermGlyphEntry *lru_head;
    TermGlyphEntry *lru_tail;
    size_t cache_count;

    /* Shaped BiDi/RTL run cache */
    TermRunEntry *run_buckets[TERM_RUN_CACHE_BUCKETS];
    TermRunEntry *run_lru_head;
    TermRunEntry *run_lru_tail;
    size_t run_cache_count;
} TermFont;

bool font_init(TermFont *font,
               SDL_Renderer *renderer,
               const char *font_path_override,
               float base_pt,
               float display_scale);
bool font_set_scale(TermFont *font, float display_scale);
bool font_set_base_size(TermFont *font, float base_pt);
bool font_reload(TermFont *font, const char *font_path_override, float base_pt, float display_scale);
void font_clear_cache(TermFont *font);
void font_destroy(TermFont *font);

const TermGlyphEntry *font_get_glyph(TermFont *font,
                                     uint32_t codepoint,
                                     const uint32_t combining[2],
                                     uint8_t style,
                                     uint8_t width);

const TermRunEntry *font_get_shaped_run(TermFont *font,
                                        const char *utf8,
                                        size_t len,
                                        uint8_t style,
                                        bool is_rtl);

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
    bool focused;
} TermWindow;

bool window_create(TermWindow *win, const char *title, int init_w, int init_h);
void window_update_metrics(TermWindow *win);
void window_compute_grid_in_rect(SDL_Rect px_rect,
                                 const TermFont *font,
                                 int pad_x_px,
                                 int pad_y_px,
                                 int *out_cols,
                                 int *out_rows);
void window_pixel_to_cell_in_rect(SDL_Rect px_rect,
                                  const TermFont *font,
                                  int pad_x_px,
                                  int pad_y_px,
                                  int cols,
                                  int rows,
                                  float px_x,
                                  float px_y,
                                  int *out_row,
                                  int *out_col);
void window_log_to_px(const TermWindow *win,
                      float log_x,
                      float log_y,
                      float *out_px_x,
                      float *out_px_y);
void window_set_title(TermWindow *win, const char *utf8_title);
void window_destroy(TermWindow *win);

/* --------------------------------------------------------------------------
 * Selection, scrollback, and chunked paste queue
 * -------------------------------------------------------------------------- */

typedef struct {
    bool active;        /* mouse drag in progress */
    bool has_selection; /* valid highlighted range exists */
    int anchor_abs_row;
    int anchor_col;     /* logical column */
    int end_abs_row;
    int end_col;        /* logical column */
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
 * Tabs & split-pane workspace (src/frontend/layout.c)
 * -------------------------------------------------------------------------- */

typedef struct TermPane {
    uint64_t id;
    TerminalPty *pty;
    TerminalIoThread *io;
    Terminal *term;
    TermSelection sel;
    TermPasteQueue paste;
    int scrollback_offset;
    char title[TERM_MAX_TITLE_BYTES + 1];
    bool dirty;
    bool eof_reached;

    /* Synchronized output (?2026) frame-hold state */
    bool sync_holding;
    Uint64 sync_start_ms;

    /* Geometry assigned by workspace_compute_layout() (in window pixels) */
    SDL_Rect px_rect;
    int cols;
    int rows;

    /* Back-pointer to app context (lives for entire main()) */
    void *app;
} TermPane;

typedef enum {
    TERM_SPLIT_NONE = 0,
    TERM_SPLIT_VERTICAL = 1,   /* left | right */
    TERM_SPLIT_HORIZONTAL = 2  /* top / bottom */
} TermSplitDir;

typedef struct TermLayoutNode {
    bool is_leaf;
    TermPane *pane;
    TermSplitDir split;
    float ratio;
    struct TermLayoutNode *a; /* left or top */
    struct TermLayoutNode *b; /* right or bottom */
    struct TermLayoutNode *parent;
} TermLayoutNode;

typedef struct {
    TermLayoutNode *root;
    TermPane *active_pane;
    int pane_count;
} TermTab;

typedef struct {
    TermTab tabs[TERM_MAX_TABS];
    int tab_count;
    int active_tab;
    uint64_t next_pane_id;
} TermWorkspace;

typedef void (*TermPaneDestroyFn)(TermPane *pane, void *user);
typedef void (*TermPaneVisitFn)(TermPane *pane, void *user);

void workspace_init(TermWorkspace *ws);
TermTab *workspace_active_tab(TermWorkspace *ws);
const TermTab *workspace_active_tab_const(const TermWorkspace *ws);
TermPane *workspace_active_pane(TermWorkspace *ws);
int workspace_total_panes(const TermWorkspace *ws);

/* Add a new tab containing pane (returns pane on success, NULL if full/OOM). */
TermPane *workspace_add_tab(TermWorkspace *ws, TermPane *pane);

/* Split active pane in active tab with new_pane (returns new_pane on success). */
TermPane *workspace_split_active(TermWorkspace *ws, TermSplitDir dir, TermPane *new_pane);

/* Close a specific pane (removing its tab if last pane). Calls destroy_cb on pane.
 * Returns true if at least one tab remains, false if workspace is now empty. */
bool workspace_close_pane(TermWorkspace *ws,
                          TermPane *pane,
                          TermPaneDestroyFn destroy_cb,
                          void *user);

void workspace_select_tab(TermWorkspace *ws, int index);
void workspace_cycle_tab(TermWorkspace *ws, int delta);
bool workspace_focus_direction(TermWorkspace *ws, int dx, int dy);
void workspace_focus_pane(TermWorkspace *ws, TermPane *pane);

TermPane *workspace_pane_at_pixel(TermWorkspace *ws, int px_x, int px_y);
int workspace_tab_bar_height(const TermWorkspace *ws, float display_scale);
int workspace_tab_at_pixel(const TermWorkspace *ws, int px_w, int tab_bar_h, int px_x, int px_y);
const char *workspace_tab_title(const TermWorkspace *ws, int index, char *fallback, size_t cap);

void workspace_compute_layout(TermWorkspace *ws,
                              const TermFont *font,
                              const TerminalAppConfig *cfg,
                              int win_px_w,
                              int win_px_h,
                              float display_scale);

size_t workspace_collect_panes(TermWorkspace *ws, TermPane **out, size_t max_count);
void workspace_foreach_pane(TermWorkspace *ws, TermPaneVisitFn fn, void *user);
void workspace_destroy(TermWorkspace *ws, TermPaneDestroyFn destroy_cb, void *user);

/* --------------------------------------------------------------------------
 * Renderer (src/frontend/renderer.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    bool force_redraw;
    bool blink_visible;
    Uint64 last_blink_toggle_ms;
    int last_px_w;
    int last_px_h;
    float last_scale;
    int last_tab_count;
    int last_active_tab;
    uint64_t last_active_pane_id;
    int last_pane_count;
    BidiLineLayout bidi_scratch;
    char *run_utf8_buf;
    size_t run_utf8_cap;
} TermRenderState;

void renderer_init(TermRenderState *rs);
void renderer_destroy(TermRenderState *rs);
void renderer_invalidate(TermRenderState *rs);

bool renderer_any_cursor_blink(TermWorkspace *ws, const TerminalAppConfig *cfg);
int renderer_next_timeout_ms(const TermRenderState *rs,
                             TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             Uint64 now_ms);
void renderer_update_blink(TermRenderState *rs,
                           TermWorkspace *ws,
                           const TerminalAppConfig *cfg,
                           Uint64 now_ms);

bool renderer_needs_draw(const TermRenderState *rs,
                         TermWorkspace *ws,
                         const TermWindow *win,
                         const TerminalAppConfig *cfg,
                         Uint64 now_ms);

void renderer_draw_workspace(TermRenderState *rs,
                             TermWindow *win,
                             TermFont *font,
                             TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             Uint64 now_ms);

/* --------------------------------------------------------------------------
 * Input handling (src/frontend/input.c)
 * -------------------------------------------------------------------------- */

typedef enum {
    TERM_ACTION_NONE = 0,
    TERM_ACTION_NEW_TAB,
    TERM_ACTION_SPLIT_VERT,
    TERM_ACTION_SPLIT_HORIZ,
    TERM_ACTION_CLOSE_PANE,
    TERM_ACTION_NEXT_TAB,
    TERM_ACTION_PREV_TAB,
    TERM_ACTION_TAB_INDEX,
    TERM_ACTION_FOCUS_LEFT,
    TERM_ACTION_FOCUS_RIGHT,
    TERM_ACTION_FOCUS_UP,
    TERM_ACTION_FOCUS_DOWN,
    TERM_ACTION_ZOOM_IN,
    TERM_ACTION_ZOOM_OUT,
    TERM_ACTION_ZOOM_RESET,
    TERM_ACTION_RELOAD_CONFIG
} TermActionKind;

typedef struct {
    TermActionKind kind;
    int index; /* for TERM_ACTION_TAB_INDEX (0-based) */
} TermAction;

typedef struct {
    TermPane *pane;
    TermWorkspace *ws;
    TermWindow *win;
    TermFont *font;
    const TerminalAppConfig *cfg;
    bool *needs_redraw;
    /* Drag tracking for mouse reporting / selection */
    TermPane *mouse_drag_pane;
    int last_mouse_btn;
    int last_mouse_row;
    int last_mouse_col;
    BidiLineLayout bidi_scratch;
} TermInputCtx;

void input_ctx_init(TermInputCtx *ctx);
void input_ctx_destroy(TermInputCtx *ctx);

TermAction input_handle_key_down(TermInputCtx *ctx, const SDL_KeyboardEvent *ev);
void input_handle_text_input(TermInputCtx *ctx, const SDL_TextInputEvent *ev);
bool input_handle_mouse_button_down(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev);
void input_handle_mouse_motion(TermInputCtx *ctx, const SDL_MouseMotionEvent *ev);
void input_handle_mouse_button_up(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev);
void input_handle_mouse_wheel(TermInputCtx *ctx, const SDL_MouseWheelEvent *ev);
void input_handle_focus(TermInputCtx *ctx, bool gained);

void input_copy_selection(TermInputCtx *ctx);
void input_paste_clipboard(TermInputCtx *ctx);

#ifdef __cplusplus
}
#endif
