#include "terminal/frontend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    /* Compact consumed prefix before reallocating */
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
 * Paste safety sanitization (Blueprint section 9.2)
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

        /* Normalize \r\n and \n to a single \r */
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

        /* Keep horizontal tab */
        if (b == '\t') {
            dst[w++] = '\t';
            i += 1;
            continue;
        }

        /* Strip C0 controls (including ESC) and DEL */
        if (b < 0x20u || b == 0x7Fu) {
            i += 1;
            continue;
        }

        /* Printable ASCII */
        if (b < 0x80u) {
            dst[w++] = (char)b;
            i += 1;
            continue;
        }

        /* Decode UTF-8 multi-byte sequences so we can strip U+0080..U+009F
         * while preserving Persian/Arabic/CJK continuation bytes intact. */
        if ((b & 0xE0u) == 0xC0u && i + 1 < len && is_utf8_cont((uint8_t)src[i + 1])) {
            uint8_t b1 = (uint8_t)src[i + 1];
            uint32_t cp = ((uint32_t)(b & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp >= 0x80u && cp <= 0x9Fu) {
                /* 8-bit C1 control in UTF-8: strip */
                i += 2;
                continue;
            }
            if (cp >= 0xA0u) {
                dst[w++] = (char)b;
                dst[w++] = (char)b1;
                i += 2;
                continue;
            }
            /* Overlong 2-byte encoding: strip */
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

        /* Invalid/lone high byte (including raw 0x80..0x9F C1): strip */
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
 * Helpers for sending bytes / snapping scrollback
 * -------------------------------------------------------------------------- */

static void send_bytes(TermInputCtx *ctx, const uint8_t *data, size_t len)
{
    if (!ctx || !ctx->io || !data || len == 0) {
        return;
    }
    if (ctx->scrollback_offset && *ctx->scrollback_offset != 0) {
        *ctx->scrollback_offset = 0;
        if (ctx->needs_redraw) {
            *ctx->needs_redraw = true;
        }
    }
    if (paste_queue_pending(ctx->paste)) {
        (void)paste_queue_append(ctx->paste, data, len);
        (void)paste_queue_flush(ctx->paste, ctx->io);
        return;
    }
    size_t sent = io_thread_write_outbound(ctx->io, data, len, false);
    if (sent < len) {
        (void)paste_queue_append(ctx->paste, data + sent, len - sent);
    }
}

static void send_key_seq(TermInputCtx *ctx, const char *seq, bool alt_prefix)
{
    size_t slen = strlen(seq);
    if (!alt_prefix) {
        send_bytes(ctx, (const uint8_t *)seq, slen);
        return;
    }
    uint8_t buf[32];
    if (slen + 1 > sizeof(buf)) {
        return;
    }
    buf[0] = 0x1Bu;
    memcpy(buf + 1, seq, slen);
    send_bytes(ctx, buf, slen + 1);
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

void input_copy_selection(TermInputCtx *ctx)
{
    if (!ctx || !ctx->term || !ctx->sel || !ctx->sel->has_selection) {
        return;
    }
    char *text = terminal_extract_text(ctx->term,
                                       ctx->sel->anchor_abs_row,
                                       ctx->sel->anchor_col,
                                       ctx->sel->end_abs_row,
                                       ctx->sel->end_col);
    if (text) {
        (void)SDL_SetClipboardText(text);
        free(text);
    }
}

void input_paste_clipboard(TermInputCtx *ctx)
{
    if (!ctx || !ctx->term || !ctx->io) {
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

    bool bracketed = terminal_bracketed_paste(ctx->term);
    size_t clean_len = 0;
    bool multiline = false;
    char *clean = input_sanitize_paste(clip, clip_len, bracketed, &clean_len, &multiline);
    SDL_free(clip);
    if (!clean || clean_len == 0) {
        free(clean);
        return;
    }

    if (!bracketed && multiline) {
        if (!confirm_multiline_paste(ctx->win, clean_len)) {
            free(clean);
            return;
        }
    }

    send_bytes(ctx, (const uint8_t *)clean, clean_len);
    free(clean);
}

/* --------------------------------------------------------------------------
 * Keyboard & text input
 * -------------------------------------------------------------------------- */

void input_handle_key_down(TermInputCtx *ctx, const SDL_KeyboardEvent *ev)
{
    if (!ctx || !ctx->term || !ev) {
        return;
    }

    SDL_Keycode key = ev->key;
    SDL_Keymod mod = ev->mod;
    bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    bool lalt = (mod & SDL_KMOD_LALT) != 0 && !ralt; /* never treat AltGr as Meta */
    bool gui = (mod & SDL_KMOD_GUI) != 0;

    if (gui) {
        return;
    }

    /* Clipboard shortcuts: Ctrl+Shift+C / Ctrl+Shift+V */
    if (ctrl && shift && !lalt && !ralt) {
        if (key == SDLK_C) {
            input_copy_selection(ctx);
            return;
        }
        if (key == SDLK_V) {
            input_paste_clipboard(ctx);
            return;
        }
    }

    /* Keyboard scrollback: Shift+PageUp / Shift+PageDown */
    if (shift && !ctrl && !lalt && !ralt) {
        const TerminalScreen *scr = terminal_screen(ctx->term);
        int page = scr && scr->rows > 1 ? scr->rows - 1 : 10;
        int max_sb = terminal_scrollback_count(ctx->term);
        if (key == SDLK_PAGEUP && ctx->scrollback_offset) {
            *ctx->scrollback_offset += page;
            if (*ctx->scrollback_offset > max_sb) {
                *ctx->scrollback_offset = max_sb;
            }
            if (ctx->needs_redraw) {
                *ctx->needs_redraw = true;
            }
            return;
        }
        if (key == SDLK_PAGEDOWN && ctx->scrollback_offset) {
            *ctx->scrollback_offset -= page;
            if (*ctx->scrollback_offset < 0) {
                *ctx->scrollback_offset = 0;
            }
            if (ctx->needs_redraw) {
                *ctx->needs_redraw = true;
            }
            return;
        }
    }

    bool decckm = terminal_app_cursor_keys(ctx->term);

    /* Special keys */
    switch (key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        send_key_seq(ctx, "\r", lalt);
        return;
    case SDLK_BACKSPACE:
        send_key_seq(ctx, "\x7f", lalt);
        return;
    case SDLK_TAB:
        if (shift && !lalt) {
            send_key_seq(ctx, "\x1b[Z", false);
        } else {
            send_key_seq(ctx, "\t", lalt);
        }
        return;
    case SDLK_ESCAPE:
        send_key_seq(ctx, "\x1b", false);
        return;
    case SDLK_DELETE:
        send_key_seq(ctx, "\x1b[3~", lalt);
        return;
    case SDLK_INSERT:
        send_key_seq(ctx, "\x1b[2~", lalt);
        return;
    case SDLK_PAGEUP:
        send_key_seq(ctx, "\x1b[5~", lalt);
        return;
    case SDLK_PAGEDOWN:
        send_key_seq(ctx, "\x1b[6~", lalt);
        return;
    case SDLK_UP:
        send_key_seq(ctx, decckm ? "\x1bOA" : "\x1b[A", lalt);
        return;
    case SDLK_DOWN:
        send_key_seq(ctx, decckm ? "\x1bOB" : "\x1b[B", lalt);
        return;
    case SDLK_RIGHT:
        send_key_seq(ctx, decckm ? "\x1bOC" : "\x1b[C", lalt);
        return;
    case SDLK_LEFT:
        send_key_seq(ctx, decckm ? "\x1bOD" : "\x1b[D", lalt);
        return;
    case SDLK_HOME:
        send_key_seq(ctx, decckm ? "\x1bOH" : "\x1b[H", lalt);
        return;
    case SDLK_END:
        send_key_seq(ctx, decckm ? "\x1bOF" : "\x1b[F", lalt);
        return;
    case SDLK_F1:  send_key_seq(ctx, "\x1bOP", false); return;
    case SDLK_F2:  send_key_seq(ctx, "\x1bOQ", false); return;
    case SDLK_F3:  send_key_seq(ctx, "\x1bOR", false); return;
    case SDLK_F4:  send_key_seq(ctx, "\x1bOS", false); return;
    case SDLK_F5:  send_key_seq(ctx, "\x1b[15~", false); return;
    case SDLK_F6:  send_key_seq(ctx, "\x1b[17~", false); return;
    case SDLK_F7:  send_key_seq(ctx, "\x1b[18~", false); return;
    case SDLK_F8:  send_key_seq(ctx, "\x1b[19~", false); return;
    case SDLK_F9:  send_key_seq(ctx, "\x1b[20~", false); return;
    case SDLK_F10: send_key_seq(ctx, "\x1b[21~", false); return;
    case SDLK_F11: send_key_seq(ctx, "\x1b[23~", false); return;
    case SDLK_F12: send_key_seq(ctx, "\x1b[24~", false); return;
    default:
        break;
    }

    /* Ctrl chords (do not interfere with AltGr) */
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
                send_bytes(ctx, seq, 2);
            } else {
                send_bytes(ctx, &byte, 1);
            }
        }
        return;
    }

    /* Left Alt + printable ASCII prefixes ESC (TEXT_INPUT is skipped when LALT is held). */
    if (lalt && key >= 0x20u && key <= 0x7Eu) {
        uint8_t ch = (uint8_t)key;
        if (shift && ch >= 'a' && ch <= 'z') {
            ch = (uint8_t)(ch - 'a' + 'A');
        }
        uint8_t seq[2] = { 0x1Bu, ch };
        send_bytes(ctx, seq, 2);
    }
}

void input_handle_text_input(TermInputCtx *ctx, const SDL_TextInputEvent *ev)
{
    if (!ctx || !ev || !ev->text || ev->text[0] == '\0') {
        return;
    }

    /* Strictly deduplicate KEY_DOWN vs TEXT_INPUT:
     * - AltGr (RALT) producing printable text MUST always pass through.
     * - Ctrl / Left Alt / GUI combinations were already handled in KEY_DOWN. */
    SDL_Keymod mod = SDL_GetModState();
    bool ralt = (mod & SDL_KMOD_RALT) != 0;
    if (!ralt && (mod & (SDL_KMOD_CTRL | SDL_KMOD_LALT | SDL_KMOD_GUI)) != 0) {
        return;
    }

    size_t len = strlen(ev->text);
    send_bytes(ctx, (const uint8_t *)ev->text, len);
}

/* --------------------------------------------------------------------------
 * Mouse selection & scrollback wheel
 * -------------------------------------------------------------------------- */

void input_handle_mouse_button_down(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev)
{
    if (!ctx || !ctx->term || !ctx->win || !ctx->font || !ctx->sel || !ev) {
        return;
    }
    if (ev->button != SDL_BUTTON_LEFT) {
        return;
    }

    const TerminalScreen *scr = terminal_screen(ctx->term);
    if (!scr) {
        return;
    }
    int row = 0, col = 0;
    window_pixel_to_cell(ctx->win, ctx->font, scr->columns, scr->rows, ev->x, ev->y, &row, &col);
    int sb_count = terminal_scrollback_count(ctx->term);
    int sb_off = ctx->scrollback_offset ? *ctx->scrollback_offset : 0;
    int abs_row = (sb_count - sb_off) + row;

    ctx->sel->active = true;
    ctx->sel->has_selection = false;
    ctx->sel->anchor_abs_row = abs_row;
    ctx->sel->anchor_col = col;
    ctx->sel->end_abs_row = abs_row;
    ctx->sel->end_col = col;
    if (ctx->needs_redraw) {
        *ctx->needs_redraw = true;
    }
}

void input_handle_mouse_motion(TermInputCtx *ctx, const SDL_MouseMotionEvent *ev)
{
    if (!ctx || !ctx->term || !ctx->win || !ctx->font || !ctx->sel || !ev) {
        return;
    }
    if (!ctx->sel->active) {
        return;
    }

    const TerminalScreen *scr = terminal_screen(ctx->term);
    if (!scr) {
        return;
    }
    int row = 0, col = 0;
    window_pixel_to_cell(ctx->win, ctx->font, scr->columns, scr->rows, ev->x, ev->y, &row, &col);
    int sb_count = terminal_scrollback_count(ctx->term);
    int sb_off = ctx->scrollback_offset ? *ctx->scrollback_offset : 0;
    int abs_row = (sb_count - sb_off) + row;

    if (abs_row != ctx->sel->end_abs_row || col != ctx->sel->end_col) {
        ctx->sel->end_abs_row = abs_row;
        ctx->sel->end_col = col;
        ctx->sel->has_selection = true;
        if (ctx->needs_redraw) {
            *ctx->needs_redraw = true;
        }
    }
}

void input_handle_mouse_button_up(TermInputCtx *ctx, const SDL_MouseButtonEvent *ev)
{
    if (!ctx || !ctx->sel || !ev) {
        return;
    }
    if (ev->button != SDL_BUTTON_LEFT) {
        return;
    }
    ctx->sel->active = false;
    if (ctx->sel->anchor_abs_row == ctx->sel->end_abs_row &&
        ctx->sel->anchor_col == ctx->sel->end_col) {
        ctx->sel->has_selection = false;
    }
    if (ctx->needs_redraw) {
        *ctx->needs_redraw = true;
    }
}

void input_handle_mouse_wheel(TermInputCtx *ctx, const SDL_MouseWheelEvent *ev)
{
    if (!ctx || !ctx->term || !ctx->scrollback_offset || !ev) {
        return;
    }
    int max_sb = terminal_scrollback_count(ctx->term);
    if (max_sb <= 0) {
        *ctx->scrollback_offset = 0;
        return;
    }
    int delta = (int)(ev->y * 3.0f);
    if (delta == 0 && ev->y != 0.0f) {
        delta = ev->y > 0.0f ? 1 : -1;
    }
    int next = *ctx->scrollback_offset + delta;
    if (next < 0) {
        next = 0;
    }
    if (next > max_sb) {
        next = max_sb;
    }
    if (next != *ctx->scrollback_offset) {
        *ctx->scrollback_offset = next;
        if (ctx->needs_redraw) {
            *ctx->needs_redraw = true;
        }
    }
}
