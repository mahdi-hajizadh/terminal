#include "terminal/frontend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void input_ctx_init(TermInputCtx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->last_mouse_btn = -1;
    ctx->last_mouse_row = -1;
    ctx->last_mouse_col = -1;
    bidi_layout_init(&ctx->bidi_scratch);
}

void input_ctx_destroy(TermInputCtx *ctx)
{
    if (!ctx) {
        return;
    }
    bidi_layout_free(&ctx->bidi_scratch);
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
    if (!q || !data || len == 0) {
        return true;
    }
    if (q->offset > 0) {
        size_t rem = q->len - q->offset;
        if (rem > 0) {
            memmove(q->data, q->data + q->offset, rem);
        }
        q->len = rem;
        q->offset = 0;
    }
    if (len > SIZE_MAX - q->len) {
        return false;
    }
    size_t needed = q->len + len;
    if (needed > q->cap) {
        size_t new_cap = q->cap ? q->cap : 4096u;
        while (new_cap < needed) {
            if (new_cap > SIZE_MAX / 2u) {
                new_cap = needed;
                break;
            }
            new_cap *= 2u;
        }
        uint8_t *nb = realloc(q->data, new_cap);
        if (!nb) {
            return false;
        }
        q->data = nb;
        q->cap = new_cap;
    }
    memcpy(q->data + q->len, data, len);
    q->len += len;
    return true;
}

size_t paste_queue_flush(TermPasteQueue *q, TerminalIoThread *io)
{
    if (!q || !io || q->offset >= q->len) {
        return 0;
    }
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
    if (!q) {
        return;
    }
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

    if (out_multiline) {
        *out_multiline = false;
    }
    if (out_len) {
        *out_len = 0;
    }
    if (!src) {
        src = "";
        len = 0;
    }

    size_t max_out = open_len + len + close_len + 1u;
    char *dst = malloc(max_out);
    if (!dst) {
        return NULL;
    }

    size_t w = 0;
    if (open_len) {
        memcpy(dst + w, kOpen, open_len);
        w += open_len;
    }

    bool multiline = false;
    size_t i = 0;
    while (i < len) {
        uint8_t b = (uint8_t)src[i];

        if (b == '\r') {
            multiline = true;
            dst[w++] = '\r';
            if (i + 1 < len && (uint8_t)src[i + 1] == '\n') {
                i += 2;
            } else {
                i += 1;
            }
            continue;
        }
        if (b == '\n') {
            multiline = true;
            dst[w++] = '\r';
            i += 1;
            continue;
        }
        if (b == '\t') {
            dst[w++] = '\t';
            i += 1;
            continue;
        }
        if (b < 0x20u || b == 0x7Fu) {
            i += 1;
            continue;
        }
        if (b < 0x80u) {
            dst[w++] = (char)b;
            i += 1;
            continue;
        }
        if ((b & 0xE0u) == 0xC0u && i + 1 < len && is_utf8_cont((uint8_t)src[i + 1])) {
            uint8_t b1 = (uint8_t)src[i + 1];
            uint32_t cp = ((uint32_t)(b & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp >= 0xA0u) {
                dst[w++] = (char)b;
                dst[w++] = (char)b1;
            }
            i += 2;
            continue;
        }
        if ((b & 0xF0u) == 0xE0u && i + 2 < len &&
            is_utf8_cont((uint8_t)src[i + 1]) &&
            is_utf8_cont((uint8_t)src[i + 2])) {
            uint32_t cp = ((uint32_t)(b & 0x0Fu) << 12) |
                          ((uint32_t)((uint8_t)src[i + 1] & 0x3Fu) << 6) |
                          (uint32_t)((uint8_t)src[i + 2] & 0x3Fu);
            if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                dst[w++] = src[i];
                dst[w++] = src[i + 1];
                dst[w++] = src[i + 2];
            }
            i += 3;
            continue;
        }
        if ((b & 0xF8u) == 0xF0u && i + 3 < len &&
            is_utf8_cont((uint8_t)src[i + 1]) &&
            is_utf8_cont((uint8_t)src[i + 2]) &&
            is_utf8_cont((uint8_t)src[i + 3])) {
            uint32_t cp = ((uint32_t)(b & 0x07u) << 18) |
                          ((uint32_t)((uint8_t)src[i + 1] & 0x3Fu) << 12) |
                          ((uint32_t)((uint8_t)src[i + 2] & 0x3Fu) << 6) |
                          (uint32_t)((uint8_t)src[i + 3] & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                dst[w++] = src[i];
                dst[w++] = src[i + 1];
                dst[w++] = src[i + 2];
                dst[w++] = src[i + 3];
            }
            i += 4;
            continue;
        }
        i += 1;
    }

    if (close_len) {
        memcpy(dst + w, kClose, close_len);
        w += close_len;
    }
    dst[w] = '\0';

    if (out_len) {
        *out_len = w;
    }
    if (out_multiline) {
        *out_multiline = multiline;
    }
    return dst;
}

/* --------------------------------------------------------------------------
 * Sending helpers & mouse protocol encoding
 * -------------------------------------------------------------------------- */

static void send_bytes_to_pane(TermPane *pane, bool *needs_redraw, const uint8_t *data, size_t len, bool snap_sb)
{
    if (!pane || !pane->io || !data || len == 0) {
        return;
    }
    if (snap_sb && pane->scrollback_offset != 0) {
        pane->scrollback_offset = 0;
        pane->dirty = true;
        if (needs_redraw) {
            *needs_redraw = true;
        }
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
    if (!ctx || !ctx->pane) {
        return;
    }
    size_t slen = strlen(seq);
    if (!alt_prefix) {
        send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)seq, slen, true);
        return;
    }
    uint8_t buf[32];
    if (slen + 1 > sizeof(buf)) {
        return;
    }
    buf[0] = 0x1Bu;
    memcpy(buf + 1, seq, slen);
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw, buf, slen + 1, true);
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
    if (!pane || !pane->term || !pane->io) {
        return;
    }
    TermMouseMode mode = terminal_mouse_mode(pane->term);
    if (mode == TERM_MOUSE_NONE) {
        return;
    }
    int pb = btn;
    if (motion) {
        pb |= 32;
    }
    if (mod & SDL_KMOD_CTRL) {
        pb |= 16;
    }
    if (mod & (SDL_KMOD_LALT)) {
        pb |= 8;
    }

    int px = col + 1;
    int py = row + 1;
    if (px < 1) {
        px = 1;
    }
    if (py < 1) {
        py = 1;
    }

    if (terminal_mouse_sgr(pane->term)) {
        char seq[64];
        int n = snprintf(seq, sizeof(seq), "\x1b[<%d;%d;%d%c",
                         pb, px, py, release ? 'm' : 'M');
        if (n > 0) {
            send_bytes_to_pane(pane, needs_redraw, (const uint8_t *)seq, (size_t)n, false);
        }
    } else {
        /* X10 / normal encoding: clamp coords to 223 (223 + 32 = 255) */
        if (px > 223) {
            px = 223;
        }
        if (py > 223) {
            py = 223;
        }
        int cb = release ? 3 : pb;
        uint8_t seq[6] = {
            0x1Bu, '[', 'M',
            (uint8_t)(32 + cb),
            (uint8_t)(32 + px),
            (uint8_t)(32 + py)
        };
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
    if (!SDL_ShowMessageBox(&data, &button_id)) {
        return false;
    }
    return button_id == 1;
}

static int pane_vis_to_log_col(TermInputCtx *ctx, TermPane *pane, int row, int vis_col)
{
    if (!ctx || !pane || !pane->term || !ctx->cfg || !ctx->cfg->bidi_enabled) {
        return vis_col;
    }
    const TerminalScreen *scr = terminal_screen(pane->term);
    const TerminalLine *line = terminal_get_line(pane->term, pane->scrollback_offset, row);
    if (!scr || !line || !line->cells) {
        return vis_col;
    }
    if (bidi_analyze_line(line->cells, scr->columns, true, &ctx->bidi_scratch) &&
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
    if (!ctx || !ctx->pane || !ctx->pane->term || !ctx->pane->sel.has_selection) {
        return;
    }
    char *text = terminal_extract_text(ctx->pane->term,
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
    if (!ctx || !ctx->pane || !ctx->pane->term || !ctx->pane->io) {
        return;
    }
    char *clip = SDL_GetClipboardText();
    if (!clip) {
        return;
    }
    size_t clip_len = strlen(clip);
    if (clip_len == 0) {
        SDL_free(clip);
        return;
    }

    bool bracketed = terminal_bracketed_paste(ctx->pane->term);
    size_t clean_len = 0;
    bool multiline = false;
    char *clean = input_sanitize_paste(clip, clip_len, bracketed, &clean_len, &multiline);
    SDL_free(clip);
    if (!clean || clean_len == 0) {
        free(clean);
        return;
    }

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
    if (!ctx || !ctx->pane || !ctx->pane->term || !ctx->pane->io) {
        return;
    }
    if (!terminal_focus_events(ctx->pane->term)) {
        return;
    }
    const char *seq = gained ? "\x1b[I" : "\x1b[O";
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw, (const uint8_t *)seq, 3, false);
}

/* --------------------------------------------------------------------------
 * Keyboard & text input
 * -------------------------------------------------------------------------- */

TermAction input_handle_key_down(TermInputCtx *ctx, const SDL_KeyboardEvent *ev)
{
    TermAction none = { TERM_ACTION_NONE, 0 };
    if (!ctx || !ev) {
        return none;
    }

    SDL_Keycode key = ev->key;
    SDL_Keymod mod = ev->mod;
    bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    bool lalt = (mod & SDL_KMOD_LALT) != 0 && !ralt;
    bool gui = (mod & SDL_KMOD_GUI) != 0;

    if (gui) {
        return none;
    }

    /* Ctrl+Shift shortcuts: clipboard, tabs, splits, close, config reload */
    if (ctrl && shift && !lalt && !ralt) {
        switch (key) {
        case SDLK_C:
            input_copy_selection(ctx);
            return none;
        case SDLK_V:
            input_paste_clipboard(ctx);
            return none;
        case SDLK_T:
            return (TermAction){ TERM_ACTION_NEW_TAB, 0 };
        case SDLK_D:
            return (TermAction){ TERM_ACTION_SPLIT_VERT, 0 };
        case SDLK_E:
            return (TermAction){ TERM_ACTION_SPLIT_HORIZ, 0 };
        case SDLK_W:
            return (TermAction){ TERM_ACTION_CLOSE_PANE, 0 };
        case SDLK_R:
            return (TermAction){ TERM_ACTION_RELOAD_CONFIG, 0 };
        case SDLK_TAB:
            return (TermAction){ TERM_ACTION_PREV_TAB, 0 };
        case SDLK_PLUS:
        case SDLK_EQUALS:
            return (TermAction){ TERM_ACTION_ZOOM_IN, 0 };
        default:
            break;
        }
    }

    /* Ctrl+Tab / Ctrl+Shift+Tab */
    if (ctrl && !lalt && !ralt && key == SDLK_TAB) {
        return (TermAction){ shift ? TERM_ACTION_PREV_TAB : TERM_ACTION_NEXT_TAB, 0 };
    }

    /* Ctrl+= / Ctrl++ / Ctrl+- / Ctrl+0 zoom */
    if (ctrl && !lalt && !ralt) {
        if (key == SDLK_EQUALS || key == SDLK_PLUS || key == SDLK_KP_PLUS) {
            return (TermAction){ TERM_ACTION_ZOOM_IN, 0 };
        }
        if (key == SDLK_MINUS || key == SDLK_KP_MINUS) {
            return (TermAction){ TERM_ACTION_ZOOM_OUT, 0 };
        }
        if (key == SDLK_0 || key == SDLK_KP_0) {
            return (TermAction){ TERM_ACTION_ZOOM_RESET, 0 };
        }
    }

    /* Alt+1..9 tab switching and Alt+Arrow pane focus */
    if (lalt && !ctrl && !shift && !ralt) {
        if (key >= SDLK_1 && key <= SDLK_9) {
            return (TermAction){ TERM_ACTION_TAB_INDEX, (int)(key - SDLK_1) };
        }
        switch (key) {
        case SDLK_LEFT:  return (TermAction){ TERM_ACTION_FOCUS_LEFT, 0 };
        case SDLK_RIGHT: return (TermAction){ TERM_ACTION_FOCUS_RIGHT, 0 };
        case SDLK_UP:    return (TermAction){ TERM_ACTION_FOCUS_UP, 0 };
        case SDLK_DOWN:  return (TermAction){ TERM_ACTION_FOCUS_DOWN, 0 };
        default:
            break;
        }
    }

    if (!ctx->pane || !ctx->pane->term) {
        return none;
    }

    /* Keyboard scrollback: Shift+PageUp / Shift+PageDown */
    if (shift && !ctrl && !lalt && !ralt) {
        const TerminalScreen *scr = terminal_screen(ctx->pane->term);
        int page = scr && scr->rows > 1 ? scr->rows - 1 : 10;
        int max_sb = terminal_scrollback_count(ctx->pane->term);
        if (key == SDLK_PAGEUP) {
            ctx->pane->scrollback_offset += page;
            if (ctx->pane->scrollback_offset > max_sb) {
                ctx->pane->scrollback_offset = max_sb;
            }
            ctx->pane->dirty = true;
            if (ctx->needs_redraw) {
                *ctx->needs_redraw = true;
            }
            return none;
        }
        if (key == SDLK_PAGEDOWN) {
            ctx->pane->scrollback_offset -= page;
            if (ctx->pane->scrollback_offset < 0) {
                ctx->pane->scrollback_offset = 0;
            }
            ctx->pane->dirty = true;
            if (ctx->needs_redraw) {
                *ctx->needs_redraw = true;
            }
            return none;
        }
    }

    bool decckm = terminal_app_cursor_keys(ctx->pane->term);

    switch (key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        send_key_seq(ctx, "\r", lalt);
        return none;
    case SDLK_BACKSPACE:
        send_key_seq(ctx, "\x7f", lalt);
        return none;
    case SDLK_TAB:
        if (shift && !lalt) {
            send_key_seq(ctx, "\x1b[Z", false);
        } else {
            send_key_seq(ctx, "\t", lalt);
        }
        return none;
    case SDLK_ESCAPE:
        send_key_seq(ctx, "\x1b", false);
        return none;
    case SDLK_DELETE:
        send_key_seq(ctx, "\x1b[3~", lalt);
        return none;
    case SDLK_INSERT:
        send_key_seq(ctx, "\x1b[2~", lalt);
        return none;
    case SDLK_PAGEUP:
        send_key_seq(ctx, "\x1b[5~", lalt);
        return none;
    case SDLK_PAGEDOWN:
        send_key_seq(ctx, "\x1b[6~", lalt);
        return none;
    case SDLK_UP:
        send_key_seq(ctx, decckm ? "\x1bOA" : "\x1b[A", lalt);
        return none;
    case SDLK_DOWN:
        send_key_seq(ctx, decckm ? "\x1bOB" : "\x1b[B", lalt);
        return none;
    case SDLK_RIGHT:
        send_key_seq(ctx, decckm ? "\x1bOC" : "\x1b[C", lalt);
        return none;
    case SDLK_LEFT:
        send_key_seq(ctx, decckm ? "\x1bOD" : "\x1b[D", lalt);
        return none;
    case SDLK_HOME:
        send_key_seq(ctx, decckm ? "\x1bOH" : "\x1b[H", lalt);
        return none;
    case SDLK_END:
        send_key_seq(ctx, decckm ? "\x1bOF" : "\x1b[F", lalt);
        return none;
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
    default:
        break;
    }

    /* Ctrl chords */
    if (ctrl && !ralt) {
        uint8_t byte = 0;
        bool matched = false;
        if (key >= SDLK_A && key <= SDLK_Z) {
            byte = (uint8_t)(key - SDLK_A + 1);
            matched = true;
        } else if (key == SDLK_SPACE || key == SDLK_2) {
            byte = 0x00u;
            matched = true;
        } else if (key == SDLK_LEFTBRACKET) {
            byte = 0x1Bu;
            matched = true;
        } else if (key == SDLK_BACKSLASH) {
            byte = 0x1Cu;
            matched = true;
        } else if (key == SDLK_RIGHTBRACKET) {
            byte = 0x1Du;
            matched = true;
        } else if (key == SDLK_6 || key == SDLK_CARET) {
            byte = 0x1Eu;
            matched = true;
        } else if (key == SDLK_MINUS || key == SDLK_UNDERSCORE || key == SDLK_SLASH) {
            byte = 0x1Fu;
            matched = true;
        }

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
        if (shift && ch >= 'a' && ch <= 'z') {
            ch = (uint8_t)(ch - 'a' + 'A');
        }
        uint8_t seq[2] = { 0x1Bu, ch };
        send_bytes_to_pane(ctx->pane, ctx->needs_redraw, seq, 2, true);
    }
    return none;
}

void input_handle_text_input(TermInputCtx *ctx, const SDL_TextInputEvent *ev)
{
    if (!ctx || !ctx->pane || !ev || !ev->text || ev->text[0] == '\0') {
        return;
    }
    SDL_Keymod mod = SDL_GetModState();
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    if (!ralt && (mod & (SDL_KMOD_CTRL | SDL_KMOD_LALT | SDL_KMOD_GUI)) != 0) {
        return;
    }
    send_bytes_to_pane(ctx->pane, ctx->needs_redraw,
                       (const uint8_t *)ev->text, strlen(ev->text), true);
}

/* --------------------------------------------------------------------------
 * Mouse tab click, pane focus, app mouse reporting, and BiDi selection
 * -------------------------------------------------------------------------- */

bool input_handle_mouse_button_down(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font || !ev) {
        return false;
    }

    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, ev->x, ev->y, &px_x, &px_y);

    /* Tab bar click */
    int tab_bar_h = workspace_tab_bar_height(ctx->ws, ctx->win->display_scale);
    int tab_idx = workspace_tab_at_pixel(ctx->ws, ctx->win->px_w, tab_bar_h, (int)px_x, (int)px_y);
    if (tab_idx >= 0) {
        if (ev->button == SDL_BUTTON_LEFT) {
            TermPane *old_pane = ctx->pane;
            workspace_select_tab(ctx->ws, tab_idx);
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
            if (ctx->needs_redraw) {
                *ctx->needs_redraw = true;
            }
            return true;
        }
        return false;
    }

    /* Click inside split pane focuses it */
    TermPane *hit = workspace_pane_at_pixel(ctx->ws, (int)px_x, (int)px_y);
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
        if (ctx->needs_redraw) {
            *ctx->needs_redraw = true;
        }
        focus_changed = true;
    }

    TermPane *pane = ctx->pane;
    if (!pane || !pane->term) {
        return focus_changed;
    }

    int row = 0, vis_col = 0;
    pane_mouse_cell(ctx, pane, ev->x, ev->y, &row, &vis_col);

    SDL_Keymod mod = SDL_GetModState();
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    TermMouseMode mode = terminal_mouse_mode(pane->term);

    /* Forward mouse click to app when tracking is enabled and Shift is NOT held */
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

    if (ev->button != SDL_BUTTON_LEFT) {
        return focus_changed;
    }

    int log_col = pane_vis_to_log_col(ctx, pane, row, vis_col);
    int sb_count = terminal_scrollback_count(pane->term);
    int abs_row = (sb_count - pane->scrollback_offset) + row;

    pane->sel.active = true;
    pane->sel.has_selection = false;
    pane->sel.anchor_abs_row = abs_row;
    pane->sel.anchor_col = log_col;
    pane->sel.end_abs_row = abs_row;
    pane->sel.end_col = log_col;
    pane->dirty = true;
    if (ctx->needs_redraw) {
        *ctx->needs_redraw = true;
    }
    return focus_changed;
}

void input_handle_mouse_motion(TermInputCtx *ctx, const SDL_MouseMotionEvent *ev)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font || !ev) {
        return;
    }
    TermPane *pane = ctx->pane;
    if (!pane || !pane->term) {
        return;
    }

    SDL_Keymod mod = SDL_GetModState();
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    TermMouseMode mode = terminal_mouse_mode(pane->term);

    /* Active selection drag takes priority */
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
            if (ctx->needs_redraw) {
                *ctx->needs_redraw = true;
            }
        }
        return;
    }

    /* Mouse motion reporting (?1002 drag or ?1003 any motion) */
    if (!shift && pane->scrollback_offset == 0 &&
        (mode == TERM_MOUSE_ANY || (mode == TERM_MOUSE_BUTTON && ctx->mouse_drag_pane == pane))) {
        int row = 0, vis_col = 0;
        pane_mouse_cell(ctx, pane, ev->x, ev->y, &row, &vis_col);
        if (row != ctx->last_mouse_row || vis_col != ctx->last_mouse_col) {
            int btn = (ctx->mouse_drag_pane == pane && ctx->last_mouse_btn >= 0)
                          ? ctx->last_mouse_btn
                          : 3; /* no button held */
            ctx->last_mouse_row = row;
            ctx->last_mouse_col = vis_col;
            send_mouse_report(pane, ctx->needs_redraw, btn, false, true, row, vis_col, mod);
        }
    }
}

void input_handle_mouse_button_up(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev)
{
    if (!ctx || !ev) {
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
    if (!pane || ev->button != SDL_BUTTON_LEFT) {
        return;
    }
    pane->sel.active = false;
    if (pane->sel.anchor_abs_row == pane->sel.end_abs_row &&
        pane->sel.anchor_col == pane->sel.end_col) {
        pane->sel.has_selection = false;
    }
    pane->dirty = true;
    if (ctx->needs_redraw) {
        *ctx->needs_redraw = true;
    }
}

void input_handle_mouse_wheel(TermInputCtx *ctx, const SDL_MouseWheelEvent *ev)
{
    if (!ctx || !ctx->ws || !ctx->win || !ctx->font || !ev) {
        return;
    }

    float px_x = 0.0f, px_y = 0.0f;
    window_log_to_px(ctx->win, ev->mouse_x, ev->mouse_y, &px_x, &px_y);
    TermPane *pane = workspace_pane_at_pixel(ctx->ws, (int)px_x, (int)px_y);
    if (!pane) {
        pane = ctx->pane;
    }
    if (!pane || !pane->term) {
        return;
    }

    SDL_Keymod mod = SDL_GetModState();
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    TermMouseMode mode = terminal_mouse_mode(pane->term);

    if (mode >= TERM_MOUSE_NORMAL && !shift && pane->scrollback_offset == 0) {
        if (ev->y != 0.0f) {
            int row = 0, vis_col = 0;
            pane_mouse_cell(ctx, pane, ev->mouse_x, ev->mouse_y, &row, &vis_col);
            int btn = (ev->y > 0.0f) ? 64 : 65; /* wheel up / wheel down */
            send_mouse_report(pane, ctx->needs_redraw, btn, false, false, row, vis_col, mod);
        }
        return;
    }

    int max_sb = terminal_scrollback_count(pane->term);
    if (max_sb <= 0) {
        pane->scrollback_offset = 0;
        return;
    }
    int delta = (int)(ev->y * 3.0f);
    if (delta == 0 && ev->y != 0.0f) {
        delta = ev->y > 0.0f ? 1 : -1;
    }
    int next = pane->scrollback_offset + delta;
    if (next < 0) {
        next = 0;
    }
    if (next > max_sb) {
        next = max_sb;
    }
    if (next != pane->scrollback_offset) {
        pane->scrollback_offset = next;
        pane->dirty = true;
        if (ctx->needs_redraw) {
            *ctx->needs_redraw = true;
        }
    }
}
