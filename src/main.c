#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <locale.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    TerminalAppConfig cfg;
    char cfg_path[1024];
    float base_font_size;
    uint8_t *drain_buf;
    bool running;
    bool io_wakeup;
} TermApp;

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

static void pane_reply_cb(void *user, const uint8_t *data, size_t len)
{
    TermPane *pane = (TermPane *)user;
    if (!pane || !pane->io || !data || len == 0) {
        return;
    }
    (void)io_thread_write_outbound(pane->io, data, len, true);
}

static void pane_title_cb(void *user, const char *utf8_title)
{
    TermPane *pane = (TermPane *)user;
    if (!pane || !pane->app) {
        return;
    }
    TermApp *app = (TermApp *)pane->app;
    if (utf8_title && utf8_title[0] != '\0') {
        snprintf(pane->title, sizeof(pane->title), "%s", utf8_title);
    } else {
        pane->title[0] = '\0';
    }
    if (workspace_active_pane(&app->ws) == pane) {
        window_set_title(&app->win, pane->title);
    }
    if (app->ws.tab_count > 1) {
        renderer_invalidate(&app->rs);
    }
}

static void destroy_pane(TermPane *pane, void *user)
{
    (void)user;
    if (!pane) {
        return;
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

static TermPane *create_pane_from_pty(TermApp *app, TerminalPty *pty, int cols, int rows)
{
    TermPane *pane = calloc(1, sizeof(*pane));
    if (!pane) {
        return NULL;
    }
    pane->pty = pty;
    pane->cols = cols;
    pane->rows = rows;
    pane->app = app;
    pane->dirty = true;
    paste_queue_init(&pane->paste);

    TerminalConfig tcfg = {
        .columns = cols,
        .rows = rows,
        .scrollback_lines = app->cfg.scrollback_lines > 0
                                ? app->cfg.scrollback_lines
                                : TERM_DEFAULT_SCROLLBACK,
        .reply = pane_reply_cb,
        .title = pane_title_cb,
        .user = pane,
    };
    pane->term = terminal_create(&tcfg);
    if (!pane->term) {
        pane->pty = NULL; /* caller reaps pty on failure */
        free(pane);
        return NULL;
    }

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

static TermPane *spawn_new_pane(TermApp *app, int cols, int rows)
{
    const char *shell = (app->cfg.shell[0] != '\0') ? app->cfg.shell : NULL;
    int err = 0;
    TerminalPty *pty = pty_spawn(cols, rows, shell, &err);
    if (!pty) {
        fprintf(stderr, "terminal: pty_spawn failed (errno=%d)\n", err);
        return NULL;
    }
    TermPane *pane = create_pane_from_pty(app, pty, cols, rows);
    if (!pane) {
        (void)pty_close_and_reap(pty, 1500);
        return NULL;
    }
    return pane;
}

static void sync_pane_sizes(TermApp *app)
{
    workspace_compute_layout(&app->ws, &app->font, &app->cfg,
                             app->win.px_w, app->win.px_h, app->win.display_scale);

    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = workspace_collect_panes(&app->ws, panes, TERM_MAX_TOTAL_PANES);
    for (size_t i = 0; i < count; i++) {
        TermPane *p = panes[i];
        const TerminalScreen *scr = terminal_screen(p->term);
        if (scr && (scr->columns != p->cols || scr->rows != p->rows)) {
            if (terminal_resize(p->term, p->cols, p->rows)) {
                (void)pty_resize(p->pty, p->cols, p->rows);
                int max_sb = terminal_scrollback_count(p->term);
                if (p->scrollback_offset > max_sb) {
                    p->scrollback_offset = max_sb;
                }
                p->dirty = true;
            }
        }
    }
    renderer_invalidate(&app->rs);
}

static void handle_resize(TermApp *app)
{
    window_update_metrics(&app->win);
    (void)font_set_scale(&app->font, app->win.display_scale);
    sync_pane_sizes(app);
}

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
        if (notify_focus && prev_alive != active && app->win.focused) {
            input_handle_focus(&app->input, true);
        }
        window_set_title(&app->win, active->title);
    }
}

static void handle_action(TermApp *app, TermAction act)
{
    if (act.kind == TERM_ACTION_NONE) {
        return;
    }

    switch (act.kind) {
    case TERM_ACTION_NEW_TAB: {
        if (app->ws.tab_count >= TERM_MAX_TABS) {
            break;
        }
        TermPane *prev = workspace_active_pane(&app->ws);
        int cols = prev ? prev->cols : 80;
        int rows = prev ? prev->rows : 24;
        TermPane *pane = spawn_new_pane(app, cols, rows);
        if (!pane) {
            break;
        }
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
        TermSplitDir dir = (act.kind == TERM_ACTION_SPLIT_VERT)
                               ? TERM_SPLIT_VERTICAL
                               : TERM_SPLIT_HORIZONTAL;
        TermPane *prev = workspace_active_pane(&app->ws);
        int cols = prev ? (dir == TERM_SPLIT_VERTICAL ? prev->cols / 2 : prev->cols) : 40;
        int rows = prev ? (dir == TERM_SPLIT_HORIZONTAL ? prev->rows / 2 : prev->rows) : 12;
        if (cols < 2) cols = 2;
        if (rows < 1) rows = 1;
        TermPane *pane = spawn_new_pane(app, cols, rows);
        if (!pane) {
            break;
        }
        if (!workspace_split_active(&app->ws, dir, pane)) {
            destroy_pane(pane, app);
            break;
        }
        sync_pane_sizes(app);
        sync_active_context(app, prev, true);
        break;
    }
    case TERM_ACTION_CLOSE_PANE: {
        TermPane *active = workspace_active_pane(&app->ws);
        if (!active) {
            app->running = false;
            break;
        }
        if (app->input.mouse_drag_pane == active) {
            app->input.mouse_drag_pane = NULL;
        }
        bool still_open = workspace_close_pane(&app->ws, active, destroy_pane, app);
        if (!still_open) {
            app->running = false;
            break;
        }
        sync_pane_sizes(app);
        sync_active_context(app, NULL, true);
        break;
    }
    case TERM_ACTION_NEXT_TAB: {
        TermPane *prev = workspace_active_pane(&app->ws);
        workspace_cycle_tab(&app->ws, +1);
        sync_active_context(app, prev, true);
        renderer_invalidate(&app->rs);
        break;
    }
    case TERM_ACTION_PREV_TAB: {
        TermPane *prev = workspace_active_pane(&app->ws);
        workspace_cycle_tab(&app->ws, -1);
        sync_active_context(app, prev, true);
        renderer_invalidate(&app->rs);
        break;
    }
    case TERM_ACTION_TAB_INDEX: {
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
    case TERM_ACTION_ZOOM_IN:
        if (font_set_base_size(&app->font, app->font.base_pt_size + 1.0f)) {
            sync_pane_sizes(app);
        }
        break;
    case TERM_ACTION_ZOOM_OUT:
        if (font_set_base_size(&app->font, app->font.base_pt_size - 1.0f)) {
            sync_pane_sizes(app);
        }
        break;
    case TERM_ACTION_ZOOM_RESET:
        if (font_set_base_size(&app->font, app->base_font_size)) {
            sync_pane_sizes(app);
        }
        break;
    case TERM_ACTION_RELOAD_CONFIG: {
        TerminalAppConfig reloaded;
        if (config_load_default(&reloaded, app->cfg_path, sizeof(app->cfg_path))) {
            app->cfg = reloaded;
            app->base_font_size = app->cfg.font_size;
            (void)font_reload(&app->font, app->cfg.font_path, app->cfg.font_size,
                              app->win.display_scale);
            sync_pane_sizes(app);
            renderer_invalidate(&app->rs);
        }
        break;
    }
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
        app->running = false;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        handle_resize(app);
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
        input_handle_focus(&app->input, false);
        renderer_invalidate(&app->rs);
        break;
    case SDL_EVENT_KEY_DOWN: {
        TermAction act = input_handle_key_down(&app->input, &ev->key);
        handle_action(app, act);
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        input_handle_text_input(&app->input, &ev->text);
        break;
    case SDL_EVENT_TEXT_EDITING:
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (input_handle_mouse_button_down(&app->input, &ev->button)) {
            sync_active_context(app, NULL, false);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        input_handle_mouse_motion(&app->input, &ev->motion);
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

int main(void)
{
    setlocale(LC_CTYPE, "");
    signal(SIGPIPE, SIG_IGN);

    TermApp app;
    memset(&app, 0, sizeof(app));
    app.wake_event_type = (Uint32)-1;
    workspace_init(&app.ws);
    renderer_init(&app.rs);
    input_ctx_init(&app.input);

    (void)config_load_default(&app.cfg, app.cfg_path, sizeof(app.cfg_path));
    app.base_font_size = app.cfg.font_size;

    /* 1. Spawn the initial shell PTY BEFORE SDL_Init so the process is still
     *    single-threaded with no GUI/GPU/audio descriptors open. */
    const char *init_shell = (app.cfg.shell[0] != '\0') ? app.cfg.shell : NULL;
    int pty_err = 0;
    TerminalPty *initial_pty = pty_spawn(80, 24, init_shell, &pty_err);
    if (!initial_pty) {
        fprintf(stderr, "terminal: failed to spawn PTY shell (errno=%d)\n", pty_err);
        renderer_destroy(&app.rs);
        input_ctx_destroy(&app.input);
        return 1;
    }

    int exit_code = 1;
    bool sdl_inited = false;
    bool ttf_inited = false;

    if (!SDL_SetAppMetadata("Native Terminal", "0.3.0",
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

    app.wake_event_type = SDL_RegisterEvents(1);
    if (app.wake_event_type == (Uint32)-1) {
        fprintf(stderr, "terminal: SDL_RegisterEvents failed\n");
        goto cleanup;
    }

    if (!window_create(&app.win, "terminal", 900, 560)) {
        goto cleanup;
    }

    if (!font_init(&app.font, app.win.renderer, app.cfg.font_path,
                   app.cfg.font_size, app.win.display_scale)) {
        goto cleanup;
    }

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
    initial_pty = NULL; /* owned by first_pane now */

    if (!workspace_add_tab(&app.ws, first_pane)) {
        destroy_pane(first_pane, &app);
        goto cleanup;
    }

    if (init_cols != 80 || init_rows != 24) {
        (void)pty_resize(first_pane->pty, init_cols, init_rows);
    }

    workspace_compute_layout(&app.ws, &app.font, &app.cfg,
                             app.win.px_w, app.win.px_h, app.win.display_scale);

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
    renderer_draw_workspace(&app.rs, &app.win, &app.font, &app.ws, &app.cfg, last_render_ms);

    app.running = true;
    app.io_wakeup = false;
    bool more_data = false;
    bool paste_stalled = false;

    while (app.running) {
        Uint64 now = SDL_GetTicks();
        renderer_update_blink(&app.rs, &app.ws, &app.cfg, now);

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
        if (!app.io_wakeup && !more_data && !any_paste_pending && !want_draw) {
            int timeout_ms = renderer_next_timeout_ms(&app.rs, &app.ws, &app.cfg, now);
            if (timeout_ms < 0) {
                /* 0% CPU idle sleep when blink is off and no sync-output hold is active. */
                if (!SDL_WaitEvent(&ev)) {
                    break;
                }
                dispatch_event(&app, &ev);
            } else if (timeout_ms > 0) {
                if (SDL_WaitEventTimeout(&ev, timeout_ms)) {
                    dispatch_event(&app, &ev);
                }
            }
        } else if (!app.io_wakeup && !more_data && paste_stalled) {
            if (SDL_WaitEventTimeout(&ev, 5)) {
                dispatch_event(&app, &ev);
            }
            paste_stalled = false;
        } else if (want_draw && !app.io_wakeup && !more_data && !any_paste_pending) {
            Uint64 elapsed = now - last_render_ms;
            if (elapsed < TERM_FRAME_INTERVAL_MS) {
                int timeout = (int)(TERM_FRAME_INTERVAL_MS - elapsed);
                if (SDL_WaitEventTimeout(&ev, timeout)) {
                    dispatch_event(&app, &ev);
                }
            }
        }

        while (app.running && SDL_PollEvent(&ev)) {
            dispatch_event(&app, &ev);
        }
        if (!app.running) {
            break;
        }

        /* Refresh pane list in case events added/closed panes */
        pane_count = workspace_collect_panes(&app.ws, panes, TERM_MAX_TOTAL_PANES);

        /* Flush pending chunked paste queues across all panes */
        paste_stalled = false;
        bool still_pending = false;
        for (size_t i = 0; i < pane_count; i++) {
            TermPane *p = panes[i];
            if (paste_queue_pending(&p->paste)) {
                size_t flushed = paste_queue_flush(&p->paste, p->io);
                if (paste_queue_pending(&p->paste)) {
                    still_pending = true;
                    if (flushed == 0) {
                        paste_stalled = true;
                    }
                }
            }
        }
        if (!still_pending) {
            paste_stalled = false;
        }

        /* Drain one 64 KiB slice per pane when woken or more data remains */
        if (app.io_wakeup || more_data) {
            app.io_wakeup = false;
            more_data = false;
            bool closed_any = false;
            for (size_t i = 0; i < pane_count; i++) {
                TermPane *p = panes[i];
                bool p_more = false;
                bool p_eof = false;
                size_t n = io_thread_drain_inbound(p->io, app.drain_buf, TERMINAL_IO_DRAIN_MAX,
                                                   &p_more, &p_eof);
                if (n > 0) {
                    terminal_feed(p->term, app.drain_buf, n);
                    p->dirty = true;
                }
                if (p_more) {
                    more_data = true;
                }
                if (p_eof) {
                    p->eof_reached = true;
                    if (app.input.mouse_drag_pane == p) {
                        app.input.mouse_drag_pane = NULL;
                    }
                    bool still_open = workspace_close_pane(&app.ws, p, destroy_pane, &app);
                    closed_any = true;
                    if (!still_open) {
                        app.running = false;
                        break;
                    }
                }
            }
            if (closed_any && app.running) {
                sync_pane_sizes(&app);
                sync_active_context(&app, NULL, true);
            }
        }

        if (!app.running) {
            break;
        }

        now = SDL_GetTicks();
        renderer_update_blink(&app.rs, &app.ws, &app.cfg, now);
        if (renderer_needs_draw(&app.rs, &app.ws, &app.win, &app.cfg, now)) {
            if (now - last_render_ms >= TERM_FRAME_INTERVAL_MS || !more_data) {
                renderer_draw_workspace(&app.rs, &app.win, &app.font, &app.ws, &app.cfg, now);
                last_render_ms = now;
            }
        }
    }

    exit_code = 0;

cleanup:
    if (app.win.window && sdl_inited) {
        (void)SDL_StopTextInput(app.win.window);
    }
    /* Stops & joins EVERY pane's I/O thread and reaps EVERY child process group */
    workspace_destroy(&app.ws, destroy_pane, &app);
    if (initial_pty) {
        (void)pty_close_and_reap(initial_pty, 1500);
        initial_pty = NULL;
    }
    free(app.drain_buf);
    app.drain_buf = NULL;
    renderer_destroy(&app.rs);
    input_ctx_destroy(&app.input);
    font_destroy(&app.font);
    window_destroy(&app.win);
    if (ttf_inited) {
        TTF_Quit();
    }
    if (sdl_inited) {
        SDL_Quit();
    }
    return exit_code;
}
