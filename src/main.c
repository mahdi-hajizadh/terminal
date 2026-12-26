#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <locale.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "terminal/frontend.h"
#include "terminal/pty.h"
#include "terminal/terminal.h"

typedef struct {
    Uint32 wake_event_type;
    TerminalIoThread *io;
    TermWindow *win;
} AppContext;

static void wake_ui_cb(void *user)
{
    AppContext *app = (AppContext *)user;
    if (!app || app->wake_event_type == (Uint32)-1 || app->wake_event_type == 0) {
        return;
    }
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = app->wake_event_type;
    (void)SDL_PushEvent(&ev);
}

static void term_reply_cb(void *user, const uint8_t *data, size_t len)
{
    AppContext *app = (AppContext *)user;
    if (!app || !app->io || !data || len == 0) {
        return;
    }
    /* Automatic engine replies are rate-limited and dropped if outbound is full. */
    (void)io_thread_write_outbound(app->io, data, len, true);
}

static void term_title_cb(void *user, const char *utf8_title)
{
    AppContext *app = (AppContext *)user;
    if (!app || !app->win) {
        return;
    }
    window_set_title(app->win, utf8_title);
}

static void handle_resize(TermWindow *win,
                          TermFont *font,
                          Terminal *term,
                          TerminalPty *pty,
                          TermRenderState *rs,
                          int *scrollback_offset)
{
    window_update_metrics(win);
    if (font_set_scale(font, win->display_scale)) {
        renderer_invalidate(rs);
    }
    int cols = 80, rows = 24;
    window_compute_grid(win, font, &cols, &rows);
    const TerminalScreen *scr = terminal_screen(term);
    if (scr && (scr->columns != cols || scr->rows != rows)) {
        if (terminal_resize(term, cols, rows)) {
            (void)pty_resize(pty, cols, rows);
            int max_sb = terminal_scrollback_count(term);
            if (*scrollback_offset > max_sb) {
                *scrollback_offset = max_sb;
            }
            renderer_invalidate(rs);
        }
    } else {
        renderer_invalidate(rs);
    }
}

static void dispatch_event(const SDL_Event *ev,
                           AppContext *app,
                           TermWindow *win,
                           TermFont *font,
                           Terminal *term,
                           TerminalPty *pty,
                           TermRenderState *rs,
                           TermInputCtx *input_ctx,
                           bool *running,
                           bool *io_wakeup)
{
    if (ev->type == app->wake_event_type) {
        *io_wakeup = true;
        return;
    }

    switch (ev->type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        *running = false;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        handle_resize(win, font, term, pty, rs, input_ctx->scrollback_offset);
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
        renderer_invalidate(rs);
        break;
    case SDL_EVENT_KEY_DOWN:
        input_handle_key_down(input_ctx, &ev->key);
        break;
    case SDL_EVENT_TEXT_INPUT:
        input_handle_text_input(input_ctx, &ev->text);
        break;
    case SDL_EVENT_TEXT_EDITING:
        /* Safely ignored in v0.1 so IME pre-edit does not garble input. */
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        input_handle_mouse_button_down(input_ctx, &ev->button);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        input_handle_mouse_motion(input_ctx, &ev->motion);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        input_handle_mouse_button_up(input_ctx, &ev->button);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        input_handle_mouse_wheel(input_ctx, &ev->wheel);
        break;
    default:
        break;
    }
}

int main(void)
{
    /* Use user's UTF-8 locale so wcwidth() matches UTF-8 character widths. */
    setlocale(LC_CTYPE, "");
    /* Ignore SIGPIPE in parent (child resets SIGPIPE to SIG_DFL before execve). */
    signal(SIGPIPE, SIG_IGN);

    /* 1. Fork the shell PTY BEFORE SDL_Init so the process is still
     *    single-threaded with no GUI/GPU/audio descriptors open. */
    int pty_err = 0;
    TerminalPty *pty = pty_spawn(80, 24, NULL, &pty_err);
    if (!pty) {
        fprintf(stderr, "terminal: failed to spawn PTY shell (errno=%d)\n", pty_err);
        return 1;
    }

    int exit_code = 1;
    bool sdl_inited = false;
    bool ttf_inited = false;
    TermWindow win = {0};
    TermFont font = {0};
    Terminal *term = NULL;
    TerminalIoThread *io = NULL;
    TermPasteQueue paste = {0};
    uint8_t *drain_buf = NULL;

    if (!SDL_SetAppMetadata("Native Terminal", "0.1.0",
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

    Uint32 wake_type = SDL_RegisterEvents(1);
    if (wake_type == (Uint32)-1) {
        fprintf(stderr, "terminal: SDL_RegisterEvents failed\n");
        goto cleanup;
    }

    if (!window_create(&win, "terminal", 800, 520)) {
        goto cleanup;
    }

    if (!font_init(&font, win.renderer, TERM_DEFAULT_FONT_PT, win.display_scale)) {
        goto cleanup;
    }

    int init_cols = 80, init_rows = 24;
    window_compute_grid(&win, &font, &init_cols, &init_rows);

    AppContext app = {
        .wake_event_type = wake_type,
        .io = NULL,
        .win = &win,
    };

    TerminalConfig cfg = {
        .columns = init_cols,
        .rows = init_rows,
        .scrollback_lines = TERM_DEFAULT_SCROLLBACK,
        .reply = term_reply_cb,
        .title = term_title_cb,
        .user = &app,
    };
    term = terminal_create(&cfg);
    if (!term) {
        fprintf(stderr, "terminal: terminal_create failed\n");
        goto cleanup;
    }

    if (init_cols != 80 || init_rows != 24) {
        (void)pty_resize(pty, init_cols, init_rows);
    }

    drain_buf = malloc(TERMINAL_IO_DRAIN_MAX);
    if (!drain_buf) {
        fprintf(stderr, "terminal: failed to allocate drain buffer\n");
        goto cleanup;
    }

    io = io_thread_start(pty_master_fd(pty), wake_ui_cb, &app);
    if (!io) {
        fprintf(stderr, "terminal: io_thread_start failed\n");
        goto cleanup;
    }
    app.io = io;

    if (!SDL_StartTextInput(win.window)) {
        fprintf(stderr, "terminal: SDL_StartTextInput failed: %s\n", SDL_GetError());
    }

    TermRenderState rs;
    renderer_init(&rs);
    TermSelection sel = {0};
    paste_queue_init(&paste);
    int scrollback_offset = 0;

    TermInputCtx input_ctx = {
        .term = term,
        .io = io,
        .win = &win,
        .font = &font,
        .sel = &sel,
        .paste = &paste,
        .scrollback_offset = &scrollback_offset,
        .needs_redraw = &rs.force_redraw,
    };

    /* Initial frame */
    renderer_draw(&rs, &win, &font, term, scrollback_offset, &sel);
    Uint64 last_render_ms = SDL_GetTicks();

    bool running = true;
    bool io_wakeup = false;
    bool more_data = false;
    bool paste_stalled = false;

    while (running) {
        bool want_draw = renderer_needs_draw(&rs, term, &win, scrollback_offset, &sel);
        bool paste_wait = paste_queue_pending(&paste);

        SDL_Event ev;
        if (!io_wakeup && !more_data && !paste_wait && !want_draw) {
            /* Idle: sleep cleanly with 0% CPU until an SDL event or I/O wakeup arrives. */
            if (!SDL_WaitEvent(&ev)) {
                break;
            }
            dispatch_event(&ev, &app, &win, &font, term, pty, &rs, &input_ctx,
                           &running, &io_wakeup);
        } else if (!io_wakeup && !more_data && paste_stalled) {
            /* Outbound buffer temporarily full: wait briefly instead of busy-spinning. */
            if (SDL_WaitEventTimeout(&ev, 5)) {
                dispatch_event(&ev, &app, &win, &font, term, pty, &rs, &input_ctx,
                               &running, &io_wakeup);
            }
            paste_stalled = false;
        } else if (want_draw && !io_wakeup && !more_data && !paste_wait) {
            Uint64 now = SDL_GetTicks();
            Uint64 elapsed = now - last_render_ms;
            if (elapsed < TERM_FRAME_INTERVAL_MS) {
                int timeout = (int)(TERM_FRAME_INTERVAL_MS - elapsed);
                if (SDL_WaitEventTimeout(&ev, timeout)) {
                    dispatch_event(&ev, &app, &win, &font, term, pty, &rs, &input_ctx,
                                   &running, &io_wakeup);
                }
            }
        }

        /* Drain all currently queued SDL events so input stays snappy under heavy output. */
        while (running && SDL_PollEvent(&ev)) {
            dispatch_event(&ev, &app, &win, &font, term, pty, &rs, &input_ctx,
                           &running, &io_wakeup);
        }
        if (!running) {
            break;
        }

        /* Flush any pending chunked paste bytes without blocking. */
        if (paste_queue_pending(&paste)) {
            size_t flushed = paste_queue_flush(&paste, io);
            paste_stalled = (flushed == 0 && paste_queue_pending(&paste));
        } else {
            paste_stalled = false;
        }

        /* Drain at most one 64 KiB slice per loop iteration (lock-free during terminal_feed). */
        if (io_wakeup || more_data) {
            io_wakeup = false;
            bool eof_reached = false;
            size_t n = io_thread_drain_inbound(io, drain_buf, TERMINAL_IO_DRAIN_MAX,
                                               &more_data, &eof_reached);
            if (n > 0) {
                terminal_feed(term, drain_buf, n);
            }
            if (eof_reached) {
                running = false;
                break;
            }
        }

        /* Coalesce rendering to at most once per ~16 ms under heavy streaming output. */
        if (renderer_needs_draw(&rs, term, &win, scrollback_offset, &sel)) {
            Uint64 now = SDL_GetTicks();
            if (now - last_render_ms >= TERM_FRAME_INTERVAL_MS || !more_data) {
                renderer_draw(&rs, &win, &font, term, scrollback_offset, &sel);
                last_render_ms = SDL_GetTicks();
            }
        }
    }

    exit_code = 0;

cleanup:
    if (win.window && sdl_inited) {
        (void)SDL_StopTextInput(win.window);
    }
    if (io) {
        app.io = NULL;
        io_thread_stop_and_join(io);
        io = NULL;
    }
    if (pty) {
        (void)pty_close_and_reap(pty, 1500);
        pty = NULL;
    }
    paste_queue_free(&paste);
    free(drain_buf);
    if (term) {
        terminal_destroy(term);
        term = NULL;
    }
    font_destroy(&font);
    window_destroy(&win);
    if (ttf_inited) {
        TTF_Quit();
    }
    if (sdl_inited) {
        SDL_Quit();
    }
    return exit_code;
}
