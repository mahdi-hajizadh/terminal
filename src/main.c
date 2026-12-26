#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "terminal/cli.h"
#include "terminal/config.h"
#include "terminal/frontend.h"
#include "terminal/pty.h"
#include "terminal/terminal.h"

typedef struct {
    Uint32 wake_event_type;
    TermWindow win;
    TermFont font;
    TermWorkspace ws;
    TermRenderState rs;
    TermInputCtx input;
    TermSearchState search;
    TerminalAppConfig cfg;
    char cfg_path[1024];
    char integration_dir[1024];
    bool has_cli_config_file;
    float base_font_size;
    bool inspector_open;
    bool has_notified;
    Uint64 last_notify_ms;
    uint8_t *drain_buf;
    bool running;
    bool io_wakeup;
    int frame_interval_ms;
    Uint64 last_step_ns;
    TermToast toast;
} TermApp;

static void update_frame_interval(TermApp *app)
{
    float hz = window_refresh_hz(&app->win);
    int ms = (int)floorf(1000.0f / hz);
    if (ms < 4) ms = 4;
    if (ms > 16) ms = 16;
    app->frame_interval_ms = ms;
}

static void show_toast(TermApp *app, const char *text)
{
    if (!app || !text || text[0] == '\0') return;
    motion_toast_show(&app->toast, text, app->cfg.accent, SDL_GetTicks(), TERM_TOAST_DURATION_MS);
    renderer_invalidate(&app->rs);
}

static bool pt_in_sdl_rect(SDL_Rect r, int x, int y)
{
    return r.w > 0 && r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static SDL_HitTestResult SDLCALL window_hit_test_cb(SDL_Window *sdl_win,
                                                    const SDL_Point *area,
                                                    void *data)
{
    TermApp *app = (TermApp *)data;
    if (!app || !sdl_win || !area || !app->win.integrated_titlebar) {
        return SDL_HITTEST_NORMAL;
    }

    int lw = app->win.log_w;
    int lh = app->win.log_h;
    if (lw <= 0 || lh <= 0) {
        (void)SDL_GetWindowSize(sdl_win, &lw, &lh);
    }

    bool maximized = (SDL_GetWindowFlags(sdl_win) & SDL_WINDOW_MAXIMIZED) != 0;
    if (!maximized && lw > 0 && lh > 0) {
        const int edge = TERM_RESIZE_BORDER_LOGICAL;
        bool on_left   = area->x < edge;
        bool on_right  = area->x >= lw - edge;
        bool on_top    = area->y < edge;
        bool on_bottom = area->y >= lh - edge;

        if (on_top && on_left)     return SDL_HITTEST_RESIZE_TOPLEFT;
        if (on_top && on_right)    return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (on_bottom && on_left)  return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (on_bottom && on_right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (on_top)                return SDL_HITTEST_RESIZE_TOP;
        if (on_bottom)             return SDL_HITTEST_RESIZE_BOTTOM;
        if (on_left)               return SDL_HITTEST_RESIZE_LEFT;
        if (on_right)              return SDL_HITTEST_RESIZE_RIGHT;
    }

    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(&app->win, (float)area->x, (float)area->y, &px_x, &px_y);
    int ix = (int)px_x;
    int iy = (int)px_y;

    float scale = app->win.display_scale > 0.0f ? app->win.display_scale : 1.0f;
    int header_h = workspace_tab_bar_height(&app->ws, &app->cfg, scale);
    if (header_h > 0 && iy >= 0 && iy < header_h) {
        TermTabBarLayout lay;
        workspace_tab_bar_layout_ex(&app->ws, &app->cfg, app->win.px_w, header_h, scale, &lay);
        if (pt_in_sdl_rect(lay.tl_group_rect, ix, iy) ||
            pt_in_sdl_rect(lay.tl_rects[0], ix, iy) ||
            pt_in_sdl_rect(lay.tl_rects[1], ix, iy) ||
            pt_in_sdl_rect(lay.tl_rects[2], ix, iy)) {
            return SDL_HITTEST_NORMAL;
        }
        if (pt_in_sdl_rect(lay.plus_rect, ix, iy)) {
            return SDL_HITTEST_NORMAL;
        }
        for (int i = 0; i < lay.tab_count; i++) {
            if (pt_in_sdl_rect(lay.tab_rects[i], ix, iy)) {
                return SDL_HITTEST_NORMAL;
            }
        }
        return SDL_HITTEST_DRAGGABLE;
    }

    return SDL_HITTEST_NORMAL;
}

static void wake_ui_cb(void *user)
{
    TermApp *app = (TermApp *)user;
    if (!app || app->wake_event_type == (Uint32)-1 || app->wake_event_type == 0) {
        return;
    }
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = app->wake_event_type;
    (void)SDL_PushEvent(&ev);
}

static bool has_integration_scripts(const char *dir)
{
    if (!dir || dir[0] == '\0') return false;
    char probe[1152];
    int n = snprintf(probe, sizeof(probe), "%s/bash-init.sh", dir);
    return n > 0 && (size_t)n < sizeof(probe) && access(probe, R_OK) == 0;
}

static void discover_shell_integration_dir(char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';

    char cand[1024];
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] != '\0') {
        int n = snprintf(cand, sizeof(cand), "%s/terminal/shell-integration", xdg);
        if (n > 0 && (size_t)n < sizeof(cand) && has_integration_scripts(cand)) {
            snprintf(out, cap, "%s", cand);
            return;
        }
    }

    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        int n = snprintf(cand, sizeof(cand), "%s/.local/share/terminal/shell-integration", home);
        if (n > 0 && (size_t)n < sizeof(cand) && has_integration_scripts(cand)) {
            snprintf(out, cap, "%s", cand);
            return;
        }
    }

    if (has_integration_scripts("./assets/shell-integration")) {
        char *rp = realpath("./assets/shell-integration", NULL);
        if (rp) {
            snprintf(out, cap, "%s", rp);
            free(rp);
        } else {
            snprintf(out, cap, "%s", "./assets/shell-integration");
        }
        return;
    }

    if (has_integration_scripts("../assets/shell-integration")) {
        char *rp = realpath("../assets/shell-integration", NULL);
        if (rp) {
            snprintf(out, cap, "%s", rp);
            free(rp);
        } else {
            snprintf(out, cap, "%s", "../assets/shell-integration");
        }
        return;
    }

    const char *base = SDL_GetBasePath();
    if (base && base[0] != '\0') {
        int n = snprintf(cand, sizeof(cand), "%s../share/terminal/shell-integration", base);
        if (n > 0 && (size_t)n < sizeof(cand) && has_integration_scripts(cand)) {
            char *rp = realpath(cand, NULL);
            if (rp) {
                snprintf(out, cap, "%s", rp);
                free(rp);
            } else {
                snprintf(out, cap, "%s", cand);
            }
            return;
        }
    }
}

static bool pane_current_cwd(const TermPane *pane, char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!pane) return false;

    if (pane->term) {
        const char *osc7 = terminal_cwd(pane->term);
        if (osc7 && osc7[0] == '/') {
            snprintf(out, cap, "%s", osc7);
            return true;
        }
    }
    if (pane->pty && pty_child_cwd(pane->pty, out, cap) && out[0] == '/') {
        return true;
    }
    out[0] = '\0';
    return false;
}

static void sync_pane_colors(TermPane *pane, const TerminalAppConfig *cfg)
{
    if (!pane || !pane->term || !cfg) return;
    terminal_set_default_colors(pane->term, cfg->fg, cfg->bg, cfg->cursor);
    for (int i = 0; i < 16; i++) {
        terminal_set_palette_color(pane->term, i, cfg->palette[i]);
    }
}

static TermRenderOverlays make_overlays(TermApp *app, Uint64 now_ms)
{
    float toast_slide = 0.0f;
    float toast_alpha = 0.0f;
    if (app->toast.active) {
        toast_alpha = motion_toast_eval(&app->toast, now_ms, &toast_slide);
    }
    TermRenderOverlays ov = {
        .hover_pane_id = app->input.hover_pane_id,
        .hover_hyperlink_id = app->input.hover_hyperlink_id,
        .hover_url_abs_row = app->input.hover_url_abs_row,
        .hover_url_start_col = app->input.hover_url_start_col,
        .hover_url_end_col = app->input.hover_url_end_col,
        .hover_tab_close_idx = app->input.hover_tab_close_idx,
        .hover_tab_idx = app->input.hover_tab_idx,
        .hover_tab_plus = app->input.hover_tab_plus,
        .hover_tl_group = app->input.hover_tl_group,
        .hover_tl_idx = app->input.hover_tl_idx,
        .tab_drag_active = app->input.tab_drag_active,
        .dragging_tab_idx = app->input.dragging_tab_idx,
        .inspector_open = app->inspector_open,
        .ctx_menu = &app->input.ctx_menu,
        .toast_active = app->toast.active,
        .toast_text = app->toast.text,
        .toast_accent_rgb = app->toast.accent_rgb,
        .toast_alpha = toast_alpha,
        .toast_slide_px = toast_slide,
    };
    return ov;
}

static bool step_animations(TermApp *app, Uint64 now_ms, float dt_sec)
{
    bool anim_active = false;
    TermTab *tab = workspace_active_tab(&app->ws);
    float cell_h = (app->font.cell_h > 0) ? (float)app->font.cell_h : 16.0f;

    if (tab && tab->root) {
        TermPane *panes[TERM_MAX_TOTAL_PANES];
        size_t count = workspace_collect_panes(&app->ws, panes, TERM_MAX_TOTAL_PANES);
        for (size_t i = 0; i < count; i++) {
            TermPane *p = panes[i];
            if (!p || !p->term) continue;
            if (app->cfg.smooth_scroll) {
                int max_sb = terminal_scrollback_count(p->term);
                float max_px = (float)max_sb * cell_h;
                motion_scroll_clamp(&p->smooth_scroll, max_px);
                if (p->smooth_scroll.active) {
                    float prev_px = p->smooth_scroll.px_cur;
                    float prev_alpha = p->smooth_scroll.scrollbar_alpha;
                    bool still = motion_scroll_step(&p->smooth_scroll, dt_sec, now_ms);
                    int new_off = (cell_h > 0.0f) ? (int)floorf(p->smooth_scroll.px_cur / cell_h) : 0;
                    if (new_off < 0) new_off = 0;
                    if (new_off > max_sb) new_off = max_sb;
                    float new_sub_y = p->smooth_scroll.px_cur - (float)new_off * cell_h;
                    if (new_sub_y < 0.0f) new_sub_y = 0.0f;
                    if (new_off != p->scrollback_offset ||
                        fabsf(new_sub_y - p->scroll_sub_y) > 0.05f ||
                        fabsf(p->smooth_scroll.px_cur - prev_px) > 0.05f ||
                        fabsf(p->smooth_scroll.scrollbar_alpha - prev_alpha) > 0.002f) {
                        p->dirty = true;
                        renderer_invalidate(&app->rs);
                    }
                    p->scrollback_offset = new_off;
                    p->scroll_sub_y = new_sub_y;
                    if (still) anim_active = true;
                }
            } else {
                p->scroll_sub_y = 0.0f;
            }

            if (p == tab->active_pane && app->cfg.smooth_cursor && p->scrollback_offset == 0) {
                if (p->smooth_cursor.active) {
                    if (motion_cursor_step(&p->smooth_cursor, dt_sec)) {
                        anim_active = true;
                    }
                    renderer_invalidate(&app->rs);
                }
            }

            if (p->bell_flashing && now_ms < p->bell_flash_until_ms) {
                anim_active = true;
            }
            uint8_t pstate = TERM_PROGRESS_NONE, ppct = 0;
            terminal_progress(p->term, &pstate, &ppct);
            if (pstate == TERM_PROGRESS_INDETERMINATE) {
                anim_active = true;
            }
        }
    }

    if (app->toast.active) {
        float unused_slide = 0.0f;
        (void)motion_toast_eval(&app->toast, now_ms, &unused_slide);
        if (app->toast.active) {
            anim_active = true;
        }
        renderer_invalidate(&app->rs);
    }

    return anim_active;
}

static void spawn_detached_exec(const char *path, char *const argv[], bool use_path)
{
    pid_t pid = fork();
    if (pid > 0) {
        int st = 0;
        (void)waitpid(pid, &st, 0);
    } else if (pid == 0) {
        (void)setsid();
        pid_t grand = fork();
        if (grand == 0) {
            int null_fd = open("/dev/null", O_RDWR);
            if (null_fd >= 0) {
                (void)dup2(null_fd, STDIN_FILENO);
                (void)dup2(null_fd, STDOUT_FILENO);
                (void)dup2(null_fd, STDERR_FILENO);
                if (null_fd > STDERR_FILENO) close(null_fd);
            }
            if (use_path) {
                execvp(path, argv);
            } else {
                execv(path, argv);
            }
            _exit(127);
        }
        _exit(0);
    }
}

static void spawn_new_window(const char *cwd)
{
    char exe_path[4096];
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (n <= 0) return;
    exe_path[n] = '\0';

    if (cwd && cwd[0] == '/') {
        char *const argv[] = { "terminal", "--working-directory", (char *)cwd, NULL };
        spawn_detached_exec(exe_path, argv, false);
    } else {
        char *const argv[] = { "terminal", NULL };
        spawn_detached_exec(exe_path, argv, false);
    }
}

static void pane_notify_cb(void *user, const char *title, const char *body)
{
    TermPane *pane = (TermPane *)user;
    if (!pane || !pane->app) return;
    TermApp *app = (TermApp *)pane->app;
    if (!app->cfg.desktop_notifications) return;

    Uint64 now = SDL_GetTicks();
    if (app->has_notified && (now - app->last_notify_ms) < TERM_NOTIFY_MIN_INTERVAL_MS) {
        return;
    }
    app->has_notified = true;
    app->last_notify_ms = now;

    const char *t = (title && title[0] != '\0') ? title : "Native Terminal";
    const char *b = body ? body : "";
    char *const argv[] = { "notify-send", "-a", "Native Terminal", "--", (char *)t, (char *)b, NULL };
    spawn_detached_exec("notify-send", argv, true);
}

static void pane_reply_cb(void *user, const uint8_t *data, size_t len)
{
    TermPane *pane = (TermPane *)user;
    if (!pane || !pane->io || !data || len == 0) return;
    (void)io_thread_write_outbound(pane->io, data, len, true);
}

static void pane_title_cb(void *user, const char *utf8_title)
{
    TermPane *pane = (TermPane *)user;
    if (!pane || !pane->app) return;
    TermApp *app = (TermApp *)pane->app;
    if (utf8_title && utf8_title[0] != '\0') {
        snprintf(pane->title, sizeof(pane->title), "%s", utf8_title);
    } else {
        pane->title[0] = '\0';
    }
    if (workspace_active_pane(&app->ws) == pane) {
        window_set_title(&app->win, pane->title);
    }
    if (workspace_tab_bar_height(&app->ws, &app->cfg, app->win.display_scale) > 0) {
        renderer_invalidate(&app->rs);
    }
}

static void pane_clipboard_write_cb(void *user, const char *utf8_text, size_t len)
{
    TermPane *pane = (TermPane *)user;
    if (!pane || !pane->app || !utf8_text) return;
    TermApp *app = (TermApp *)pane->app;
    if (!app->cfg.osc52_write) return;
    if (len == 0) {
        (void)SDL_SetClipboardText("");
        return;
    }
    char *copy = malloc(len + 1);
    if (!copy) return;
    memcpy(copy, utf8_text, len);
    copy[len] = '\0';
    (void)SDL_SetClipboardText(copy);
    free(copy);
}

static void destroy_pane(TermPane *pane, void *user)
{
    TermApp *app = (TermApp *)user;
    if (!pane) return;
    if (app) {
        renderer_evict_pane_gfx(&app->rs, pane->id);
        if (app->input.hover_pane_id == pane->id) {
            app->input.hover_pane_id = 0;
            app->input.hover_hyperlink_id = 0;
            app->input.hover_url_abs_row = -1;
            app->input.hover_url_start_col = -1;
            app->input.hover_url_end_col = -1;
            app->input.hover_url_uri[0] = '\0';
            window_set_cursor_kind(&app->win, TERM_CURSOR_KIND_DEFAULT);
        }
        if (app->input.mouse_drag_pane == pane) {
            app->input.mouse_drag_pane = NULL;
        }
        if (app->input.ctx_menu.open && app->input.ctx_menu.target_pane_id == pane->id) {
            input_dismiss_context_menu(&app->input);
        }
    }
    if (pane->io) {
        TerminalIoThread *io = pane->io;
        pane->io = NULL;
        io_thread_stop_and_join(io);
    }
    if (pane->pty) {
        (void)pty_close_and_reap(pane->pty, 1500);
        pane->pty = NULL;
    }
    paste_queue_free(&pane->paste);
    if (pane->term) {
        terminal_destroy(pane->term);
        pane->term = NULL;
    }
    free(pane);
}

static bool confirm_close_running(TermWindow *win, bool whole_window)
{
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel" },
        { 0, 1, "Close" },
    };
    const SDL_MessageBoxData data = {
        .flags = SDL_MESSAGEBOX_WARNING,
        .window = win ? win->window : NULL,
        .title = whole_window ? "Close Terminal?" : "Close Running Pane?",
        .message = "A command is still running. Close anyway?",
        .numbuttons = 2,
        .buttons = buttons,
        .colorScheme = NULL,
    };
    int button_id = 0;
    if (!SDL_ShowMessageBox(&data, &button_id)) return false;
    return button_id == 1;
}

static bool any_pane_running(TermWorkspace *ws)
{
    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = workspace_collect_panes(ws, panes, TERM_MAX_TOTAL_PANES);
    for (size_t i = 0; i < count; i++) {
        if (panes[i]->term && terminal_command_running(panes[i]->term)) {
            return true;
        }
    }
    return false;
}

static TermPane *create_pane_from_pty(TermApp *app, TerminalPty *pty, int cols, int rows)
{
    TermPane *pane = calloc(1, sizeof(*pane));
    if (!pane) return NULL;
    pane->pty = pty;
    pane->cols = cols;
    pane->rows = rows;
    pane->app = app;
    pane->dirty = true;
    paste_queue_init(&pane->paste);

    int sb_cap = app->cfg.scrollback_lines > 0
                     ? app->cfg.scrollback_lines
                     : TERM_DEFAULT_SCROLLBACK;
    pane->scrollback_cap = sb_cap;

    TerminalConfig tcfg = {
        .columns = cols,
        .rows = rows,
        .scrollback_lines = sb_cap,
        .reply = pane_reply_cb,
        .title = pane_title_cb,
        .clipboard_write = pane_clipboard_write_cb,
        .notify = pane_notify_cb,
        .default_fg_rgb = app->cfg.fg,
        .default_bg_rgb = app->cfg.bg,
        .default_cursor_rgb = app->cfg.cursor,
        .user = pane,
    };
    pane->term = terminal_create(&tcfg);
    if (!pane->term) {
        pane->pty = NULL;
        free(pane);
        return NULL;
    }
    sync_pane_colors(pane, &app->cfg);
    if (app->font.cell_w > 0 && app->font.cell_h > 0) {
        terminal_set_cell_size(pane->term, app->font.cell_w, app->font.cell_h);
    }
    pane->last_bell_count = terminal_bell_count(pane->term);

    pane->io = io_thread_start(pty_master_fd(pty), wake_ui_cb, app);
    if (!pane->io) {
        terminal_destroy(pane->term);
        pane->term = NULL;
        pane->pty = NULL;
        free(pane);
        return NULL;
    }
    return pane;
}

static TermPane *spawn_new_pane(TermApp *app, int cols, int rows, const char *working_dir)
{
    TerminalPtySpawnOpts opts = {
        .cols = cols,
        .rows = rows,
        .shell_path = (app->cfg.shell[0] != '\0') ? app->cfg.shell : NULL,
        .working_dir = (working_dir && working_dir[0] != '\0') ? working_dir : NULL,
        .shell_integration = app->cfg.shell_integration,
        .cli_toolkit = app->cfg.cli_toolkit,
        .integration_dir = (app->integration_dir[0] != '\0') ? app->integration_dir : NULL,
    };
    int err = 0;
    TerminalPty *pty = pty_spawn_ex(&opts, &err);
    if (!pty) {
        fprintf(stderr, "terminal: pty_spawn_ex failed (errno=%d)\n", err);
        return NULL;
    }
    TermPane *pane = create_pane_from_pty(app, pty, cols, rows);
    if (!pane) {
        (void)pty_close_and_reap(pty, 1500);
        return NULL;
    }
    if (app->font.cell_w > 0 && app->font.cell_h > 0) {
        terminal_set_cell_size(pane->term, app->font.cell_w, app->font.cell_h);
        (void)pty_resize_px(pane->pty, cols, rows,
                            cols * app->font.cell_w, rows * app->font.cell_h);
        pane->last_cell_w = app->font.cell_w;
        pane->last_cell_h = app->font.cell_h;
    }
    return pane;
}

static void sync_pane_sizes(TermApp *app)
{
    workspace_compute_layout(&app->ws, &app->font, &app->cfg,
                             app->win.px_w, app->win.px_h, app->win.display_scale);

    int cell_w = app->font.cell_w > 0 ? app->font.cell_w : 0;
    int cell_h = app->font.cell_h > 0 ? app->font.cell_h : 0;

    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = workspace_collect_panes(&app->ws, panes, TERM_MAX_TOTAL_PANES);
    for (size_t i = 0; i < count; i++) {
        TermPane *p = panes[i];
        const TerminalScreen *scr = terminal_screen(p->term);
        bool grid_changed = (scr && (scr->columns != p->cols || scr->rows != p->rows));
        bool cell_changed = (cell_w > 0 && cell_h > 0 &&
                             (p->last_cell_w != cell_w || p->last_cell_h != cell_h));
        if (grid_changed) {
            if (terminal_resize(p->term, p->cols, p->rows)) {
                int max_sb = terminal_scrollback_count(p->term);
                if (p->scrollback_offset > max_sb) p->scrollback_offset = max_sb;
                motion_cursor_reset(&p->smooth_cursor);
                if (cell_h > 0) {
                    motion_scroll_clamp(&p->smooth_scroll, (float)max_sb * (float)cell_h);
                }
                p->dirty = true;
            }
        }
        if (cell_changed) {
            terminal_set_cell_size(p->term, cell_w, cell_h);
        }
        if (grid_changed || cell_changed) {
            (void)pty_resize_px(p->pty, p->cols, p->rows,
                                p->cols * cell_w, p->rows * cell_h);
            p->last_cell_w = cell_w;
            p->last_cell_h = cell_h;
        }
    }
    renderer_invalidate(&app->rs);
}

static void handle_resize(TermApp *app)
{
    input_reset_layout_refs(&app->input);
    window_update_metrics(&app->win);
    (void)font_set_scale(&app->font, app->win.display_scale);
    sync_pane_sizes(app);
}

/* --------------------------------------------------------------------------
 * Search overlay helpers (Ctrl+Shift+F)
 * -------------------------------------------------------------------------- */

static void search_free(TermSearchState *s)
{
    free(s->matches);
    memset(s, 0, sizeof(*s));
}

static void search_scroll_to_match(TermApp *app)
{
    TermPane *p = workspace_active_pane(&app->ws);
    if (!p || !p->term || app->search.match_count == 0) return;
    if (app->search.current_idx < 0 || app->search.current_idx >= (int)app->search.match_count) {
        app->search.current_idx = 0;
    }
    const TerminalSearchMatch *m = &app->search.matches[app->search.current_idx];
    const TerminalScreen *scr = terminal_screen(p->term);
    if (!scr) return;
    int sb_count = terminal_scrollback_count(p->term);
    int top_abs = sb_count - p->scrollback_offset;
    int bot_abs = top_abs + scr->rows - 1;
    if (m->abs_row < top_abs || m->abs_row > bot_abs) {
        int desired_top = m->abs_row - scr->rows / 3;
        int new_off = sb_count - desired_top;
        if (new_off < 0) new_off = 0;
        if (new_off > sb_count) new_off = sb_count;
        if (app->cfg.smooth_scroll && app->font.cell_h > 0) {
            float cell_h = (float)app->font.cell_h;
            motion_scroll_set_target(&p->smooth_scroll, (float)new_off * cell_h,
                                     (float)sb_count * cell_h, false, SDL_GetTicks());
        } else {
            p->scrollback_offset = new_off;
            p->scroll_sub_y = 0.0f;
            motion_scroll_reset(&p->smooth_scroll);
        }
    }
    p->dirty = true;
    renderer_invalidate(&app->rs);
}

static void search_run(TermApp *app)
{
    TermPane *p = workspace_active_pane(&app->ws);
    app->search.match_count = 0;
    app->search.current_idx = 0;
    if (!p || !p->term || app->search.query_len == 0) {
        renderer_invalidate(&app->rs);
        return;
    }
    if (!app->search.matches) {
        app->search.match_cap = 1024;
        app->search.matches = malloc(app->search.match_cap * sizeof(TerminalSearchMatch));
        if (!app->search.matches) {
            app->search.match_cap = 0;
            return;
        }
    }
    app->search.match_count = terminal_search(p->term, app->search.query, false,
                                              app->search.matches, app->search.match_cap);
    if (app->search.match_count > 0) {
        app->search.current_idx = (int)app->search.match_count - 1;
        search_scroll_to_match(app);
    }
    renderer_invalidate(&app->rs);
}

static void search_step(TermApp *app, int delta)
{
    if (app->search.match_count == 0) return;
    int n = (int)app->search.match_count;
    app->search.current_idx = (app->search.current_idx + delta) % n;
    if (app->search.current_idx < 0) app->search.current_idx += n;
    search_scroll_to_match(app);
}

static void search_pop_utf8(TermSearchState *s)
{
    if (s->query_len == 0) return;
    while (s->query_len > 0 && ((uint8_t)s->query[s->query_len - 1] & 0xC0u) == 0x80u) {
        s->query_len--;
    }
    if (s->query_len > 0) s->query_len--;
    s->query[s->query_len] = '\0';
}

/* --------------------------------------------------------------------------
 * Focus & action dispatch
 * -------------------------------------------------------------------------- */

static void sync_active_context(TermApp *app, TermPane *prev_alive, bool notify_focus)
{
    TermPane *active = workspace_active_pane(&app->ws);
    if (notify_focus && prev_alive && prev_alive != active) {
        TermPane *saved = app->input.pane;
        app->input.pane = prev_alive;
        input_handle_focus(&app->input, false);
        app->input.pane = saved;
    }
    app->input.pane = active;
    if (active) {
        if (prev_alive != active) {
            motion_cursor_reset(&active->smooth_cursor);
        }
        if (notify_focus && prev_alive != active && app->win.focused) {
            input_handle_focus(&app->input, true);
        }
        window_set_title(&app->win, active->title);
    }
    if (app->search.active && prev_alive != active) {
        search_run(app);
    }
}

static void jump_prompt(TermApp *app, int dir)
{
    TermPane *p = workspace_active_pane(&app->ws);
    if (!p || !p->term) return;
    int sb_count = terminal_scrollback_count(p->term);
    int cur_top = sb_count - p->scrollback_offset;
    int target = terminal_find_prompt_row(p->term, cur_top, dir);
    if (target >= 0) {
        int new_off = sb_count - target;
        if (new_off < 0) new_off = 0;
        if (new_off > sb_count) new_off = sb_count;
        if (app->cfg.smooth_scroll && app->font.cell_h > 0) {
            float cell_h = (float)app->font.cell_h;
            motion_scroll_set_target(&p->smooth_scroll, (float)new_off * cell_h,
                                     (float)sb_count * cell_h, false, SDL_GetTicks());
        } else {
            p->scrollback_offset = new_off;
            p->scroll_sub_y = 0.0f;
        }
        p->dirty = true;
        renderer_invalidate(&app->rs);
    } else if (dir > 0 && p->scrollback_offset > 0) {
        if (app->cfg.smooth_scroll && app->font.cell_h > 0) {
            motion_scroll_set_target(&p->smooth_scroll, 0.0f,
                                     (float)sb_count * (float)app->font.cell_h,
                                     false, SDL_GetTicks());
        } else {
            p->scrollback_offset = 0;
            p->scroll_sub_y = 0.0f;
        }
        p->dirty = true;
        renderer_invalidate(&app->rs);
    }
}

static void sync_all_pane_colors(TermApp *app)
{
    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = workspace_collect_panes(&app->ws, panes, TERM_MAX_TOTAL_PANES);
    for (size_t i = 0; i < count; i++) {
        sync_pane_colors(panes[i], &app->cfg);
        panes[i]->dirty = true;
    }
}

static void handle_action(TermApp *app, TermAction act)
{
    if (act.kind == TERM_ACTION_NONE) return;

    switch (act.kind) {
    case TERM_ACTION_NEW_TAB: {
        if (app->ws.tab_count >= TERM_MAX_TABS) break;
        input_reset_layout_refs(&app->input);
        TermPane *prev = workspace_active_pane(&app->ws);
        int cols = prev ? prev->cols : 80;
        int rows = prev ? prev->rows : 24;
        char cwd[TERM_MAX_CWD_BYTES];
        const char *wd = pane_current_cwd(prev, cwd, sizeof(cwd)) ? cwd : NULL;
        TermPane *pane = spawn_new_pane(app, cols, rows, wd);
        if (!pane) break;
        if (!workspace_add_tab(&app->ws, pane)) {
            destroy_pane(pane, app);
            break;
        }
        sync_pane_sizes(app);
        sync_active_context(app, prev, true);
        break;
    }
    case TERM_ACTION_SPLIT_VERT:
    case TERM_ACTION_SPLIT_HORIZ: {
        input_reset_layout_refs(&app->input);
        TermSplitDir dir = (act.kind == TERM_ACTION_SPLIT_VERT)
                               ? TERM_SPLIT_VERTICAL : TERM_SPLIT_HORIZONTAL;
        TermPane *prev = workspace_active_pane(&app->ws);
        int cols = prev ? (dir == TERM_SPLIT_VERTICAL ? prev->cols / 2 : prev->cols) : 40;
        int rows = prev ? (dir == TERM_SPLIT_HORIZONTAL ? prev->rows / 2 : prev->rows) : 12;
        if (cols < 2) cols = 2;
        if (rows < 1) rows = 1;
        char cwd[TERM_MAX_CWD_BYTES];
        const char *wd = pane_current_cwd(prev, cwd, sizeof(cwd)) ? cwd : NULL;
        TermPane *pane = spawn_new_pane(app, cols, rows, wd);
        if (!pane) break;
        if (!workspace_split_active(&app->ws, dir, pane)) {
            destroy_pane(pane, app);
            break;
        }
        sync_pane_sizes(app);
        sync_active_context(app, prev, true);
        break;
    }
    case TERM_ACTION_CLOSE_PANE: {
        input_reset_layout_refs(&app->input);
        TermPane *active = workspace_active_pane(&app->ws);
        if (!active) { app->running = false; break; }
        if (app->cfg.confirm_close_running && active->term &&
            terminal_command_running(active->term)) {
            if (!confirm_close_running(&app->win, false)) break;
        }
        bool still_open = workspace_close_pane(&app->ws, active, destroy_pane, app);
        if (!still_open) { app->running = false; break; }
        sync_pane_sizes(app);
        sync_active_context(app, NULL, true);
        break;
    }
    case TERM_ACTION_CLOSE_TAB: {
        int idx = act.index;
        if (idx < 0 || idx >= app->ws.tab_count) break;
        input_reset_layout_refs(&app->input);
        if (app->cfg.confirm_close_running && workspace_tab_has_running(&app->ws, idx)) {
            if (!confirm_close_running(&app->win, false)) break;
        }
        bool still_open = workspace_close_tab(&app->ws, idx, destroy_pane, app);
        if (!still_open) { app->running = false; break; }
        sync_pane_sizes(app);
        sync_active_context(app, NULL, true);
        break;
    }
    case TERM_ACTION_NEXT_TAB: {
        input_reset_layout_refs(&app->input);
        TermPane *prev = workspace_active_pane(&app->ws);
        workspace_cycle_tab(&app->ws, +1);
        sync_active_context(app, prev, true);
        renderer_invalidate(&app->rs);
        break;
    }
    case TERM_ACTION_PREV_TAB: {
        input_reset_layout_refs(&app->input);
        TermPane *prev = workspace_active_pane(&app->ws);
        workspace_cycle_tab(&app->ws, -1);
        sync_active_context(app, prev, true);
        renderer_invalidate(&app->rs);
        break;
    }
    case TERM_ACTION_TAB_INDEX: {
        input_reset_layout_refs(&app->input);
        TermPane *prev = workspace_active_pane(&app->ws);
        workspace_select_tab(&app->ws, act.index);
        sync_active_context(app, prev, true);
        renderer_invalidate(&app->rs);
        break;
    }
    case TERM_ACTION_FOCUS_LEFT: {
        TermPane *prev = workspace_active_pane(&app->ws);
        if (workspace_focus_direction(&app->ws, -1, 0)) {
            sync_active_context(app, prev, true);
            renderer_invalidate(&app->rs);
        }
        break;
    }
    case TERM_ACTION_FOCUS_RIGHT: {
        TermPane *prev = workspace_active_pane(&app->ws);
        if (workspace_focus_direction(&app->ws, +1, 0)) {
            sync_active_context(app, prev, true);
            renderer_invalidate(&app->rs);
        }
        break;
    }
    case TERM_ACTION_FOCUS_UP: {
        TermPane *prev = workspace_active_pane(&app->ws);
        if (workspace_focus_direction(&app->ws, 0, -1)) {
            sync_active_context(app, prev, true);
            renderer_invalidate(&app->rs);
        }
        break;
    }
    case TERM_ACTION_FOCUS_DOWN: {
        TermPane *prev = workspace_active_pane(&app->ws);
        if (workspace_focus_direction(&app->ws, 0, +1)) {
            sync_active_context(app, prev, true);
            renderer_invalidate(&app->rs);
        }
        break;
    }
    case TERM_ACTION_COPY: {
        TermPane *p = workspace_active_pane(&app->ws);
        bool had_sel = (p && p->sel.has_selection);
        input_copy_selection(&app->input);
        if (had_sel) {
            show_toast(app, "✓ Copied");
        }
        break;
    }
    case TERM_ACTION_PASTE:
        input_paste_clipboard(&app->input);
        break;
    case TERM_ACTION_ZOOM_IN:
        if (font_set_base_size(&app->font, app->font.base_pt_size + 1.0f)) {
            sync_pane_sizes(app);
            char msg[48];
            snprintf(msg, sizeof(msg), "Font: %.1f pt", app->font.base_pt_size);
            show_toast(app, msg);
        }
        break;
    case TERM_ACTION_ZOOM_OUT:
        if (font_set_base_size(&app->font, app->font.base_pt_size - 1.0f)) {
            sync_pane_sizes(app);
            char msg[48];
            snprintf(msg, sizeof(msg), "Font: %.1f pt", app->font.base_pt_size);
            show_toast(app, msg);
        }
        break;
    case TERM_ACTION_ZOOM_RESET:
        if (font_set_base_size(&app->font, app->base_font_size)) {
            sync_pane_sizes(app);
            char msg[48];
            snprintf(msg, sizeof(msg), "Font: %.1f pt", app->font.base_pt_size);
            show_toast(app, msg);
        }
        break;
    case TERM_ACTION_RELOAD_CONFIG: {
        TerminalAppConfig reloaded;
        bool ok = false;
        if (app->has_cli_config_file && app->cfg_path[0] != '\0') {
            config_init_defaults(&reloaded);
            ok = config_load_file(&reloaded, app->cfg_path);
        } else {
            ok = config_load_default(&reloaded, app->cfg_path, sizeof(app->cfg_path));
        }
        if (ok) {
            app->cfg = reloaded;
            app->base_font_size = app->cfg.font_size;
            (void)SDL_SetWindowOpacity(app->win.window, app->cfg.opacity);
            (void)font_set_color_emoji(&app->font, app->cfg.color_emoji);
            (void)font_reload(&app->font, app->cfg.font_path, app->cfg.font_size,
                              app->win.display_scale);
            sync_all_pane_colors(app);
            sync_pane_sizes(app);
            show_toast(app, "✓ Config Reloaded");
        }
        break;
    }
    case TERM_ACTION_CYCLE_THEME: {
        const char *next = config_next_theme_name(app->cfg.theme);
        if (config_apply_theme(&app->cfg, next)) {
            sync_all_pane_colors(app);
            char msg[80];
            snprintf(msg, sizeof(msg), "Theme: %s", app->cfg.theme);
            show_toast(app, msg);
        }
        break;
    }
    case TERM_ACTION_SEARCH_TOGGLE:
        app->search.active = !app->search.active;
        if (app->search.active) {
            search_run(app);
        } else {
            app->search.match_count = 0;
        }
        renderer_invalidate(&app->rs);
        break;
    case TERM_ACTION_TOGGLE_INSPECTOR:
        app->inspector_open = !app->inspector_open;
        renderer_invalidate(&app->rs);
        break;
    case TERM_ACTION_CLEAR_SCROLLBACK: {
        TermPane *p = workspace_active_pane(&app->ws);
        if (p && p->term) {
            terminal_clear_scrollback(p->term);
            p->scrollback_offset = 0;
            p->scroll_sub_y = 0.0f;
            motion_scroll_reset(&p->smooth_scroll);
            p->sel.active = false;
            p->sel.has_selection = false;
            p->dirty = true;
            renderer_invalidate(&app->rs);
        }
        break;
    }
    case TERM_ACTION_RESET_TERMINAL: {
        TermPane *p = workspace_active_pane(&app->ws);
        if (p && p->term) {
            terminal_reset(p->term);
            sync_pane_colors(p, &app->cfg);
            if (app->font.cell_w > 0 && app->font.cell_h > 0) {
                terminal_set_cell_size(p->term, app->font.cell_w, app->font.cell_h);
            }
            p->scrollback_offset = 0;
            p->scroll_sub_y = 0.0f;
            motion_scroll_reset(&p->smooth_scroll);
            motion_cursor_reset(&p->smooth_cursor);
            p->sel.active = false;
            p->sel.has_selection = false;
            p->last_bell_count = terminal_bell_count(p->term);
            p->bell_flashing = false;
            p->bell_flash_until_ms = 0;
            p->dirty = true;
            renderer_invalidate(&app->rs);
        }
        break;
    }
    case TERM_ACTION_PROMPT_PREV:
        jump_prompt(app, -1);
        break;
    case TERM_ACTION_PROMPT_NEXT:
        jump_prompt(app, +1);
        break;
    case TERM_ACTION_ZOOM_PANE:
        if (workspace_toggle_zoom(&app->ws)) {
            input_reset_layout_refs(&app->input);
            sync_pane_sizes(app);
            show_toast(app, workspace_is_zoomed(&app->ws) ? "Pane Zoomed" : "Split Restored");
        }
        break;
    case TERM_ACTION_NEW_WINDOW: {
        TermPane *active = workspace_active_pane(&app->ws);
        char cwd[TERM_MAX_CWD_BYTES];
        const char *wd = pane_current_cwd(active, cwd, sizeof(cwd)) ? cwd : NULL;
        spawn_new_window(wd);
        break;
    }
    case TERM_ACTION_WIN_CLOSE:
        if (app->cfg.confirm_close_running && any_pane_running(&app->ws)) {
            if (!confirm_close_running(&app->win, true)) {
                break;
            }
        }
        app->running = false;
        break;
    case TERM_ACTION_WIN_MINIMIZE:
        window_minimize(&app->win);
        break;
    case TERM_ACTION_WIN_TOGGLE_MAXIMIZE:
        window_toggle_maximize(&app->win);
        break;
    case TERM_ACTION_NONE:
        break;
    }
}

static void dispatch_event(TermApp *app, const SDL_Event *ev)
{
    if (ev->type == app->wake_event_type) {
        app->io_wakeup = true;
        return;
    }

    switch (ev->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (app->cfg.confirm_close_running && any_pane_running(&app->ws)) {
            if (!confirm_close_running(&app->win, true)) {
                break;
            }
        }
        app->running = false;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        update_frame_interval(app);
        handle_resize(app);
        break;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        update_frame_interval(app);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (app->input.hover_tl_group || app->input.hover_tl_idx != TERM_TL_NONE ||
            app->input.hover_tab_idx != -1 || app->input.hover_tab_close_idx != -1 ||
            app->input.hover_tab_plus) {
            app->input.hover_tl_group = false;
            app->input.hover_tl_idx = TERM_TL_NONE;
            app->input.hover_tab_idx = -1;
            app->input.hover_tab_close_idx = -1;
            app->input.hover_tab_plus = false;
            renderer_invalidate(&app->rs);
        }
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
        renderer_invalidate(&app->rs);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        app->win.focused = true;
        input_handle_focus(&app->input, true);
        renderer_invalidate(&app->rs);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        app->win.focused = false;
        input_reset_layout_refs(&app->input);
        input_handle_focus(&app->input, false);
        renderer_invalidate(&app->rs);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (app->input.ctx_menu.open && ev->key.key == SDLK_ESCAPE) {
            input_dismiss_context_menu(&app->input);
            break;
        }
        if (app->search.active) {
            SDL_Keycode k = ev->key.key;
            bool shift = (ev->key.mod & SDL_KMOD_SHIFT) != 0;
            bool ctrl = (ev->key.mod & SDL_KMOD_CTRL) != 0;
            if (k == SDLK_ESCAPE || (ctrl && shift && k == SDLK_F)) {
                app->search.active = false;
                app->search.match_count = 0;
                renderer_invalidate(&app->rs);
                break;
            }
            if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                search_step(app, shift ? -1 : +1);
                break;
            }
            if (k == SDLK_BACKSPACE) {
                search_pop_utf8(&app->search);
                search_run(app);
                break;
            }
            break;
        }
        if (app->input.ctx_menu.open) {
            input_dismiss_context_menu(&app->input);
        }
        handle_action(app, input_handle_key_down(&app->input, &ev->key));
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (app->search.active) {
            size_t tlen = strlen(ev->text.text);
            if (tlen > 0 && app->search.query_len + tlen <= TERM_SEARCH_MAX_QUERY) {
                memcpy(app->search.query + app->search.query_len, ev->text.text, tlen);
                app->search.query_len += tlen;
                app->search.query[app->search.query_len] = '\0';
                search_run(app);
            }
            break;
        }
        input_handle_text_input(&app->input, &ev->text);
        break;
    case SDL_EVENT_TEXT_EDITING:
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        if (input_handle_mouse_button_down(&app->input, &ev->button)) {
            sync_active_context(app, NULL, false);
        }
        TermAction mact = input_take_pending_action(&app->input);
        if (mact.kind != TERM_ACTION_NONE) {
            handle_action(app, mact);
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        input_handle_mouse_motion(&app->input, &ev->motion);
        if (input_take_layout_dirty(&app->input)) {
            sync_pane_sizes(app);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        input_handle_mouse_button_up(&app->input, &ev->button);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        input_handle_mouse_wheel(&app->input, &ev->wheel);
        break;
    default:
        break;
    }
}

int main(int argc, char **argv)
{
    setlocale(LC_CTYPE, "");
    signal(SIGPIPE, SIG_IGN);

    TerminalCliOpts cli;
    if (!cli_parse(argc, argv, &cli)) {
        fprintf(stderr, "terminal: %s\n", cli.error[0] ? cli.error : "invalid arguments");
        return 1;
    }
    switch (cli.action) {
    case TERM_CLI_HELP:
        cli_print_help(stdout);
        return 0;
    case TERM_CLI_VERSION:
        cli_print_version(stdout);
        return 0;
    case TERM_CLI_LIST_THEMES:
        config_list_themes(stdout);
        return 0;
    case TERM_CLI_EXIT_OK:
        return 0;
    case TERM_CLI_EXIT_ERR:
        fprintf(stderr, "terminal: %s\n", cli.error[0] ? cli.error : "invalid arguments");
        return 1;
    case TERM_CLI_SHOW_CONFIG:
    case TERM_CLI_VALIDATE_CONFIG:
    case TERM_CLI_RUN:
    default:
        break;
    }

    TermApp app;
    memset(&app, 0, sizeof(app));
    app.wake_event_type = (Uint32)-1;
    workspace_init(&app.ws);
    renderer_init(&app.rs);
    input_ctx_init(&app.input);

    bool cfg_ok = false;
    if (cli.config_file && cli.config_file[0] != '\0') {
        config_init_defaults(&app.cfg);
        snprintf(app.cfg_path, sizeof(app.cfg_path), "%s", cli.config_file);
        app.has_cli_config_file = true;
        cfg_ok = config_load_file(&app.cfg, cli.config_file);
        if (!cfg_ok) {
            fprintf(stderr, "terminal: failed to load config '%s'\n", cli.config_file);
            renderer_destroy(&app.rs);
            input_ctx_destroy(&app.input);
            return 1;
        }
    } else {
        cfg_ok = config_load_default(&app.cfg, app.cfg_path, sizeof(app.cfg_path));
        if (!cfg_ok && cli.action == TERM_CLI_VALIDATE_CONFIG) {
            fprintf(stderr, "terminal: failed to load config '%s'\n", app.cfg_path);
            renderer_destroy(&app.rs);
            input_ctx_destroy(&app.input);
            return 1;
        }
    }

    if (cli.theme && cli.theme[0] != '\0') {
        if (!config_apply_theme(&app.cfg, cli.theme)) {
            fprintf(stderr, "terminal: unknown theme '%s' (use --list-themes)\n", cli.theme);
            renderer_destroy(&app.rs);
            input_ctx_destroy(&app.input);
            return 1;
        }
    }
    if (cli.has_font_size) {
        float fs = cli.font_size;
        if (fs < TERM_CFG_MIN_FONT_SIZE) fs = TERM_CFG_MIN_FONT_SIZE;
        if (fs > TERM_CFG_MAX_FONT_SIZE) fs = TERM_CFG_MAX_FONT_SIZE;
        app.cfg.font_size = fs;
    }
    if (cli.has_opacity) {
        float op = cli.opacity;
        if (op < TERM_CFG_MIN_OPACITY) op = TERM_CFG_MIN_OPACITY;
        if (op > TERM_CFG_MAX_OPACITY) op = TERM_CFG_MAX_OPACITY;
        app.cfg.opacity = op;
    }

    if (cli.action == TERM_CLI_VALIDATE_CONFIG) {
        fprintf(stdout, "config valid: %s\n", app.cfg_path[0] ? app.cfg_path : "(defaults)");
        renderer_destroy(&app.rs);
        input_ctx_destroy(&app.input);
        return 0;
    }
    if (cli.action == TERM_CLI_SHOW_CONFIG) {
        config_print_effective(&app.cfg, stdout);
        renderer_destroy(&app.rs);
        input_ctx_destroy(&app.input);
        return 0;
    }

    app.base_font_size = app.cfg.font_size;
    discover_shell_integration_dir(app.integration_dir, sizeof(app.integration_dir));

    /* 1. Spawn initial shell PTY BEFORE SDL_Init so process is single-threaded. */
    TerminalPtySpawnOpts init_opts = {
        .cols = 80,
        .rows = 24,
        .shell_path = (app.cfg.shell[0] != '\0') ? app.cfg.shell : NULL,
        .working_dir = (cli.working_dir && cli.working_dir[0] != '\0') ? cli.working_dir : NULL,
        .shell_integration = app.cfg.shell_integration,
        .cli_toolkit = app.cfg.cli_toolkit,
        .integration_dir = (app.integration_dir[0] != '\0') ? app.integration_dir : NULL,
        .exec_argv = cli.exec_argv,
    };
    int pty_err = 0;
    TerminalPty *initial_pty = pty_spawn_ex(&init_opts, &pty_err);
    if (!initial_pty) {
        fprintf(stderr, "terminal: failed to spawn PTY shell (errno=%d)\n", pty_err);
        renderer_destroy(&app.rs);
        input_ctx_destroy(&app.input);
        return 1;
    }

    int exit_code = 1;
    bool sdl_inited = false;
    bool ttf_inited = false;

    if (!SDL_SetAppMetadata("Native Terminal", "0.8.0",
                            "io.github.mahdi_hajizadh.Terminal")) {
        fprintf(stderr, "terminal: SDL_SetAppMetadata warning: %s\n", SDL_GetError());
    }
    (void)SDL_SetHint(SDL_HINT_APP_ID, "io.github.mahdi_hajizadh.Terminal");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "terminal: SDL_Init failed: %s\n", SDL_GetError());
        goto cleanup;
    }
    sdl_inited = true;

    if (!TTF_Init()) {
        fprintf(stderr, "terminal: TTF_Init failed: %s\n", SDL_GetError());
        goto cleanup;
    }
    ttf_inited = true;

    /* Re-check integration dir using SDL_GetBasePath() for newly spawned tabs/splits
     * if it wasn't found via XDG/HOME/cwd earlier. */
    if (app.integration_dir[0] == '\0') {
        discover_shell_integration_dir(app.integration_dir, sizeof(app.integration_dir));
    }

    app.wake_event_type = SDL_RegisterEvents(1);
    if (app.wake_event_type == (Uint32)-1) {
        fprintf(stderr, "terminal: SDL_RegisterEvents failed\n");
        goto cleanup;
    }

    const char *init_title = (cli.title && cli.title[0] != '\0') ? cli.title : "Native Terminal";
    if (!window_create_ex(&app.win, init_title, app.cfg.window_width, app.cfg.window_height,
                          app.cfg.integrated_titlebar)) {
        goto cleanup;
    }
    if (app.cfg.integrated_titlebar) {
        window_set_hit_test(&app.win, window_hit_test_cb, &app);
    }
    update_frame_interval(&app);
    (void)SDL_SetWindowOpacity(app.win.window, app.cfg.opacity);

    if (!font_init(&app.font, app.win.renderer, app.cfg.font_path,
                   app.cfg.font_size, app.win.display_scale)) {
        goto cleanup;
    }
    (void)font_set_color_emoji(&app.font, app.cfg.color_emoji);

    app.drain_buf = malloc(TERMINAL_IO_DRAIN_MAX);
    if (!app.drain_buf) {
        fprintf(stderr, "terminal: failed to allocate drain buffer\n");
        goto cleanup;
    }

    int pad_x = (int)(app.cfg.padding_x * app.win.display_scale + 0.5f);
    int pad_y = (int)(app.cfg.padding_y * app.win.display_scale + 0.5f);
    SDL_Rect full_rect = { 0, 0, app.win.px_w, app.win.px_h };
    int init_cols = 80, init_rows = 24;
    window_compute_grid_in_rect(full_rect, &app.font, pad_x, pad_y, &init_cols, &init_rows);

    TermPane *first_pane = create_pane_from_pty(&app, initial_pty, init_cols, init_rows);
    if (!first_pane) {
        fprintf(stderr, "terminal: failed to create initial pane\n");
        goto cleanup;
    }
    initial_pty = NULL;

    if (!workspace_add_tab(&app.ws, first_pane)) {
        destroy_pane(first_pane, &app);
        goto cleanup;
    }

    workspace_compute_layout(&app.ws, &app.font, &app.cfg,
                             app.win.px_w, app.win.px_h, app.win.display_scale);
    if (first_pane->cols != 80 || first_pane->rows != 24) {
        (void)terminal_resize(first_pane->term, first_pane->cols, first_pane->rows);
    }
    if (app.font.cell_w > 0 && app.font.cell_h > 0) {
        terminal_set_cell_size(first_pane->term, app.font.cell_w, app.font.cell_h);
        (void)pty_resize_px(first_pane->pty, first_pane->cols, first_pane->rows,
                            first_pane->cols * app.font.cell_w,
                            first_pane->rows * app.font.cell_h);
        first_pane->last_cell_w = app.font.cell_w;
        first_pane->last_cell_h = app.font.cell_h;
    } else {
        (void)pty_resize(first_pane->pty, first_pane->cols, first_pane->rows);
    }

    app.input.pane = first_pane;
    app.input.ws = &app.ws;
    app.input.win = &app.win;
    app.input.font = &app.font;
    app.input.cfg = &app.cfg;
    app.input.needs_redraw = &app.rs.force_redraw;

    if (!SDL_StartTextInput(app.win.window)) {
        fprintf(stderr, "terminal: SDL_StartTextInput failed: %s\n", SDL_GetError());
    }

    Uint64 last_render_ms = SDL_GetTicks();
    app.last_step_ns = SDL_GetTicksNS();
    TermRenderOverlays ov = make_overlays(&app, last_render_ms);
    renderer_draw_workspace(&app.rs, &app.win, &app.font, &app.ws, &app.cfg,
                            &app.search, &ov, last_render_ms);

    app.running = true;
    app.io_wakeup = false;
    bool more_data = false;
    bool paste_stalled = false;

    while (app.running) {
        Uint64 now = SDL_GetTicks();
        renderer_update_blink(&app.rs, &app.ws, &app.cfg, now);

        bool anim_active = renderer_any_animation_active(&app.ws, &app.cfg, &app.toast, now);
        bool want_draw = renderer_needs_draw(&app.rs, &app.ws, &app.win, &app.cfg, now);

        bool any_paste_pending = false;
        TermPane *panes[TERM_MAX_TOTAL_PANES];
        size_t pane_count = workspace_collect_panes(&app.ws, panes, TERM_MAX_TOTAL_PANES);
        for (size_t i = 0; i < pane_count; i++) {
            if (paste_queue_pending(&panes[i]->paste)) {
                any_paste_pending = true;
                break;
            }
        }

        SDL_Event ev;
        if (!app.io_wakeup && !more_data && !any_paste_pending && !want_draw && !anim_active) {
            int timeout_ms = renderer_next_timeout_ms(&app.rs, &app.ws, &app.cfg, now);
            if (timeout_ms < 0) {
                if (!SDL_WaitEvent(&ev)) break;
                app.last_step_ns = SDL_GetTicksNS();
                dispatch_event(&app, &ev);
            } else if (timeout_ms > 0) {
                if (SDL_WaitEventTimeout(&ev, timeout_ms)) {
                    app.last_step_ns = SDL_GetTicksNS();
                    dispatch_event(&app, &ev);
                }
            }
        } else if (!app.io_wakeup && !more_data && paste_stalled) {
            if (SDL_WaitEventTimeout(&ev, 5)) dispatch_event(&app, &ev);
            paste_stalled = false;
        } else if ((want_draw || anim_active) && !app.io_wakeup && !more_data && !any_paste_pending) {
            Uint64 elapsed = now - last_render_ms;
            Uint64 interval = (Uint64)app.frame_interval_ms;
            if (elapsed < interval) {
                int timeout = (int)(interval - elapsed);
                if (SDL_WaitEventTimeout(&ev, timeout)) dispatch_event(&app, &ev);
            }
        }

        while (app.running && SDL_PollEvent(&ev)) {
            dispatch_event(&app, &ev);
        }
        if (!app.running) break;

        pane_count = workspace_collect_panes(&app.ws, panes, TERM_MAX_TOTAL_PANES);

        paste_stalled = false;
        bool still_pending = false;
        for (size_t i = 0; i < pane_count; i++) {
            TermPane *p = panes[i];
            if (paste_queue_pending(&p->paste)) {
                size_t flushed = paste_queue_flush(&p->paste, p->io);
                if (paste_queue_pending(&p->paste)) {
                    still_pending = true;
                    if (flushed == 0) paste_stalled = true;
                }
            }
        }
        if (!still_pending) paste_stalled = false;

        if (app.io_wakeup || more_data) {
            app.io_wakeup = false;
            more_data = false;
            bool closed_any = false;
            Uint64 feed_now = SDL_GetTicks();
            for (size_t i = 0; i < pane_count; i++) {
                TermPane *p = panes[i];
                bool p_more = false;
                bool p_eof = false;
                size_t n = io_thread_drain_inbound(p->io, app.drain_buf, TERMINAL_IO_DRAIN_MAX,
                                                   &p_more, &p_eof);
                if (n > 0) {
                    terminal_feed(p->term, app.drain_buf, n);
                    uint64_t bell_now = terminal_bell_count(p->term);
                    if (bell_now != p->last_bell_count) {
                        p->last_bell_count = bell_now;
                        if (app.cfg.bell_visual) {
                            p->bell_flashing = true;
                            p->bell_flash_until_ms = feed_now + TERM_BELL_FLASH_MS;
                            renderer_invalidate(&app.rs);
                        }
                    }
                    p->dirty = true;
                }
                if (p_more) more_data = true;
                if (p_eof) {
                    p->eof_reached = true;
                    input_reset_layout_refs(&app.input);
                    bool still_open = workspace_close_pane(&app.ws, p, destroy_pane, &app);
                    closed_any = true;
                    if (!still_open) { app.running = false; break; }
                }
            }
            if (closed_any && app.running) {
                sync_pane_sizes(&app);
                sync_active_context(&app, NULL, true);
            }
        }

        if (!app.running) break;

        Uint64 now_ns = SDL_GetTicksNS();
        float dt_sec = (now_ns > app.last_step_ns)
                           ? (float)((double)(now_ns - app.last_step_ns) * 1e-9)
                           : 0.0f;
        if (dt_sec > MOTION_MAX_DT_SEC) dt_sec = MOTION_MAX_DT_SEC;
        app.last_step_ns = now_ns;

        now = SDL_GetTicks();
        (void)step_animations(&app, now, dt_sec);
        renderer_update_blink(&app.rs, &app.ws, &app.cfg, now);
        if (renderer_needs_draw(&app.rs, &app.ws, &app.win, &app.cfg, now)) {
            Uint64 interval = (Uint64)app.frame_interval_ms;
            if (now - last_render_ms >= interval || !more_data) {
                ov = make_overlays(&app, now);
                renderer_draw_workspace(&app.rs, &app.win, &app.font, &app.ws, &app.cfg,
                                        &app.search, &ov, now);
                last_render_ms = now;
            }
        }
    }

    exit_code = 0;

cleanup:
    if (app.win.window && sdl_inited) {
        (void)SDL_StopTextInput(app.win.window);
    }
    workspace_destroy(&app.ws, destroy_pane, &app);
    if (initial_pty) {
        (void)pty_close_and_reap(initial_pty, 1500);
        initial_pty = NULL;
    }
    search_free(&app.search);
    free(app.drain_buf);
    app.drain_buf = NULL;
    renderer_destroy(&app.rs);
    input_ctx_destroy(&app.input);
    font_destroy(&app.font);
    window_destroy(&app.win);
    if (ttf_inited) TTF_Quit();
    if (sdl_inited) SDL_Quit();
    return exit_code;
}
