#pragma once

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "terminal/bidi.h"
#include "terminal/config.h"
#include "terminal/graphics.h"
#include "terminal/motion.h"
#include "terminal/pty.h"
#include "terminal/sprites.h"
#include "terminal/terminal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Cache, atlas, and timing constants */
#define TERM_DEFAULT_FONT_PT      15.0f
#define TERM_ATLAS_SIZE           2048
#define TERM_ATLAS_PAD            1
#define TERM_GLYPH_CACHE_CAP      4096u
#define TERM_GLYPH_CACHE_BUCKETS  8192u
#define TERM_RUN_CACHE_CAP        256u
#define TERM_RUN_CACHE_BUCKETS    512u
#define TERM_EMOJI_CACHE_CAP      256u
#define TERM_EMOJI_CACHE_BUCKETS  512u
#define TERM_GFX_CACHE_CAP        256u
#define TERM_FRAME_INTERVAL_MS      16u
#define TERM_FRAME_INTERVAL_120_MS  8u
#define TERM_CURSOR_BLINK_MS        530u
#define TERM_SYNC_TIMEOUT_MS        200u
#define TERM_BELL_FLASH_MS          120u
#define TERM_TOAST_DURATION_MS      1600u
#define TERM_NOTIFY_MIN_INTERVAL_MS 1000u
#define TERM_MAX_TABS               16
#define TERM_MAX_TOTAL_PANES        64
#define TERM_TAB_BAR_LOGICAL_H      28
#define TERM_HEADER_BAR_LOGICAL_H   38
#define TERM_RESIZE_BORDER_LOGICAL  6
#define TERM_SEARCH_BAR_LOGICAL_H   36
#define TERM_SEARCH_MAX_QUERY       255
#define TERM_CTX_MENU_COUNT         11

/* Window control button indices in integrated Linux/GNOME-style headerbar */
#define TERM_TL_NONE                (-1)
#define TERM_TL_CLOSE               0
#define TERM_TL_MINIMIZE            1
#define TERM_TL_MAXIMIZE            2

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
 * Font, GPU shelf-packed glyph atlas, and shaped-run LRU cache (font.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    uint32_t codepoint;
    uint32_t combining[2];
    uint8_t  style; /* TERM_FONT_STYLE_BOLD | TERM_FONT_STYLE_ITALIC */
    uint8_t  width; /* 1 or 2 */
} TermGlyphKey;

typedef struct TermGlyphEntry {
    TermGlyphKey key;
    float u0, v0, u1, v1; /* UV coords in TermFont.atlas */
    int tex_w;
    int tex_h;
    bool empty;
    struct TermGlyphEntry *hash_next;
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

typedef struct TermEmojiEntry {
    uint64_t hash;
    char utf8[64];
    size_t len;
    int pixel_pt_size;
    SDL_Texture *texture;
    int tex_w;
    int tex_h;
    bool empty;
    struct TermEmojiEntry *hash_next;
    struct TermEmojiEntry *lru_prev;
    struct TermEmojiEntry *lru_next;
} TermEmojiEntry;

typedef struct {
    SDL_Renderer *renderer;
    TTF_Font *regular;
    TTF_Font *bold;
    TTF_Font *italic;
    TTF_Font *bold_italic;
    bool bold_is_synthetic;
    bool italic_is_synthetic;
    bool bold_italic_is_synthetic;

    /* Dedicated color emoji face (NotoColorEmoji.ttf). May be NULL. */
    TTF_Font *emoji_face;
    bool color_emoji;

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

    /* Single shelf-packed 2048x2048 GPU glyph texture atlas */
    SDL_Texture *atlas;
    int atlas_w;
    int atlas_h;
    int atlas_cursor_x;
    int atlas_cursor_y;
    int atlas_shelf_h;
    size_t atlas_used_px;
    uint64_t atlas_gen;
    TermGlyphEntry *buckets[TERM_GLYPH_CACHE_BUCKETS];
    size_t cache_count;

    /* Shaped BiDi/RTL and LTR ligature run LRU cache */
    TermRunEntry *run_buckets[TERM_RUN_CACHE_BUCKETS];
    TermRunEntry *run_lru_head;
    TermRunEntry *run_lru_tail;
    size_t run_cache_count;

    /* Un-tinted full-color RGBA emoji texture LRU cache */
    TermEmojiEntry *emoji_buckets[TERM_EMOJI_CACHE_BUCKETS];
    TermEmojiEntry *emoji_lru_head;
    TermEmojiEntry *emoji_lru_tail;
    size_t emoji_cache_count;
} TermFont;

bool font_init(TermFont *font,
               SDL_Renderer *renderer,
               const char *font_path_override,
               float base_pt,
               float display_scale);
bool font_set_scale(TermFont *font, float display_scale);
bool font_set_base_size(TermFont *font, float base_pt);
bool font_set_color_emoji(TermFont *font, bool enabled);
bool font_reload(TermFont *font, const char *font_path_override, float base_pt, float display_scale);
void font_clear_cache(TermFont *font);
void font_reset_atlas(TermFont *font);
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

const TermEmojiEntry *font_get_emoji(TermFont *font,
                                     const char *utf8,
                                     size_t len);

/* Private Use Area ranges used by Nerd Font icons (note: callers should
 * check sprite_is_supported() first for Powerline U+E0B0..U+E0B7). */
static inline bool font_is_nerd_pua(uint32_t cp)
{
    return (cp >= 0xE000u && cp <= 0xF8FFu) ||
           (cp >= 0xF0000u && cp <= 0xFFFFDu);
}

static inline bool font_is_emoji_codepoint(uint32_t cp)
{
    /* Default-emoji presentation supplementary blocks (U+1F000..U+1FAFF).
     * Monochrome BMP symbols/dingbats (U+2600..U+27BF, e.g. ❯ U+276F, ✔, ✘)
     * stay on the tinted text/fallback path unless paired with VS16 (U+FE0F). */
    return cp >= 0x1F000u && cp <= 0x1FAFFu;
}

/* --------------------------------------------------------------------------
 * Window & geometry (src/frontend/window.c)
 * -------------------------------------------------------------------------- */

typedef enum {
    TERM_CURSOR_KIND_DEFAULT = 0,
    TERM_CURSOR_KIND_POINTER,
    TERM_CURSOR_KIND_EW_RESIZE,
    TERM_CURSOR_KIND_NS_RESIZE
} TermCursorKind;

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Cursor *cursor_default;
    SDL_Cursor *cursor_pointer;
    SDL_Cursor *cursor_ew_resize;
    SDL_Cursor *cursor_ns_resize;
    TermCursorKind cursor_kind;
    int px_w;
    int px_h;
    int log_w;
    int log_h;
    float display_scale;
    bool integrated_titlebar;
    bool active;
    bool focused;
    char title[TERM_MAX_TITLE_BYTES + 1];
} TermWindow;

bool window_create(TermWindow *win, const char *title, int init_w, int init_h);
bool window_create_ex(TermWindow *win,
                      const char *title,
                      int init_w,
                      int init_h,
                      bool integrated_titlebar);
void window_set_hit_test(TermWindow *win, SDL_HitTest callback, void *user);
float window_refresh_hz(const TermWindow *win);
bool window_is_maximized(const TermWindow *win);
void window_toggle_maximize(TermWindow *win);
void window_minimize(TermWindow *win);
void window_update_metrics(TermWindow *win);
void window_set_cursor_kind(TermWindow *win, TermCursorKind kind);
void window_set_pointer_cursor(TermWindow *win, bool pointer);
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
    bool rectangular;   /* Alt+Drag column block selection */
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
    int scrollback_cap;
    float scroll_sub_y;
    TermSmoothCursor smooth_cursor;
    TermSmoothScroll smooth_scroll;
    char title[TERM_MAX_TITLE_BYTES + 1];
    bool dirty;
    bool eof_reached;

    /* Synchronized output (?2026) frame-hold state */
    bool sync_holding;
    Uint64 sync_start_ms;

    /* Visual bell state */
    uint64_t last_bell_count;
    bool bell_flashing;
    Uint64 bell_flash_until_ms;

    /* Last observed Kitty graphics generation & OSC 9;4 progress for redraw */
    uint64_t last_gfx_gen;
    uint8_t last_prog_state;
    uint8_t last_prog_pct;

    /* Geometry assigned by workspace_compute_layout() (in window pixels) */
    SDL_Rect px_rect;
    int cols;
    int rows;
    int last_cell_w;
    int last_cell_h;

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
    SDL_Rect rect;     /* full bounding rect in window pixels */
    int gap_px;        /* divider gap in pixels */
    int grab_half_px;  /* half grab zone around divider center */
    struct TermLayoutNode *a; /* left or top */
    struct TermLayoutNode *b; /* right or bottom */
    struct TermLayoutNode *parent;
} TermLayoutNode;

typedef struct {
    TermLayoutNode *root;
    TermPane *active_pane;
    TermPane *zoomed_pane;
    int pane_count;
} TermTab;

typedef struct {
    TermTab tabs[TERM_MAX_TABS];
    int tab_count;
    int active_tab;
    uint64_t next_pane_id;
} TermWorkspace;

typedef struct {
    bool integrated;
    SDL_Rect tl_group_rect;
    SDL_Rect tl_rects[3];
    SDL_Rect title_rect;
    SDL_Rect plus_rect;
    SDL_Rect tab_rects[TERM_MAX_TABS];
    SDL_Rect close_rects[TERM_MAX_TABS];
    int tab_count;
    int tab_bar_h;
} TermTabBarLayout;

typedef void (*TermPaneDestroyFn)(TermPane *pane, void *user);
typedef void (*TermPaneVisitFn)(TermPane *pane, void *user);

void workspace_init(TermWorkspace *ws);
TermTab *workspace_active_tab(TermWorkspace *ws);
const TermTab *workspace_active_tab_const(const TermWorkspace *ws);
TermPane *workspace_active_pane(TermWorkspace *ws);
int workspace_total_panes(const TermWorkspace *ws);

TermPane *workspace_add_tab(TermWorkspace *ws, TermPane *pane);
TermPane *workspace_split_active(TermWorkspace *ws, TermSplitDir dir, TermPane *new_pane);
bool workspace_close_pane(TermWorkspace *ws,
                          TermPane *pane,
                          TermPaneDestroyFn destroy_cb,
                          void *user);
bool workspace_close_tab(TermWorkspace *ws,
                         int index,
                         TermPaneDestroyFn destroy_cb,
                         void *user);
bool workspace_tab_has_running(const TermWorkspace *ws, int index);
bool workspace_move_tab(TermWorkspace *ws, int from_idx, int to_idx);

void workspace_select_tab(TermWorkspace *ws, int index);
void workspace_cycle_tab(TermWorkspace *ws, int delta);
bool workspace_focus_direction(TermWorkspace *ws, int dx, int dy);
void workspace_focus_pane(TermWorkspace *ws, TermPane *pane);
bool workspace_toggle_zoom(TermWorkspace *ws);
bool workspace_is_zoomed(const TermWorkspace *ws);

TermPane *workspace_pane_at_pixel(TermWorkspace *ws, int px_x, int px_y);
TermPane *workspace_find_pane_by_id(TermWorkspace *ws, uint64_t pane_id);
bool layout_hit_divider(TermTab *tab,
                        int px,
                        int py,
                        TermLayoutNode **out_node,
                        bool *out_is_vertical);
bool workspace_show_tab_pills(const TermWorkspace *ws,
                              const TerminalAppConfig *cfg);
int workspace_tab_bar_height(const TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             float display_scale);
void workspace_tab_bar_layout_ex(const TermWorkspace *ws,
                                 const TerminalAppConfig *cfg,
                                 int px_w,
                                 int tab_bar_h,
                                 float display_scale,
                                 TermTabBarLayout *out);
void workspace_tab_bar_layout(const TermWorkspace *ws,
                              int px_w,
                              int tab_bar_h,
                              float display_scale,
                              TermTabBarLayout *out);
int workspace_tab_at_pixel(const TermWorkspace *ws,
                           int px_w,
                           int tab_bar_h,
                           float display_scale,
                           int px_x,
                           int px_y);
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
 * Search overlay & context menu state (shared between main.c, input.c, renderer.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    bool active;
    char query[TERM_SEARCH_MAX_QUERY + 1];
    size_t query_len;
    TerminalSearchMatch *matches;
    size_t match_count;
    size_t match_cap;
    int current_idx;
} TermSearchState;

typedef struct {
    bool open;
    int x_px;
    int y_px;
    int width_px;
    int item_h_px;
    int pad_y_px;
    int sep_h_px;
    int height_px;
    int hover_idx; /* -1 if none */
    uint64_t target_pane_id;
} TermContextMenu;

SDL_Rect context_menu_item_rect(const TermContextMenu *menu, int index);
int context_menu_hit_test(const TermContextMenu *menu, int px_x, int px_y);

/* --------------------------------------------------------------------------
 * Kitty Graphics GPU texture cache + Renderer (src/frontend/renderer.c)
 * -------------------------------------------------------------------------- */

typedef struct {
    uint64_t pane_id;
    uint32_t image_id;
    uint64_t upload_gen;
    uint64_t last_frame;
    SDL_Texture *texture;
    uint32_t tex_w;
    uint32_t tex_h;
} TermGfxTexEntry;

typedef struct {
    bool force_redraw;
    bool blink_visible;
    Uint64 last_blink_toggle_ms;
    uint64_t frame_seq;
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

    /* Per-pane batched GPU draw buffers */
    SDL_Vertex *glyph_verts;
    size_t glyph_verts_cap;
    int *glyph_indices;
    size_t glyph_indices_cap;

    SDL_FRect *bg_rects;
    size_t bg_rects_cap;
    SDL_Color *bg_colors;
    size_t bg_colors_cap;

    SDL_FPoint *curl_pts;
    size_t curl_pts_cap;

    /* Kitty graphics texture cache */
    TermGfxTexEntry *gfx_cache;
    size_t gfx_cache_count;
    size_t gfx_cache_cap;
} TermRenderState;

typedef struct {
    uint64_t hover_pane_id;
    uint16_t hover_hyperlink_id;
    int hover_url_abs_row;
    int hover_url_start_col;
    int hover_url_end_col;
    int hover_tab_close_idx;
    int hover_tab_idx;
    bool hover_tab_plus;
    bool hover_tl_group;
    int hover_tl_idx;
    bool tab_drag_active;
    int dragging_tab_idx;
    bool inspector_open;
    const TermContextMenu *ctx_menu;
    bool toast_active;
    const char *toast_text;
    uint32_t toast_accent_rgb;
    float toast_alpha;
    float toast_slide_px;
} TermRenderOverlays;

void renderer_init(TermRenderState *rs);
void renderer_destroy(TermRenderState *rs);
void renderer_invalidate(TermRenderState *rs);
void renderer_evict_pane_gfx(TermRenderState *rs, uint64_t pane_id);

bool renderer_any_cursor_blink(TermWorkspace *ws, const TerminalAppConfig *cfg);
bool renderer_any_animation_active(TermWorkspace *ws,
                                   const TerminalAppConfig *cfg,
                                   const TermToast *toast,
                                   Uint64 now_ms);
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
                             const TermSearchState *search,
                             const TermRenderOverlays *overlays,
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
    TERM_ACTION_CLOSE_TAB,
    TERM_ACTION_NEXT_TAB,
    TERM_ACTION_PREV_TAB,
    TERM_ACTION_TAB_INDEX,
    TERM_ACTION_FOCUS_LEFT,
    TERM_ACTION_FOCUS_RIGHT,
    TERM_ACTION_FOCUS_UP,
    TERM_ACTION_FOCUS_DOWN,
    TERM_ACTION_COPY,
    TERM_ACTION_PASTE,
    TERM_ACTION_ZOOM_IN,
    TERM_ACTION_ZOOM_OUT,
    TERM_ACTION_ZOOM_RESET,
    TERM_ACTION_RELOAD_CONFIG,
    TERM_ACTION_SEARCH_TOGGLE,
    TERM_ACTION_PROMPT_PREV,
    TERM_ACTION_PROMPT_NEXT,
    TERM_ACTION_TOGGLE_INSPECTOR,
    TERM_ACTION_CYCLE_THEME,
    TERM_ACTION_CLEAR_SCROLLBACK,
    TERM_ACTION_RESET_TERMINAL,
    TERM_ACTION_ZOOM_PANE,
    TERM_ACTION_NEW_WINDOW,
    TERM_ACTION_WIN_CLOSE,
    TERM_ACTION_WIN_MINIMIZE,
    TERM_ACTION_WIN_TOGGLE_MAXIMIZE
} TermActionKind;

typedef struct {
    TermActionKind kind;
    int index;
} TermAction;

typedef struct {
    TermPane *pane;
    TermWorkspace *ws;
    TermWindow *win;
    TermFont *font;
    const TerminalAppConfig *cfg;
    bool *needs_redraw;

    /* Drag tracking for mouse reporting */
    TermPane *mouse_drag_pane;
    int last_mouse_btn;
    int last_mouse_row;
    int last_mouse_col;

    /* Split divider drag-resize tracking */
    TermLayoutNode *drag_divider;
    bool drag_divider_vertical;
    bool layout_dirty;

    /* Tab bar & integrated headerbar hover + drag-to-reorder tracking */
    int hover_tab_close_idx;
    int hover_tab_idx;
    bool hover_tab_plus;
    bool hover_tl_group;
    int hover_tl_idx;
    int dragging_tab_idx;
    bool tab_drag_active;
    float drag_tab_start_x;

    /* Right-click context menu overlay */
    TermContextMenu ctx_menu;

    /* Pending action emitted by mouse handlers (tab +, x, middle-click, menu) */
    TermAction pending_action;

    /* OSC 8 hyperlink & plain-text URL hover tracking */
    uint64_t hover_pane_id;
    uint16_t hover_hyperlink_id;
    int hover_url_abs_row;
    int hover_url_start_col;
    int hover_url_end_col;
    char hover_url_uri[TERM_MAX_URI_BYTES + 1];
    BidiLineLayout bidi_scratch;
} TermInputCtx;

void input_ctx_init(TermInputCtx *ctx);
void input_ctx_destroy(TermInputCtx *ctx);
void input_reset_layout_refs(TermInputCtx *ctx);
void input_dismiss_context_menu(TermInputCtx *ctx);
TermAction input_take_pending_action(TermInputCtx *ctx);
bool input_take_layout_dirty(TermInputCtx *ctx);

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
