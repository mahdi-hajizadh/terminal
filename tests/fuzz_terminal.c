#include <locale.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "terminal/terminal.h"

static void fuzz_reply(void *user, const uint8_t *data, size_t len)
{
    (void)user;
    (void)data;
    (void)len;
}

static void fuzz_title(void *user, const char *utf8_title)
{
    (void)user;
    (void)utf8_title;
}

static void fuzz_clip(void *user, const char *utf8_text, size_t len)
{
    (void)user;
    (void)utf8_text;
    (void)len;
}

static void fuzz_notify(void *user, const char *title, const char *body)
{
    (void)user;
    (void)title;
    (void)body;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static int locale_init = 0;
    if (!locale_init) {
        setlocale(LC_CTYPE, "");
        locale_init = 1;
    }

    int cols = 80;
    int rows = 24;
    if (size >= 2) {
        cols = 1 + (int)(data[0] % 120u);
        rows = 1 + (int)(data[1] % 48u);
        data += 2;
        size -= 2;
    }

    TerminalConfig cfg = {
        .columns = cols,
        .rows = rows,
        .scrollback_lines = 64,
        .reply = fuzz_reply,
        .title = fuzz_title,
        .clipboard_write = fuzz_clip,
        .notify = fuzz_notify,
        .default_fg_rgb = 0xE6E6E6u,
        .default_bg_rgb = 0x1A1A1Au,
        .default_cursor_rgb = 0xFFFFFFu,
        .user = NULL,
    };

    Terminal *t = terminal_create(&cfg);
    if (!t)
        return 0;

    /* Feed in chunks and occasionally resize mid-stream. */
    size_t pos = 0;
    while (pos < size) {
        size_t chunk = (size_t)(data[pos] & 0x3Fu) + 1u;
        if (chunk > size - pos)
            chunk = size - pos;
        terminal_feed(t, data + pos, chunk);
        pos += chunk;

        if (pos + 2 < size && data[pos] == 0xFFu) {
            int nc = 1 + (int)(data[pos + 1] % 100u);
            int nr = 1 + (int)(data[pos + 2] % 40u);
            (void)terminal_resize(t, nc, nr);
            pos += 3;
        }
    }

    /* Exercise read-only getters, search, prompts, hyperlinks, graphics, extraction. */
    const TerminalScreen *sc = terminal_screen(t);
    if (sc && sc->rows > 0 && sc->columns > 0) {
        int total = terminal_scrollback_count(t) + sc->rows;
        char *txt = terminal_extract_text(t, 0, 0, total - 1, sc->columns - 1);
        free(txt);
        char *rect = terminal_extract_rect(t, 0, 0, total - 1, sc->columns - 1);
        free(rect);

        char ubuf[64];
        (void)terminal_cell_utf8(t, &sc->lines[0].cells[0], ubuf, sizeof(ubuf));
        (void)terminal_grapheme_mode(t);
        uint8_t pstate = 0, ppct = 0;
        terminal_progress(t, &pstate, &ppct);

        TerminalSearchMatch matches[8];
        (void)terminal_search(t, "a", false, matches, 8);
        (void)terminal_find_prompt_row(t, total, -1);
        (void)terminal_kitty_kbd_flags(t);
        (void)terminal_command_running(t);
        (void)terminal_last_exit_code(t);
        (void)terminal_hyperlink_uri(t, 1);
        (void)terminal_cwd(t);
        (void)terminal_bell_count(t);
        (void)terminal_reverse_video(t);
        (void)terminal_graphics(t);
    }
    if (size >= 4) {
        terminal_set_palette_color(t, (int)data[0],
                                   ((uint32_t)data[1] << 16) |
                                   ((uint32_t)data[2] << 8) |
                                   (uint32_t)data[3]);
        if (data[0] == 0xFEu)
            terminal_clear_scrollback(t);
        else if (data[0] == 0xFDu)
            terminal_reset(t);
    }
    terminal_clear_dirty(t);
    terminal_destroy(t);
    return 0;
}
