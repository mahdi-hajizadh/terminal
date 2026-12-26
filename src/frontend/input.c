#include "terminal/frontend.h"
#include "terminal/url.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static bool pt_in_rect(SDL_Rect r, int x, int y)
{
    return r.w > 0 && r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

void input_ctx_init(TermInputCtx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->last_mouse_btn = -1;
    ctx->last_mouse_row = -1;
    ctx->last_mouse_col = -1;
    ctx->hover_tab_close_idx = -1;
    ctx->hover_tab_idx = -1;
    ctx->hover_tl_group = false;
    ctx->hover_tl_idx = TERM_TL_NONE;
    ctx->dragging_tab_idx = -1;
    ctx->ctx_menu.hover_idx = -1;
    ctx->hover_url_abs_row = -1;
    ctx->hover_url_start_col = -1;
    ctx->hover_url_end_col = -1;
    bidi_layout_init(&ctx->bidi_scratch);
}

void input_ctx_destroy(TermInputCtx *ctx)
{
    if (!ctx) return;
    bidi_layout_free(&ctx->bidi_scratch);
}

void input_reset_layout_refs(TermInputCtx *ctx)
{
    if (!ctx) return;
    ctx->drag_divider = NULL;
    ctx->drag_divider_vertical = false;
    ctx->layout_dirty = false;
    ctx->dragging_tab_idx = -1;
    ctx->tab_drag_active = false;
    ctx->hover_tab_close_idx = -1;
    ctx->hover_tab_idx = -1;
    ctx->hover_tab_plus = false;
    ctx->hover_tl_group = false;
    ctx->hover_tl_idx = TERM_TL_NONE;
    ctx->ctx_menu.open = false;
    ctx->ctx_menu.hover_idx = -1;
    if (ctx->win) {
        window_set_cursor_kind(ctx->win, TERM_CURSOR_KIND_DEFAULT);
    }
}

void input_dismiss_context_menu(TermInputCtx *ctx)
{
    if (!ctx || !ctx->ctx_menu.open) return;
    ctx->ctx_menu.open = false;
    ctx->ctx_menu.hover_idx = -1;
    if (ctx->needs_redraw) *ctx->needs_redraw = true;
}

TermAction input_take_pending_action(TermInputCtx *ctx)
{
    TermAction act = { TERM_ACTION_NONE, 0 };
    if (!ctx) return act;
    act = ctx->pending_action;
    ctx->pending_action = (TermAction){ TERM_ACTION_NONE, 0 };
    return act;
}

bool input_take_layout_dirty(TermInputCtx *ctx)
{
    if (!ctx || !ctx->layout_dirty) return false;
    ctx->layout_dirty = false;
    return true;
}

/* --------------------------------------------------------------------------
 * Safe OSC 8 hyperlink launcher (strict scheme allowlist, fork+execvp only)
 * -------------------------------------------------------------------------- */

static bool uri_is_safe(const char *uri)
{
    if (!uri || uri[0] == '\0') return false;
    bool ok_scheme = (strncmp(uri, "http://", 7) == 0) ||
                     (strncmp(uri, "https://", 8) == 0) ||
                     (strncmp(uri, "file://", 7) == 0) ||
                     (strncmp(uri, "mailto:", 7) == 0);
    if (!ok_scheme) return false;
    for (const unsigned char *p = (const unsigned char *)uri; *p; p++) {
        if (*p < 0x20u || *p == 0x7Fu) return false;
    }
    return true;
}

static void open_uri_safe(const char *uri)
{
    if (!uri_is_safe(uri)) return;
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
            char *const argv[] = { "xdg-open", (char *)uri, NULL };
            execvp("xdg-open", argv);
            _exit(127);
        }
        _exit(0);
    }
}

/* --------------------------------------------------------------------------
 * Chunked non-blocking paste queue
 * -------------------------------------------------------------------------- */

void paste_queue_init(TermPasteQueue *q)
{
    memset(q, 0, sizeof(*q));
}

bool paste_queue_append(TermPasteQueue *q, const uint8_t *data, size_t len)
{
    if (!q || !data || len == 0) return true;
    if (q->offset > 0) {
        size_t rem = q->len - q->offset;
        if (rem > 0) memmove(q->data, q->data + q->offset, rem);
        q->len = rem;
        q->offset = 0;
    }
    if (len > SIZE_MAX - q->len) return false;
    size_t needed = q->len + len;
    if (needed > q->cap) {
        size_t new_cap = q->cap ? q->cap : 4096u;
        while (new_cap < needed) {
            if (new_cap > SIZE_MAX / 2u) { new_cap = needed; break; }
            new_cap *= 2u;
        }
        uint8_t *nb = realloc(q->data, new_cap);
        if (!nb) return false;
        q->data = nb;
        q->cap = new_cap;
    }
    memcpy(q->data + q->len, data, len);
    q->len += len;
    return true;
}

size_t paste_queue_flush(TermPasteQueue *q, TerminalIoThread *io)
{
    if (!q || !io || q->offset >= q->len) return 0;
    size_t rem = q->len - q->offset;
    size_t accepted = io_thread_write_outbound(io, q->data + q->offset, rem, false);
    q->offset += accepted;
    if (q->offset >= q->len) {
        q->len = 0;
        q->offset = 0;
    }
    return accepted;
}

bool paste_queue_pending(const TermPasteQueue *q)
{
    return q && q->offset < q->len;
}

void paste_queue_free(TermPasteQueue *q)
{
    if (!q) return;
    free(q->data);
    memset(q, 0, sizeof(*q));
}

/* --------------------------------------------------------------------------
 * Paste safety sanitization
 * -------------------------------------------------------------------------- */

static bool is_utf8_cont(uint8_t b)
{
    return (b & 0xC0u) == 0x80u;
}

char *input_sanitize_paste(const char *src,
                           size_t len,
                           bool bracketed,
                           size_t *out_len,
                           bool *out_multiline)
{
    static const char kOpen[] = "\x1b[200~";
    static const char kClose[] = "\x1b[201~";
    const size_t open_len = bracketed ? (sizeof(kOpen) - 1u) : 0u;
    const size_t close_len = bracketed ? (sizeof(kClose) - 1u) : 0u;

    if (out_multiline) *out_multiline = false;
    if (out_len) *out_len = 0;
    if (!src) { src = ""; len = 0; }

    char *dst = malloc(open_len + len + close_len + 1u);
    if (!dst) return NULL;

    size_t w = 0;
    if (open_len) { memcpy(dst + w, kOpen, open_len); w += open_len; }

    bool multiline = false;
    size_t i = 0;
    while (i < len) {
        uint8_t b = (uint8_t)src[i];
        if (b == '\r') {
            multiline = true;
            dst[w++] = '\r';
            i += (i + 1 < len && (uint8_t)src[i + 1] == '\n') ? 2 : 1;
            continue;
        }
        if (b == '\n') { multiline = true; dst[w++] = '\r'; i += 1; continue; }
        if (b == '\t') { dst[w++] = '\t'; i += 1; continue; }
        if (b < 0x20u || b == 0x7Fu) { i += 1; continue; }
        if (b < 0x80u) { dst[w++] = (char)b; i += 1; continue; }
        if ((b & 0xE0u) == 0xC0u && i + 1 < len && is_utf8_cont((uint8_t)src[i + 1])) {
            uint32_t cp = ((uint32_t)(b & 0x1Fu) << 6) | (uint32_t)((uint8_t)src[i + 1] & 0x3Fu);
            if (cp >= 0xA0u) { dst[w++] = src[i]; dst[w++] = src[i + 1]; }
            i += 2;
            continue;
        }
        if ((b & 0xF0u) == 0xE0u && i + 2 < len &&
            is_utf8_cont((uint8_t)src[i + 1]) && is_utf8_cont((uint8_t)src[i + 2])) {
            uint32_t cp = ((uint32_t)(b & 0x0Fu) << 12) |
                          ((uint32_t)((uint8_t)src[i + 1] & 0x3Fu) << 6) |
                          (uint32_t)((uint8_t)src[i + 2] & 0x3Fu);
            if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                dst[w++] = src[i]; dst[w++] = src[i + 1]; dst[w++] = src[i + 2];
            }
            i += 3;
            continue;
        }
        if ((b & 0xF8u) == 0xF0u && i + 3 < len &&
            is_utf8_cont((uint8_t)src[i + 1]) && is_utf8_cont((uint8_t)src[i + 2]) &&
            is_utf8_cont((uint8_t)src[i + 3])) {
            uint32_t cp = ((uint32_t)(b & 0x07u) << 18) |
                          ((uint32_t)((uint8_t)src[i + 1] & 0x3Fu) << 12) |
                          ((uint32_t)((uint8_t)src[i + 2] & 0x3Fu) << 6) |
                          (uint32_t)((uint8_t)src[i + 3] & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                dst[w++] = src[i]; dst[w++] = src[i + 1]; dst[w++] = src[i + 2]; dst[w++] = src[i + 3];
            }
            i += 4;
            continue;
        }
        i += 1;
    }

    if (close_len) { memcpy(dst + w, kClose, close_len); w += close_len; }
    dst[w] = '\0';
    if (out_len) *out_len = w;
    if (out_multiline) *out_multiline = multiline;
    return dst;
}

/* --------------------------------------------------------------------------
 * Custom keybind matching helper
 * -------------------------------------------------------------------------- */

static uint8_t sdl_mod_to_kb_mod(SDL_Keymod mod)
{
    uint8_t m = 0;
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    bool lalt = (mod & SDL_KMOD_LALT) != 0 && !ralt;
    if (mod & SDL_KMOD_CTRL)  m |= TERM_MOD_CTRL;
    if (mod & SDL_KMOD_SHIFT) m |= TERM_MOD_SHIFT;
    if (lalt)                 m |= TERM_MOD_ALT;
    if (mod & SDL_KMOD_GUI)   m |= TERM_MOD_SUPER;
    return m;
}

static const char *sdl_key_to_name(SDL_Keycode key, char buf[24])
{
    switch (key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:   return "enter";
    case SDLK_ESCAPE:     return "escape";
    case SDLK_TAB:        return "tab";
    case SDLK_BACKSPACE:  return "backspace";
    case SDLK_SPACE:      return "space";
    case SDLK_DELETE:     return "delete";
    case SDLK_INSERT:     return "insert";
    case SDLK_HOME:       return "home";
    case SDLK_END:        return "end";
    case SDLK_PAGEUP:     return "pageup";
    case SDLK_PAGEDOWN:   return "pagedown";
    case SDLK_UP:         return "up";
    case SDLK_DOWN:       return "down";
    case SDLK_LEFT:       return "left";
    case SDLK_RIGHT:      return "right";
    case SDLK_KP_PLUS:    return "+";
    case SDLK_KP_MINUS:   return "-";
    case SDLK_KP_0:       return "0";
    case SDLK_F1:  return "f1";
    case SDLK_F2:  return "f2";
    case SDLK_F3:  return "f3";
    case SDLK_F4:  return "f4";
    case SDLK_F5:  return "f5";
    case SDLK_F6:  return "f6";
    case SDLK_F7:  return "f7";
    case SDLK_F8:  return "f8";
    case SDLK_F9:  return "f9";
    case SDLK_F10: return "f10";
    case SDLK_F11: return "f11";
    case SDLK_F12: return "f12";
    default: break;
    }

    if (key >= SDLK_A && key <= SDLK_Z) {
        buf[0] = (char)('a' + (key - SDLK_A));
        buf[1] = '\0';
        return buf;
    }
    if (key >= 0x21u && key <= 0x7Eu) {
        char c = (char)key;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        buf[0] = c;
        buf[1] = '\0';
        return buf;
    }
    return NULL;
}

static TermAction kb_action_to_term_action(TermInputCtx *ctx, TermKeybindAction kb)
{
    switch (kb) {
    case TERM_KB_NEW_TAB:          return (TermAction){ TERM_ACTION_NEW_TAB, 0 };
    case TERM_KB_CLOSE_PANE:       return (TermAction){ TERM_ACTION_CLOSE_PANE, 0 };
    case TERM_KB_SPLIT_RIGHT:      return (TermAction){ TERM_ACTION_SPLIT_VERT, 0 };
    case TERM_KB_SPLIT_DOWN:       return (TermAction){ TERM_ACTION_SPLIT_HORIZ, 0 };
    case TERM_KB_NEXT_TAB:         return (TermAction){ TERM_ACTION_NEXT_TAB, 0 };
    case TERM_KB_PREV_TAB:         return (TermAction){ TERM_ACTION_PREV_TAB, 0 };
    case TERM_KB_FOCUS_LEFT:       return (TermAction){ TERM_ACTION_FOCUS_LEFT, 0 };
    case TERM_KB_FOCUS_RIGHT:      return (TermAction){ TERM_ACTION_FOCUS_RIGHT, 0 };
    case TERM_KB_FOCUS_UP:         return (TermAction){ TERM_ACTION_FOCUS_UP, 0 };
    case TERM_KB_FOCUS_DOWN:       return (TermAction){ TERM_ACTION_FOCUS_DOWN, 0 };
    case TERM_KB_COPY:             return (TermAction){ TERM_ACTION_COPY, 0 };
    case TERM_KB_PASTE:            input_paste_clipboard(ctx); return (TermAction){ TERM_ACTION_NONE, 0 };
    case TERM_KB_SEARCH:           return (TermAction){ TERM_ACTION_SEARCH_TOGGLE, 0 };
    case TERM_KB_PROMPT_PREV:      return (TermAction){ TERM_ACTION_PROMPT_PREV, 0 };
    case TERM_KB_PROMPT_NEXT:      return (TermAction){ TERM_ACTION_PROMPT_NEXT, 0 };
    case TERM_KB_ZOOM_IN:          return (TermAction){ TERM_ACTION_ZOOM_IN, 0 };
    case TERM_KB_ZOOM_OUT:         return (TermAction){ TERM_ACTION_ZOOM_OUT, 0 };
    case TERM_KB_ZOOM_RESET:       return (TermAction){ TERM_ACTION_ZOOM_RESET, 0 };
    case TERM_KB_RELOAD_CONFIG:    return (TermAction){ TERM_ACTION_RELOAD_CONFIG, 0 };
    case TERM_KB_TOGGLE_INSPECTOR: return (TermAction){ TERM_ACTION_TOGGLE_INSPECTOR, 0 };
    case TERM_KB_CYCLE_THEME:      return (TermAction){ TERM_ACTION_CYCLE_THEME, 0 };
    case TERM_KB_CLEAR_SCROLLBACK: return (TermAction){ TERM_ACTION_CLEAR_SCROLLBACK, 0 };
    case TERM_KB_RESET_TERMINAL:   return (TermAction){ TERM_ACTION_RESET_TERMINAL, 0 };
    case TERM_KB_ZOOM_PANE:        return (TermAction){ TERM_ACTION_ZOOM_PANE, 0 };
    case TERM_KB_NEW_WINDOW:       return (TermAction){ TERM_ACTION_NEW_WINDOW, 0 };
    case TERM_KB_NOOP:
    case TERM_KB_NONE:
    default:                       return (TermAction){ TERM_ACTION_NONE, 0 };
    }
}

/* --------------------------------------------------------------------------
 * Sending helpers & mouse protocol encoding
 * -------------------------------------------------------------------------- */

static void send_bytes_to_pane(TermPane *pane, bool *needs_redraw, const uint8_t *data, size_t len, bool snap_sb)
{
    if (!pane || !pane->io || !data || len == 0) return;
    if (snap_sb && (pane->scrollback_offset != 0 ||
                    pane->scroll_sub_y > 0.0f ||
                    pane->smooth_scroll.px_cur > 0.0f ||
                    pane->smooth_scroll.px_target > 0.0f)) {
        pane->scrollback_offset = 0;
        pane->scroll_sub_y = 0.0f;
        motion_scroll_reset(&pane->smooth_scroll);
        pane->dirty = true;
        if (needs_redraw) *needs_redraw = true;
    }
    if (paste_queue_pending(&pane->paste)) {
        (void)paste_queue_append(&pane->paste, data, len);
        (void)paste_queue_flush(&pane->paste, pane->io);
        return;
    }
    size_t sent = io_thread_write_outbound(pane->io, data, len, false);
    if (sent < len) {
        (void)paste_queue_append(&pane->paste, data + sent, len - sent);
    }
}

static void send_key_seq(TermInputCtx *ctx, const char *seq, bool alt_prefix)
{
    if (!ctx || !ctx->pane) return;
    size_t slen = strlen(seq);
    if (!alt_prefix) {
        send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)seq, slen, true);
        return;
    }
    uint8_t buf[32];
    if (slen + 1 > sizeof(buf)) return;
    buf[0] = 0x1Bu;
    memcpy(buf + 1, seq, slen);
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw, buf, slen + 1, true);
}

static bool send_kitty_csi_u(TermInputCtx *ctx, uint32_t codepoint, int mod_param)
{
    char buf[48];
    int n = (mod_param > 1)
                ? snprintf(buf, sizeof(buf), "\x1b[%u;%du", codepoint, mod_param)
                : snprintf(buf, sizeof(buf), "\x1b[%uu", codepoint);
    if (n <= 0) return false;
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)buf, (size_t)n, true);
    return true;
}

static bool try_send_kitty_key(TermInputCtx *ctx,
                               SDL_Keycode key,
                               bool shift,
                               bool lalt,
                               bool ctrl,
                               uint32_t kflags)
{
    if (kflags == 0) return false;
    int m = 1 + (shift ? 1 : 0) + (lalt ? 2 : 0) + (ctrl ? 4 : 0);
    bool report_all = (kflags & 8u) != 0;

    switch (key) {
    case SDLK_ESCAPE:
        return send_kitty_csi_u(ctx, 27u, m);
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (m > 1 || report_all) return send_kitty_csi_u(ctx, 13u, m);
        return false;
    case SDLK_TAB:
        if (m > 1 || report_all) return send_kitty_csi_u(ctx, 9u, m);
        return false;
    case SDLK_BACKSPACE:
        if (m > 1 || report_all) return send_kitty_csi_u(ctx, 127u, m);
        return false;
    default:
        break;
    }

    if (m > 1) {
        char buf[32];
        int n = 0;
        switch (key) {
        case SDLK_UP:       n = snprintf(buf, sizeof(buf), "\x1b[1;%dA", m); break;
        case SDLK_DOWN:     n = snprintf(buf, sizeof(buf), "\x1b[1;%dB", m); break;
        case SDLK_RIGHT:    n = snprintf(buf, sizeof(buf), "\x1b[1;%dC", m); break;
        case SDLK_LEFT:     n = snprintf(buf, sizeof(buf), "\x1b[1;%dD", m); break;
        case SDLK_HOME:     n = snprintf(buf, sizeof(buf), "\x1b[1;%dH", m); break;
        case SDLK_END:      n = snprintf(buf, sizeof(buf), "\x1b[1;%dF", m); break;
        case SDLK_INSERT:   n = snprintf(buf, sizeof(buf), "\x1b[2;%d~", m); break;
        case SDLK_DELETE:   n = snprintf(buf, sizeof(buf), "\x1b[3;%d~", m); break;
        case SDLK_PAGEUP:   n = snprintf(buf, sizeof(buf), "\x1b[5;%d~", m); break;
        case SDLK_PAGEDOWN: n = snprintf(buf, sizeof(buf), "\x1b[6;%d~", m); break;
        default: break;
        }
        if (n > 0) {
            send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)buf, (size_t)n, true);
            return true;
        }
    }

    if (key >= 0x20u && key <= 0x7Eu) {
        if (ctrl || lalt || report_all) {
            return send_kitty_csi_u(ctx, (uint32_t)key, m);
        }
    }
    return false;
}

static int sdl_btn_to_term(Uint8 button)
{
    switch (button) {
    case SDL_BUTTON_LEFT:   return 0;
    case SDL_BUTTON_MIDDLE: return 1;
    case SDL_BUTTON_RIGHT:  return 2;
    default:                return -1;
    }
}

static void send_mouse_report(TermPane *pane,
                              bool *needs_redraw,
                              int btn,
                              bool release,
                              bool motion,
                              int row,
                              int col,
                              SDL_Keymod mod)
{
    if (!pane || !pane->term || !pane->io) return;
    TermMouseMode mode = terminal_mouse_mode(pane->term);
    if (mode == TERM_MOUSE_NONE) return;
    int pb = btn;
    if (motion) pb |= 32;
    if (mod & SDL_KMOD_CTRL) pb |= 16;
    if (mod & SDL_KMOD_LALT) pb |= 8;

    int px = col + 1;
    int py = row + 1;
    if (px < 1) px = 1;
    if (py < 1) py = 1;

    if (terminal_mouse_sgr(pane->term)) {
        char seq[64];
        int n = snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%d%c", pb, px, py, release ? 'm' : 'M');
        if (n > 0) send_bytes_to_pane(pane, needs_redraw, (const uint8_t *)seq, (size_t)n, false);
    } else {
        if (px > 223) px = 223;
        if (py > 223) py = 223;
        int cb = release ? 3 : pb;
        uint8_t seq[6] = { 0x1Bu, '[', 'M', (uint8_t)(32 + cb), (uint8_t)(32 + px), (uint8_t)(32 + py) };
        send_bytes_to_pane(pane, needs_redraw, seq, sizeof(seq), false);
    }
}

static bool confirm_multiline_paste(TermWindow *win, size_t byte_len)
{
    char msg[256];
    snprintf(msg, sizeof(msg),
             "Paste %zu bytes containing multiple lines into the shell?\n"
             "Bracketed paste mode is off, so lines will execute immediately.",
             byte_len);

    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel" },
        { 0, 1, "Paste" },
    };
    const SDL_MessageBoxData data = {
        .flags = SDL_MESSAGEBOX_WARNING,
        .window = win ? win->window : NULL,
        .title = "Confirm Multi-Line Paste",
        .message = msg,
        .numbuttons = 2,
        .buttons = buttons,
        .colorScheme = NULL,
    };

    int button_id = 0;
    if (!SDL_ShowMessageBox(&data, &button_id)) return false;
    return button_id == 1;
}

static int pane_vis_to_log_col(TermInputCtx *ctx, TermPane *pane, int row, int vis_col)
{
    if (!ctx || !pane || !pane->term || !ctx->cfg || !ctx->cfg->bidi_enabled) {
        return vis_col;
    }
    const TerminalScreen *scr = terminal_screen(pane->term);
    const TerminalLine *line = terminal_get_line(pane->term, pane->scrollback_offset, row);
    if (!scr || !line || !line->cells) return vis_col;
    if (bidi_analyze_line_ex(line->cells, scr->columns, true, ctx->cfg->ligatures, &ctx->bidi_scratch) &&
        ctx->bidi_scratch.has_bidi) {
        return bidi_visual_to_logical(&ctx->bidi_scratch, vis_col);
    }
    return vis_col;
}

static void pane_mouse_cell(const TermInputCtx *ctx,
                            const TermPane *pane,
                            float log_x,
                            float log_y,
                            int *out_row,
                            int *out_col)
{
    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, log_x, log_y, &px_x, &px_y);
    float scale = (ctx->win && ctx->win->display_scale > 0.0f) ? ctx->win->display_scale : 1.0f;
    int pad_x = (int)lroundf((float)(ctx->cfg ? ctx->cfg->padding_x : TERM_CFG_DEFAULT_PADDING_X) * scale);
    int pad_y = (int)lroundf((float)(ctx->cfg ? ctx->cfg->padding_y : TERM_CFG_DEFAULT_PADDING_Y) * scale);
    const TerminalScreen *scr = terminal_screen(pane->term);
    int cols = scr ? scr->columns : pane->cols;
    int rows = scr ? scr->rows : pane->rows;
    window_pixel_to_cell_in_rect(pane->px_rect, ctx->font, pad_x, pad_y,
                                 cols, rows, px_x, px_y, out_row, out_col);
}

void input_copy_selection(TermInputCtx *ctx)
{
    if (!ctx || !ctx->pane || !ctx->pane->term || !ctx->pane->sel.has_selection) return;
    char *text = ctx->pane->sel.rectangular
                     ? terminal_extract_rect(ctx->pane->term,
                                             ctx->pane->sel.anchor_abs_row,
                                             ctx->pane->sel.anchor_col,
                                             ctx->pane->sel.end_abs_row,
                                             ctx->pane->sel.end_col)
                     : terminal_extract_text(ctx->pane->term,
                                             ctx->pane->sel.anchor_abs_row,
                                             ctx->pane->sel.anchor_col,
                                             ctx->pane->sel.end_abs_row,
                                             ctx->pane->sel.end_col);
    if (text) {
        (void)SDL_SetClipboardText(text);
        free(text);
    }
}

void input_paste_clipboard(TermInputCtx *ctx)
{
    if (!ctx || !ctx->pane || !ctx->pane->term || !ctx->pane->io) return;
    char *clip = SDL_GetClipboardText();
    if (!clip) return;
    size_t clip_len = strlen(clip);
    if (clip_len == 0) { SDL_free(clip); return; }

    bool bracketed = terminal_bracketed_paste(ctx->pane->term);
    size_t clean_len = 0;
    bool multiline = false;
    char *clean = input_sanitize_paste(clip, clip_len, bracketed, &clean_len, &multiline);
    SDL_free(clip);
    if (!clean || clean_len == 0) { free(clean); return; }

    bool should_confirm = ctx->cfg ? ctx->cfg->confirm_multiline_paste : true;
    if (should_confirm && !bracketed && multiline) {
        if (!confirm_multiline_paste(ctx->win, clean_len)) {
            free(clean);
            return;
        }
    }
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)clean, clean_len, true);
    free(clean);
}

void input_handle_focus(TermInputCtx *ctx, bool gained)
{
    if (!ctx || !ctx->pane || !ctx->pane->term || !ctx->pane->io) return;
    if (!terminal_focus_events(ctx->pane->term)) return;
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw,
                       (const uint8_t *)(gained ? "\x1b[I" : "\x1b[O"), 3, false);
}

/* --------------------------------------------------------------------------
 * Context menu helpers
 * -------------------------------------------------------------------------- */

static void open_context_menu(TermInputCtx *ctx, uint64_t target_pane_id, int px_x, int px_y)
{
    if (!ctx || !ctx->win) return;
    float scale = ctx->win->display_scale > 0.0f ? ctx->win->display_scale : 1.0f;

    TermContextMenu *m = &ctx->ctx_menu;
    m->open = true;
    m->target_pane_id = target_pane_id;
    m->hover_idx = -1;
    m->width_px = (int)lroundf(236.0f * scale);
    m->item_h_px = (int)lroundf(26.0f * scale);
    m->pad_y_px = (int)lroundf(6.0f * scale);
    m->sep_h_px = (int)lroundf(9.0f * scale);
    m->height_px = m->pad_y_px * 2 + m->item_h_px * TERM_CTX_MENU_COUNT + m->sep_h_px * 3;

    int margin = (int)lroundf(4.0f * scale);
    int x = px_x;
    int y = px_y;
    if (x + m->width_px + margin > ctx->win->px_w) {
        x = ctx->win->px_w - m->width_px - margin;
    }
    if (y + m->height_px + margin > ctx->win->px_h) {
        y = ctx->win->px_h - m->height_px - margin;
    }
    if (x < margin) x = margin;
    if (y < margin) y = margin;
    m->x_px = x;
    m->y_px = y;

    window_set_cursor_kind(ctx->win, TERM_CURSOR_KIND_DEFAULT);
    if (ctx->needs_redraw) *ctx->needs_redraw = true;
}

static TermAction menu_index_to_action(int idx)
{
    switch (idx) {
    case 0:  return (TermAction){ TERM_ACTION_COPY, 0 };
    case 1:  return (TermAction){ TERM_ACTION_PASTE, 0 };
    case 2:  return (TermAction){ TERM_ACTION_SPLIT_VERT, 0 };
    case 3:  return (TermAction){ TERM_ACTION_SPLIT_HORIZ, 0 };
    case 4:  return (TermAction){ TERM_ACTION_ZOOM_PANE, 0 };
    case 5:  return (TermAction){ TERM_ACTION_NEW_TAB, 0 };
    case 6:  return (TermAction){ TERM_ACTION_SEARCH_TOGGLE, 0 };
    case 7:  return (TermAction){ TERM_ACTION_CYCLE_THEME, 0 };
    case 8:  return (TermAction){ TERM_ACTION_CLEAR_SCROLLBACK, 0 };
    case 9:  return (TermAction){ TERM_ACTION_TOGGLE_INSPECTOR, 0 };
    case 10: return (TermAction){ TERM_ACTION_CLOSE_PANE, 0 };
    default: return (TermAction){ TERM_ACTION_NONE, 0 };
    }
}

/* --------------------------------------------------------------------------
 * Keyboard & text input
 * -------------------------------------------------------------------------- */

TermAction input_handle_key_down(TermInputCtx *ctx, const SDL_KeyboardEvent *ev)
{
    TermAction none = { TERM_ACTION_NONE, 0 };
    if (!ctx || !ev) return none;

    SDL_Keycode key = ev->key;
    SDL_Keymod mod = ev->mod;
    bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    bool lalt = (mod & SDL_KMOD_LALT) != 0 && !ralt;
    bool gui = (mod & SDL_KMOD_GUI) != 0;

    /* Check user custom keybindings FIRST (can remap or unbind via noop) */
    if (ctx->cfg && ctx->cfg->keybind_count > 0) {
        char kbuf[24];
        const char *kname = sdl_key_to_name(key, kbuf);
        if (kname) {
            bool matched = false;
            uint8_t mods = sdl_mod_to_kb_mod(mod);
            TermKeybindAction kb = config_match_keybind(ctx->cfg, mods, kname, &matched);
            if (matched) {
                return kb_action_to_term_action(ctx, kb);
            }
        }
    }

    if (gui) return none;

    /* Built-in Ctrl+Shift shortcuts */
    if (ctrl && shift && !lalt && !ralt) {
        switch (key) {
        case SDLK_C:      return (TermAction){ TERM_ACTION_COPY, 0 };
        case SDLK_V:      input_paste_clipboard(ctx); return none;
        case SDLK_T:        return (TermAction){ TERM_ACTION_NEW_TAB, 0 };
        case SDLK_N:        return (TermAction){ TERM_ACTION_NEW_WINDOW, 0 };
        case SDLK_D:        return (TermAction){ TERM_ACTION_SPLIT_VERT, 0 };
        case SDLK_E:        return (TermAction){ TERM_ACTION_SPLIT_HORIZ, 0 };
        case SDLK_W:        return (TermAction){ TERM_ACTION_CLOSE_PANE, 0 };
        case SDLK_RETURN:
        case SDLK_KP_ENTER: return (TermAction){ TERM_ACTION_ZOOM_PANE, 0 };
        case SDLK_R:      return (TermAction){ TERM_ACTION_RELOAD_CONFIG, 0 };
        case SDLK_F:      return (TermAction){ TERM_ACTION_SEARCH_TOGGLE, 0 };
        case SDLK_I:      return (TermAction){ TERM_ACTION_TOGGLE_INSPECTOR, 0 };
        case SDLK_UP:     return (TermAction){ TERM_ACTION_PROMPT_PREV, 0 };
        case SDLK_DOWN:   return (TermAction){ TERM_ACTION_PROMPT_NEXT, 0 };
        case SDLK_TAB:    return (TermAction){ TERM_ACTION_PREV_TAB, 0 };
        case SDLK_PLUS:
        case SDLK_EQUALS: return (TermAction){ TERM_ACTION_ZOOM_IN, 0 };
        default: break;
        }
    }

    /* Built-in Ctrl+Alt+T theme cycling */
    if (ctrl && lalt && !shift && !ralt && key == SDLK_T) {
        return (TermAction){ TERM_ACTION_CYCLE_THEME, 0 };
    }

    if (ctrl && !lalt && !ralt && key == SDLK_TAB) {
        return (TermAction){ shift ? TERM_ACTION_PREV_TAB : TERM_ACTION_NEXT_TAB, 0 };
    }

    if (ctrl && !lalt && !ralt) {
        if (key == SDLK_EQUALS || key == SDLK_PLUS || key == SDLK_KP_PLUS)
            return (TermAction){ TERM_ACTION_ZOOM_IN, 0 };
        if (key == SDLK_MINUS || key == SDLK_KP_MINUS)
            return (TermAction){ TERM_ACTION_ZOOM_OUT, 0 };
        if (key == SDLK_0 || key == SDLK_KP_0)
            return (TermAction){ TERM_ACTION_ZOOM_RESET, 0 };
    }

    if (lalt && !ctrl && !shift && !ralt) {
        if (key >= SDLK_1 && key <= SDLK_9)
            return (TermAction){ TERM_ACTION_TAB_INDEX, (int)(key - SDLK_1) };
        switch (key) {
        case SDLK_LEFT:  return (TermAction){ TERM_ACTION_FOCUS_LEFT, 0 };
        case SDLK_RIGHT: return (TermAction){ TERM_ACTION_FOCUS_RIGHT, 0 };
        case SDLK_UP:    return (TermAction){ TERM_ACTION_FOCUS_UP, 0 };
        case SDLK_DOWN:  return (TermAction){ TERM_ACTION_FOCUS_DOWN, 0 };
        default: break;
        }
    }

    if (!ctx->pane || !ctx->pane->term) return none;

    if (shift && !ctrl && !lalt && !ralt) {
        const TerminalScreen *scr = terminal_screen(ctx->pane->term);
        int page = scr && scr->rows > 1 ? scr->rows - 1 : 10;
        int max_sb = terminal_scrollback_count(ctx->pane->term);
        if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
            float dir = (key == SDLK_PAGEUP) ? 1.0f : -1.0f;
            if (ctx->cfg && ctx->cfg->smooth_scroll && ctx->font && ctx->font->cell_h > 0) {
                float cell_h = (float)ctx->font->cell_h;
                float max_px = (float)max_sb * cell_h;
                float base_px = ctx->pane->smooth_scroll.active
                                    ? ctx->pane->smooth_scroll.px_target
                                    : (float)ctx->pane->scrollback_offset * cell_h;
                motion_scroll_set_target(&ctx->pane->smooth_scroll,
                                         base_px + dir * (float)page * cell_h,
                                         max_px, false, SDL_GetTicks());
                motion_cursor_reset(&ctx->pane->smooth_cursor);
            } else {
                ctx->pane->scrollback_offset += (key == SDLK_PAGEUP) ? page : -page;
                if (ctx->pane->scrollback_offset > max_sb) ctx->pane->scrollback_offset = max_sb;
                if (ctx->pane->scrollback_offset < 0) ctx->pane->scrollback_offset = 0;
                ctx->pane->scroll_sub_y = 0.0f;
                motion_scroll_reset(&ctx->pane->smooth_scroll);
            }
            ctx->pane->dirty = true;
            if (ctx->needs_redraw) *ctx->needs_redraw = true;
            return none;
        }
    }

    uint32_t kflags = terminal_kitty_kbd_flags(ctx->pane->term);
    if (kflags != 0 && try_send_kitty_key(ctx, key, shift, lalt, ctrl, kflags)) {
        return none;
    }

    bool decckm = terminal_app_cursor_keys(ctx->pane->term);

    switch (key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER: send_key_seq(ctx, "\r", lalt); return none;
    case SDLK_BACKSPACE: send_key_seq(ctx, "\x7f", lalt); return none;
    case SDLK_TAB:
        send_key_seq(ctx, (shift && !lalt) ? "\x1b[Z" : "\t", (shift && !lalt) ? false : lalt);
        return none;
    case SDLK_ESCAPE:   send_key_seq(ctx, "\x1b", false); return none;
    case SDLK_DELETE:   send_key_seq(ctx, "\x1b[3~", lalt); return none;
    case SDLK_INSERT:   send_key_seq(ctx, "\x1b[2~", lalt); return none;
    case SDLK_PAGEUP:   send_key_seq(ctx, "\x1b[5~", lalt); return none;
    case SDLK_PAGEDOWN: send_key_seq(ctx, "\x1b[6~", lalt); return none;
    case SDLK_UP:       send_key_seq(ctx, decckm ? "\x1bOA" : "\x1b[A", lalt); return none;
    case SDLK_DOWN:     send_key_seq(ctx, decckm ? "\x1bOB" : "\x1b[B", lalt); return none;
    case SDLK_RIGHT:    send_key_seq(ctx, decckm ? "\x1bOC" : "\x1b[C", lalt); return none;
    case SDLK_LEFT:     send_key_seq(ctx, decckm ? "\x1bOD" : "\x1b[D", lalt); return none;
    case SDLK_HOME:     send_key_seq(ctx, decckm ? "\x1bOH" : "\x1b[H", lalt); return none;
    case SDLK_END:      send_key_seq(ctx, decckm ? "\x1bOF" : "\x1b[F", lalt); return none;
    case SDLK_F1:  send_key_seq(ctx, "\x1bOP", false); return none;
    case SDLK_F2:  send_key_seq(ctx, "\x1bOQ", false); return none;
    case SDLK_F3:  send_key_seq(ctx, "\x1bOR", false); return none;
    case SDLK_F4:  send_key_seq(ctx, "\x1bOS", false); return none;
    case SDLK_F5:  send_key_seq(ctx, "\x1b[15~", false); return none;
    case SDLK_F6:  send_key_seq(ctx, "\x1b[17~", false); return none;
    case SDLK_F7:  send_key_seq(ctx, "\x1b[18~", false); return none;
    case SDLK_F8:  send_key_seq(ctx, "\x1b[19~", false); return none;
    case SDLK_F9:  send_key_seq(ctx, "\x1b[20~", false); return none;
    case SDLK_F10: send_key_seq(ctx, "\x1b[21~", false); return none;
    case SDLK_F11: send_key_seq(ctx, "\x1b[23~", false); return none;
    case SDLK_F12: send_key_seq(ctx, "\x1b[24~", false); return none;
    default: break;
    }

    if (ctrl && !ralt) {
        uint8_t byte = 0;
        bool matched = false;
        if (key >= SDLK_A && key <= SDLK_Z) { byte = (uint8_t)(key - SDLK_A + 1); matched = true; }
        else if (key == SDLK_SPACE || key == SDLK_2) { byte = 0x00u; matched = true; }
        else if (key == SDLK_LEFTBRACKET) { byte = 0x1Bu; matched = true; }
        else if (key == SDLK_BACKSLASH) { byte = 0x1Cu; matched = true; }
        else if (key == SDLK_RIGHTBRACKET) { byte = 0x1Du; matched = true; }
        else if (key == SDLK_6 || key == SDLK_CARET) { byte = 0x1Eu; matched = true; }
        else if (key == SDLK_MINUS || key == SDLK_UNDERSCORE || key == SDLK_SLASH) { byte = 0x1Fu; matched = true; }

        if (matched) {
            if (lalt) {
                uint8_t seq[2] = { 0x1Bu, byte };
                send_bytes_to_pane(ctx->pane, ctx->needs_redraw, seq, 2, true);
            } else {
                send_bytes_to_pane(ctx->pane, ctx->needs_redraw, &byte, 1, true);
            }
        }
        return none;
    }

    if (lalt && key >= 0x20u && key <= 0x7Eu) {
        uint8_t ch = (uint8_t)key;
        if (shift && ch >= 'a' && ch <= 'z') ch = (uint8_t)(ch - 'a' + 'A');
        uint8_t seq[2] = { 0x1Bu, ch };
        send_bytes_to_pane(ctx->pane, ctx->needs_redraw, seq, 2, true);
    }
    return none;
}

void input_handle_text_input(TermInputCtx *ctx, const SDL_TextInputEvent *ev)
{
    if (!ctx || !ctx->pane || !ctx->pane->term || !ev || !ev->text || ev->text[0] == '\0') return;
    SDL_Keymod mod = SDL_GetModState();
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    if (!ralt && (mod & (SDL_KMOD_CTRL | SDL_KMOD_LALT | SDL_KMOD_GUI)) != 0) return;

    uint32_t kflags = terminal_kitty_kbd_flags(ctx->pane->term);
    if ((kflags & 8u) != 0 && ev->text[1] == '\0' && (uint8_t)ev->text[0] < 0x80u) {
        return;
    }
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw,
                       (const uint8_t *)ev->text, strlen(ev->text), true);
}

/* --------------------------------------------------------------------------
 * Mouse: context menu, tab bar, split dividers, hyperlinks, mouse reporting
 * -------------------------------------------------------------------------- */

static void clear_hover_link(TermInputCtx *ctx)
{
    if (ctx->hover_pane_id != 0 || ctx->hover_hyperlink_id != 0 ||
        ctx->hover_url_abs_row != -1) {
        ctx->hover_pane_id = 0;
        ctx->hover_hyperlink_id = 0;
        ctx->hover_url_abs_row = -1;
        ctx->hover_url_start_col = -1;
        ctx->hover_url_end_col = -1;
        ctx->hover_url_uri[0] = '\0';
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
    }
}

static const TerminalLine *pane_line_at_abs(const Terminal *term, int sb_count, int abs_row)
{
    if (abs_row >= sb_count) {
        return terminal_get_line(term, 0, abs_row - sb_count);
    }
    return terminal_get_line(term, sb_count - abs_row, 0);
}

static void update_hover_state(TermInputCtx *ctx, float log_x, float log_y)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font) return;
    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, log_x, log_y, &px_x, &px_y);
    int ix = (int)px_x;
    int iy = (int)px_y;

    float scale = ctx->win->display_scale > 0.0f ? ctx->win->display_scale : 1.0f;
    int tab_bar_h = workspace_tab_bar_height(ctx->ws, ctx->cfg, scale);

    /* Tab bar / integrated headerbar hover state (traffic lights, tabs, +, x) */
    int new_hover_close = -1;
    int new_hover_tab = -1;
    bool new_hover_plus = false;
    bool new_hover_tl_group = false;
    int new_hover_tl_idx = TERM_TL_NONE;
    if (tab_bar_h > 0 && iy >= 0 && iy < tab_bar_h) {
        TermTabBarLayout lay;
        workspace_tab_bar_layout_ex(ctx->ws, ctx->cfg, ctx->win->px_w, tab_bar_h, scale, &lay);
        if (lay.integrated && pt_in_rect(lay.tl_group_rect, ix, iy)) {
            new_hover_tl_group = true;
            for (int i = 0; i < 3; i++) {
                if (pt_in_rect(lay.tl_rects[i], ix, iy)) {
                    new_hover_tl_idx = i;
                    break;
                }
            }
        } else if (pt_in_rect(lay.plus_rect, ix, iy)) {
            new_hover_plus = true;
        } else {
            for (int i = 0; i < lay.tab_count; i++) {
                if (pt_in_rect(lay.tab_rects[i], ix, iy)) {
                    new_hover_tab = i;
                    if (pt_in_rect(lay.close_rects[i], ix, iy)) {
                        new_hover_close = i;
                    }
                    break;
                }
            }
        }
        if (new_hover_close != ctx->hover_tab_close_idx ||
            new_hover_tab != ctx->hover_tab_idx ||
            new_hover_plus != ctx->hover_tab_plus ||
            new_hover_tl_group != ctx->hover_tl_group ||
            new_hover_tl_idx != ctx->hover_tl_idx) {
            ctx->hover_tab_close_idx = new_hover_close;
            ctx->hover_tab_idx = new_hover_tab;
            ctx->hover_tab_plus = new_hover_plus;
            ctx->hover_tl_group = new_hover_tl_group;
            ctx->hover_tl_idx = new_hover_tl_idx;
            if (ctx->needs_redraw) *ctx->needs_redraw = true;
        }
        clear_hover_link(ctx);
        window_set_cursor_kind(ctx->win,
                               (new_hover_plus || new_hover_close >= 0)
                                   ? TERM_CURSOR_KIND_POINTER
                                   : TERM_CURSOR_KIND_DEFAULT);
        return;
    }

    if (ctx->hover_tab_close_idx != -1 || ctx->hover_tab_idx != -1 ||
        ctx->hover_tab_plus || ctx->hover_tl_group || ctx->hover_tl_idx != TERM_TL_NONE) {
        ctx->hover_tab_close_idx = -1;
        ctx->hover_tab_idx = -1;
        ctx->hover_tab_plus = false;
        ctx->hover_tl_group = false;
        ctx->hover_tl_idx = TERM_TL_NONE;
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
    }

    /* Split divider hover cursor (EW / NS resize) */
    TermLayoutNode *div_node = NULL;
    bool is_vert = false;
    if (layout_hit_divider(workspace_active_tab(ctx->ws), ix, iy, &div_node, &is_vert)) {
        clear_hover_link(ctx);
        window_set_cursor_kind(ctx->win,
                               is_vert ? TERM_CURSOR_KIND_EW_RESIZE : TERM_CURSOR_KIND_NS_RESIZE);
        return;
    }

    /* OSC 8 hyperlink & plain-text URL hover */
    TermPane *pane = workspace_pane_at_pixel(ctx->ws, ix, iy);
    uint64_t new_pane_id = 0;
    uint16_t new_hl = 0;
    int new_url_abs_row = -1;
    int new_url_start = -1;
    int new_url_end = -1;
    char new_url_uri[TERM_MAX_URI_BYTES + 1];
    new_url_uri[0] = '\0';

    if (pane && pane->term) {
        int row = 0, vis_col = 0;
        pane_mouse_cell(ctx, pane, log_x, log_y, &row, &vis_col);
        int log_col = pane_vis_to_log_col(ctx, pane, row, vis_col);
        const TerminalLine *line = terminal_get_line(pane->term, pane->scrollback_offset, row);
        const TerminalScreen *scr = terminal_screen(pane->term);
        if (line && line->cells && scr && log_col >= 0 && log_col < scr->columns) {
            uint16_t hl = line->cells[log_col].hyperlink_id;
            if (hl != 0 && terminal_hyperlink_uri(pane->term, hl) != NULL) {
                new_pane_id = pane->id;
                new_hl = hl;
            } else if (ctx->cfg && ctx->cfg->detect_urls) {
                int us = 0, ue = 0;
                if (url_find_at_col(line->cells, scr->columns, log_col,
                                    &us, &ue, new_url_uri, sizeof(new_url_uri))) {
                    int sb_count = terminal_scrollback_count(pane->term);
                    new_pane_id = pane->id;
                    new_url_abs_row = (sb_count - pane->scrollback_offset) + row;
                    new_url_start = us;
                    new_url_end = ue;
                }
            }
        }
    }

    if (new_pane_id != ctx->hover_pane_id || new_hl != ctx->hover_hyperlink_id ||
        new_url_abs_row != ctx->hover_url_abs_row ||
        new_url_start != ctx->hover_url_start_col ||
        new_url_end != ctx->hover_url_end_col) {
        ctx->hover_pane_id = new_pane_id;
        ctx->hover_hyperlink_id = new_hl;
        ctx->hover_url_abs_row = new_url_abs_row;
        ctx->hover_url_start_col = new_url_start;
        ctx->hover_url_end_col = new_url_end;
        snprintf(ctx->hover_url_uri, sizeof(ctx->hover_url_uri), "%s", new_url_uri);
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
    }
    bool is_link = (new_hl != 0 || new_url_abs_row >= 0);
    window_set_cursor_kind(ctx->win, is_link ? TERM_CURSOR_KIND_POINTER : TERM_CURSOR_KIND_DEFAULT);
}

bool input_handle_mouse_button_down(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font || !ev) return false;

    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, ev->x, ev->y, &px_x, &px_y);
    int ix = (int)px_x;
    int iy = (int)px_y;

    /* 1. Active context menu intercepts all clicks */
    if (ctx->ctx_menu.open) {
        int hit_item = context_menu_hit_test(&ctx->ctx_menu, ix, iy);
        uint64_t target_id = ctx->ctx_menu.target_pane_id;
        input_dismiss_context_menu(ctx);
        if (ev->button == SDL_BUTTON_LEFT && hit_item >= 0) {
            TermPane *target = workspace_find_pane_by_id(ctx->ws, target_id);
            if (target && target != ctx->pane) {
                workspace_focus_pane(ctx->ws, target);
                ctx->pane = target;
            }
            ctx->pending_action = menu_index_to_action(hit_item);
            return target != NULL;
        }
        return false;
    }

    float scale = ctx->win->display_scale > 0.0f ? ctx->win->display_scale : 1.0f;

    /* 2. Tab bar / integrated headerbar interactions (traffic lights, '+', 'x', drag) */
    int tab_bar_h = workspace_tab_bar_height(ctx->ws, ctx->cfg, scale);
    if (tab_bar_h > 0 && iy >= 0 && iy < tab_bar_h) {
        TermTabBarLayout lay;
        workspace_tab_bar_layout_ex(ctx->ws, ctx->cfg, ctx->win->px_w, tab_bar_h, scale, &lay);

        if (lay.integrated && ev->button == SDL_BUTTON_LEFT) {
            if (pt_in_rect(lay.tl_rects[TERM_TL_CLOSE], ix, iy)) {
                ctx->pending_action = (TermAction){ TERM_ACTION_WIN_CLOSE, 0 };
                return false;
            }
            if (pt_in_rect(lay.tl_rects[TERM_TL_MINIMIZE], ix, iy)) {
                ctx->pending_action = (TermAction){ TERM_ACTION_WIN_MINIMIZE, 0 };
                return false;
            }
            if (pt_in_rect(lay.tl_rects[TERM_TL_MAXIMIZE], ix, iy)) {
                ctx->pending_action = (TermAction){ TERM_ACTION_WIN_TOGGLE_MAXIMIZE, 0 };
                return false;
            }
        }

        if (ev->button == SDL_BUTTON_LEFT && pt_in_rect(lay.plus_rect, ix, iy)) {
            ctx->pending_action = (TermAction){ TERM_ACTION_NEW_TAB, 0 };
            return false;
        }

        int tab_idx = -1;
        for (int i = 0; i < lay.tab_count; i++) {
            if (pt_in_rect(lay.tab_rects[i], ix, iy)) {
                tab_idx = i;
                break;
            }
        }
        if (tab_idx >= 0) {
            if (ev->button == SDL_BUTTON_MIDDLE ||
                (ev->button == SDL_BUTTON_LEFT && pt_in_rect(lay.close_rects[tab_idx], ix, iy))) {
                ctx->pending_action = (TermAction){ TERM_ACTION_CLOSE_TAB, tab_idx };
                return false;
            }
            if (ev->button == SDL_BUTTON_LEFT) {
                TermPane *old_pane = ctx->pane;
                workspace_select_tab(ctx->ws, tab_idx);
                ctx->dragging_tab_idx = tab_idx;
                ctx->drag_tab_start_x = px_x;
                ctx->tab_drag_active = false;
                TermPane *new_pane = workspace_active_pane(ctx->ws);
                if (old_pane != new_pane) {
                    if (old_pane && old_pane->term && terminal_focus_events(old_pane->term)) {
                        send_bytes_to_pane(old_pane, ctx->needs_redraw, (const uint8_t *)"\x1b[O", 3, false);
                    }
                    ctx->pane = new_pane;
                    if (new_pane && new_pane->term && terminal_focus_events(new_pane->term)) {
                        send_bytes_to_pane(new_pane, ctx->needs_redraw, (const uint8_t *)"\x1b[I", 3, false);
                    }
                }
                if (ctx->needs_redraw) *ctx->needs_redraw = true;
                return true;
            }
        }
        return false;
    }

    /* 3. Split divider drag-resize start */
    if (ev->button == SDL_BUTTON_LEFT) {
        TermLayoutNode *div_node = NULL;
        bool is_vert = false;
        if (layout_hit_divider(workspace_active_tab(ctx->ws), ix, iy, &div_node, &is_vert)) {
            ctx->drag_divider = div_node;
            ctx->drag_divider_vertical = is_vert;
            window_set_cursor_kind(ctx->win,
                                   is_vert ? TERM_CURSOR_KIND_EW_RESIZE : TERM_CURSOR_KIND_NS_RESIZE);
            return false;
        }
    }

    /* 4. Pane focus */
    TermPane *hit = workspace_pane_at_pixel(ctx->ws, ix, iy);
    bool focus_changed = false;
    if (hit && hit != ctx->pane) {
        if (ctx->pane && ctx->pane->term && terminal_focus_events(ctx->pane->term)) {
            send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)"\x1b[O", 3, false);
        }
        workspace_focus_pane(ctx->ws, hit);
        ctx->pane = hit;
        if (hit->term && terminal_focus_events(hit->term)) {
            send_bytes_to_pane(hit, ctx->needs_redraw, (const uint8_t *)"\x1b[I", 3, false);
        }
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
        focus_changed = true;
    }

    TermPane *pane = ctx->pane;
    if (!pane || !pane->term) return focus_changed;

    int row = 0, vis_col = 0;
    pane_mouse_cell(ctx, pane, ev->x, ev->y, &row, &vis_col);
    int log_col = pane_vis_to_log_col(ctx, pane, row, vis_col);

    SDL_Keymod mod = SDL_GetModState();
    bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    bool lalt = (mod & SDL_KMOD_LALT) != 0 && !ralt;

    /* Ctrl+Click opens OSC 8 hyperlink or plain-text URL safely via xdg-open */
    if (ctrl && ev->button == SDL_BUTTON_LEFT) {
        const TerminalLine *line = terminal_get_line(pane->term, pane->scrollback_offset, row);
        const TerminalScreen *scr = terminal_screen(pane->term);
        if (line && line->cells && scr && log_col >= 0 && log_col < scr->columns) {
            uint16_t hl = line->cells[log_col].hyperlink_id;
            if (hl != 0) {
                const char *uri = terminal_hyperlink_uri(pane->term, hl);
                if (uri) {
                    open_uri_safe(uri);
                    return focus_changed;
                }
            } else if (ctx->cfg && ctx->cfg->detect_urls) {
                char url_buf[TERM_MAX_URI_BYTES + 1];
                if (url_find_at_col(line->cells, scr->columns, log_col,
                                    NULL, NULL, url_buf, sizeof(url_buf))) {
                    open_uri_safe(url_buf);
                    return focus_changed;
                }
            }
        }
    }

    TermMouseMode mode = terminal_mouse_mode(pane->term);

    /* Right-click opens context menu when mouse reporting is off, scrollback > 0, or Shift held */
    if (ev->button == SDL_BUTTON_RIGHT &&
        (mode == TERM_MOUSE_NONE || shift || pane->scrollback_offset > 0)) {
        open_context_menu(ctx, hit ? hit->id : pane->id, ix, iy);
        return focus_changed;
    }

    if (mode != TERM_MOUSE_NONE && !shift && pane->scrollback_offset == 0) {
        int btn = sdl_btn_to_term(ev->button);
        if (btn >= 0) {
            ctx->mouse_drag_pane = pane;
            ctx->last_mouse_btn = btn;
            ctx->last_mouse_row = row;
            ctx->last_mouse_col = vis_col;
            send_mouse_report(pane, ctx->needs_redraw, btn, false, false, row, vis_col, mod);
        }
        return focus_changed;
    }

    if (ev->button != SDL_BUTTON_LEFT) return focus_changed;

    int sb_count = terminal_scrollback_count(pane->term);
    int abs_row = (sb_count - pane->scrollback_offset) + row;
    const TerminalScreen *scr = terminal_screen(pane->term);

    /* Double-click: smart word selection */
    if (ev->clicks == 2 && scr) {
        const TerminalLine *line = terminal_get_line(pane->term, pane->scrollback_offset, row);
        int ws = log_col, we = log_col;
        if (line && line->cells) {
            (void)url_word_bounds_at_col(line->cells, scr->columns, log_col, &ws, &we);
        }
        pane->sel.active = false;
        pane->sel.rectangular = false;
        pane->sel.has_selection = true;
        pane->sel.anchor_abs_row = abs_row;
        pane->sel.anchor_col = ws;
        pane->sel.end_abs_row = abs_row;
        pane->sel.end_col = we;
        pane->dirty = true;
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
        return focus_changed;
    }

    /* Triple-click: select entire logical line across soft wraps */
    if (ev->clicks >= 3 && scr) {
        int total_rows = sb_count + scr->rows;
        int start_abs = abs_row;
        int end_abs = abs_row;
        while (start_abs > 0) {
            const TerminalLine *prev = pane_line_at_abs(pane->term, sb_count, start_abs - 1);
            if (prev && prev->wrapped) start_abs--;
            else break;
        }
        while (end_abs + 1 < total_rows) {
            const TerminalLine *cur = pane_line_at_abs(pane->term, sb_count, end_abs);
            if (cur && cur->wrapped) end_abs++;
            else break;
        }
        pane->sel.active = false;
        pane->sel.rectangular = false;
        pane->sel.has_selection = true;
        pane->sel.anchor_abs_row = start_abs;
        pane->sel.anchor_col = 0;
        pane->sel.end_abs_row = end_abs;
        pane->sel.end_col = scr->columns > 0 ? scr->columns - 1 : 0;
        pane->dirty = true;
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
        return focus_changed;
    }

    pane->sel.active = true;
    pane->sel.has_selection = false;
    pane->sel.rectangular = lalt;
    pane->sel.anchor_abs_row = abs_row;
    pane->sel.anchor_col = log_col;
    pane->sel.end_abs_row = abs_row;
    pane->sel.end_col = log_col;
    pane->dirty = true;
    if (ctx->needs_redraw) *ctx->needs_redraw = true;
    return focus_changed;
}

void input_handle_mouse_motion(TermInputCtx *ctx, const SDL_MouseMotionEvent *ev)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font || !ev) return;

    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, ev->x, ev->y, &px_x, &px_y);
    int ix = (int)px_x;
    int iy = (int)px_y;

    /* 1. Context menu hover */
    if (ctx->ctx_menu.open) {
        int h = context_menu_hit_test(&ctx->ctx_menu, ix, iy);
        if (h != ctx->ctx_menu.hover_idx) {
            ctx->ctx_menu.hover_idx = h;
            if (ctx->needs_redraw) *ctx->needs_redraw = true;
        }
        return;
    }

    /* 2. Tab drag-to-reorder */
    if (ctx->dragging_tab_idx >= 0) {
        float scale = ctx->win->display_scale > 0.0f ? ctx->win->display_scale : 1.0f;
        if (!ctx->tab_drag_active && fabsf(px_x - ctx->drag_tab_start_x) >= 6.0f * scale) {
            ctx->tab_drag_active = true;
            if (ctx->needs_redraw) *ctx->needs_redraw = true;
        }
        if (ctx->tab_drag_active) {
            int tab_bar_h = workspace_tab_bar_height(ctx->ws, ctx->cfg, scale);
            TermTabBarLayout lay;
            workspace_tab_bar_layout_ex(ctx->ws, ctx->cfg, ctx->win->px_w, tab_bar_h, scale, &lay);
            int target = -1;
            for (int i = 0; i < lay.tab_count; i++) {
                SDL_Rect r = lay.tab_rects[i];
                if (ix >= r.x && ix < r.x + r.w) {
                    target = i;
                    break;
                }
            }
            if (target < 0 && lay.tab_count > 0) {
                if (ix < lay.tab_rects[0].x) target = 0;
                else if (ix >= lay.tab_rects[lay.tab_count - 1].x + lay.tab_rects[lay.tab_count - 1].w) {
                    target = lay.tab_count - 1;
                }
            }
            if (target >= 0 && target != ctx->dragging_tab_idx) {
                if (workspace_move_tab(ctx->ws, ctx->dragging_tab_idx, target)) {
                    ctx->dragging_tab_idx = target;
                    if (ctx->needs_redraw) *ctx->needs_redraw = true;
                }
            }
        }
        return;
    }

    /* 3. Split divider live drag resize */
    if (ctx->drag_divider) {
        TermLayoutNode *node = ctx->drag_divider;
        float ratio = node->ratio;
        if (ctx->drag_divider_vertical) {
            int usable = node->rect.w - node->gap_px;
            if (usable > 1) {
                ratio = (px_x - (float)node->rect.x - (float)node->gap_px * 0.5f) / (float)usable;
            }
        } else {
            int usable = node->rect.h - node->gap_px;
            if (usable > 1) {
                ratio = (px_y - (float)node->rect.y - (float)node->gap_px * 0.5f) / (float)usable;
            }
        }
        if (ratio < 0.15f) ratio = 0.15f;
        if (ratio > 0.85f) ratio = 0.85f;
        if (fabsf(ratio - node->ratio) > 0.001f) {
            node->ratio = ratio;
            ctx->layout_dirty = true;
            if (ctx->needs_redraw) *ctx->needs_redraw = true;
        }
        return;
    }

    TermPane *pane = ctx->pane;
    if (!pane || !pane->term) return;

    SDL_Keymod mod = SDL_GetModState();
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    TermMouseMode mode = terminal_mouse_mode(pane->term);

    if (pane->sel.active) {
        int row = 0, vis_col = 0;
        pane_mouse_cell(ctx, pane, ev->x, ev->y, &row, &vis_col);
        int log_col = pane_vis_to_log_col(ctx, pane, row, vis_col);
        int sb_count = terminal_scrollback_count(pane->term);
        int abs_row = (sb_count - pane->scrollback_offset) + row;

        if (abs_row != pane->sel.end_abs_row || log_col != pane->sel.end_col) {
            pane->sel.end_abs_row = abs_row;
            pane->sel.end_col = log_col;
            pane->sel.has_selection = true;
            pane->dirty = true;
            if (ctx->needs_redraw) *ctx->needs_redraw = true;
        }
        return;
    }

    update_hover_state(ctx, ev->x, ev->y);

    if (!shift && pane->scrollback_offset == 0 &&
        (mode == TERM_MOUSE_ANY || (mode == TERM_MOUSE_BUTTON && ctx->mouse_drag_pane == pane))) {
        int row = 0, vis_col = 0;
        pane_mouse_cell(ctx, pane, ev->x, ev->y, &row, &vis_col);
        if (row != ctx->last_mouse_row || vis_col != ctx->last_mouse_col) {
            int btn = (ctx->mouse_drag_pane == pane && ctx->last_mouse_btn >= 0)
                          ? ctx->last_mouse_btn : 3;
            ctx->last_mouse_row = row;
            ctx->last_mouse_col = vis_col;
            send_mouse_report(pane, ctx->needs_redraw, btn, false, true, row, vis_col, mod);
        }
    }
}

void input_handle_mouse_button_up(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev)
{
    if (!ctx || !ev) return;

    if (ctx->dragging_tab_idx >= 0 && ev->button == SDL_BUTTON_LEFT) {
        bool was_drag = ctx->tab_drag_active;
        ctx->dragging_tab_idx = -1;
        ctx->tab_drag_active = false;
        if (was_drag && ctx->needs_redraw) *ctx->needs_redraw = true;
        return;
    }

    if (ctx->drag_divider && ev->button == SDL_BUTTON_LEFT) {
        ctx->drag_divider = NULL;
        ctx->drag_divider_vertical = false;
        update_hover_state(ctx, ev->x, ev->y);
        return;
    }

    SDL_Keymod mod = SDL_GetModState();
    if (ctx->mouse_drag_pane) {
        TermPane *mp = ctx->mouse_drag_pane;
        ctx->mouse_drag_pane = NULL;
        int btn = sdl_btn_to_term(ev->button);
        if (mp->term && terminal_mouse_mode(mp->term) >= TERM_MOUSE_NORMAL && btn >= 0) {
            int row = 0, vis_col = 0;
            pane_mouse_cell(ctx, mp, ev->x, ev->y, &row, &vis_col);
            send_mouse_report(mp, ctx->needs_redraw, btn, true, false, row, vis_col, mod);
        }
        ctx->last_mouse_btn = -1;
        return;
    }

    TermPane *pane = ctx->pane;
    if (!pane || ev->button != SDL_BUTTON_LEFT) return;
    if (pane->sel.active) {
        pane->sel.active = false;
        if (pane->sel.anchor_abs_row == pane->sel.end_abs_row &&
            pane->sel.anchor_col == pane->sel.end_col) {
            pane->sel.has_selection = false;
        }
        pane->dirty = true;
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
    }
}

void input_handle_mouse_wheel(TermInputCtx *ctx, const SDL_MouseWheelEvent *ev)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font || !ev) return;
    if (ctx->ctx_menu.open) {
        input_dismiss_context_menu(ctx);
        return;
    }

    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, ev->mouse_x, ev->mouse_y, &px_x, &px_y);
    TermPane *pane = workspace_pane_at_pixel(ctx->ws, (int)px_x, (int)px_y);
    if (!pane) pane = ctx->pane;
    if (!pane || !pane->term) return;

    SDL_Keymod mod = SDL_GetModState();
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    TermMouseMode mode = terminal_mouse_mode(pane->term);

    if (mode >= TERM_MOUSE_NORMAL && !shift && pane->scrollback_offset == 0) {
        if (ev->y != 0.0f) {
            int row = 0, vis_col = 0;
            pane_mouse_cell(ctx, pane, ev->mouse_x, ev->mouse_y, &row, &vis_col);
            int btn = (ev->y > 0.0f) ? 64 : 65;
            send_mouse_report(pane, ctx->needs_redraw, btn, false, false, row, vis_col, mod);
        }
        return;
    }

    int max_sb = terminal_scrollback_count(pane->term);
    if (max_sb <= 0) {
        pane->scrollback_offset = 0;
        pane->scroll_sub_y = 0.0f;
        motion_scroll_reset(&pane->smooth_scroll);
        return;
    }
    if (ctx->cfg && ctx->cfg->smooth_scroll && ctx->font && ctx->font->cell_h > 0) {
        float cell_h = (float)ctx->font->cell_h;
        float max_px = (float)max_sb * cell_h;
        if (!pane->smooth_scroll.active && pane->scrollback_offset > 0) {
            float cur_px = (float)pane->scrollback_offset * cell_h + pane->scroll_sub_y;
            pane->smooth_scroll.px_cur = cur_px;
            pane->smooth_scroll.px_target = cur_px;
        }
        float delta_px = ev->y * 3.0f * cell_h;
        motion_scroll_add_delta(&pane->smooth_scroll, delta_px, max_px, SDL_GetTicks());
        motion_cursor_reset(&pane->smooth_cursor);
        pane->dirty = true;
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
        return;
    }
    int delta = (int)(ev->y * 3.0f);
    if (delta == 0 && ev->y != 0.0f) delta = ev->y > 0.0f ? 1 : -1;
    int next = pane->scrollback_offset + delta;
    if (next < 0) next = 0;
    if (next > max_sb) next = max_sb;
    if (next != pane->scrollback_offset) {
        pane->scrollback_offset = next;
        pane->scroll_sub_y = 0.0f;
        pane->dirty = true;
        if (ctx->needs_redraw) *ctx->needs_redraw = true;
    }
}
