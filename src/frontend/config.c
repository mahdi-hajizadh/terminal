#include "terminal/config.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define TERM_CFG_MAX_FILE_BYTES (1024u * 1024u)
#define TERM_CFG_MAX_PATH_BYTES 4096u

typedef struct {
    const char *name;
    uint32_t bg;
    uint32_t fg;
    uint32_t cursor;
    uint32_t selection;
    uint32_t accent;
    uint32_t tab_bg;
    uint32_t tab_active_bg;
    uint32_t pane_border;
    uint32_t pane_active_border;
    uint32_t palette[16];
} TermThemePreset;

static const TermThemePreset kThemes[] = {
    {
        .name = "charcoal",
        .bg = 0x181A1Fu,
        .fg = 0xD8DEE9u,
        .cursor = 0x5E81ACu,
        .selection = 0x365273u,
        .accent = 0x61AFEFu,
        .tab_bg = 0x121418u,
        .tab_active_bg = 0x1E222Au,
        .pane_border = 0x2C313Au,
        .pane_active_border = 0x5E81ACu,
        .palette = {
            0x282C34u, 0xE06C75u, 0x98C379u, 0xE5C07Bu,
            0x61AFEFu, 0xC678DDu, 0x56B6C2u, 0xABB2BFu,
            0x5C6370u, 0xEC8790u, 0xAFD395u, 0xF0D197u,
            0x7EC1F6u, 0xD694E8u, 0x73CAD4u, 0xE6ECF5u,
        },
    },
    {
        .name = "dracula",
        .bg = 0x282A36u,
        .fg = 0xF8F8F2u,
        .cursor = 0xF8F8F2u,
        .selection = 0x44475Au,
        .accent = 0xBD93F9u,
        .tab_bg = 0x21222Cu,
        .tab_active_bg = 0x282A36u,
        .pane_border = 0x44475Au,
        .pane_active_border = 0xBD93F9u,
        .palette = {
            0x21222Cu, 0xFF5555u, 0x50FA7Bu, 0xF1FA8Cu,
            0xBD93F9u, 0xFF79C6u, 0x8BE9FDu, 0xF8F8F2u,
            0x6272A4u, 0xFF6E6Eu, 0x69FF94u, 0xFFFFA5u,
            0xD6ACFFu, 0xFF92DFu, 0xA4FFFFu, 0xFFFFFFu,
        },
    },
    {
        .name = "gruvbox",
        .bg = 0x282828u,
        .fg = 0xEBDBB2u,
        .cursor = 0xEBDBB2u,
        .selection = 0x504945u,
        .accent = 0xFABD2Fu,
        .tab_bg = 0x1D2021u,
        .tab_active_bg = 0x32302Fu,
        .pane_border = 0x3C3836u,
        .pane_active_border = 0xD79921u,
        .palette = {
            0x282828u, 0xCC241Du, 0x98971Au, 0xD79921u,
            0x458588u, 0xB16286u, 0x689D6Au, 0xA89984u,
            0x928374u, 0xFB4934u, 0xB8BB26u, 0xFABD2Fu,
            0x83A598u, 0xD3869Bu, 0x8EC07Cu, 0xEBDBB2u,
        },
    },
    {
        .name = "tokyo-night",
        .bg = 0x1A1B26u,
        .fg = 0xC0CAF5u,
        .cursor = 0xC0CAF5u,
        .selection = 0x33467Cu,
        .accent = 0x7AA2F7u,
        .tab_bg = 0x16161Eu,
        .tab_active_bg = 0x24283Bu,
        .pane_border = 0x292E42u,
        .pane_active_border = 0x7AA2F7u,
        .palette = {
            0x15161Eu, 0xF7768Eu, 0x9ECE6Au, 0xE0AF68u,
            0x7AA2F7u, 0xBB9AF7u, 0x7DCFFFu, 0xA9B1D6u,
            0x414868u, 0xF7768Eu, 0x9ECE6Au, 0xE0AF68u,
            0x7AA2F7u, 0xBB9AF7u, 0x7DCFFFu, 0xC0CAF5u,
        },
    },
    {
        .name = "light",
        .bg = 0xFAFAFAu,
        .fg = 0x2E3440u,
        .cursor = 0x5E81ACu,
        .selection = 0xD8E6F3u,
        .accent = 0x2E6DA4u,
        .tab_bg = 0xE8ECEFu,
        .tab_active_bg = 0xFAFAFAu,
        .pane_border = 0xD0D7DEu,
        .pane_active_border = 0x2E6DA4u,
        .palette = {
            0x2E3440u, 0xC13C37u, 0x3F7D20u, 0xB36B00u,
            0x2E6DA4u, 0x8944A1u, 0x1B7F8Eu, 0xD8DEE9u,
            0x5C6773u, 0xD9534Fu, 0x5A9E36u, 0xCC7A00u,
            0x4183C4u, 0xA35BBBu, 0x289EB0u, 0xFFFFFFu,
        },
    },
    {
        .name = "catppuccin-mocha",
        .bg = 0x1E1E2Eu,
        .fg = 0xCDD6F4u,
        .cursor = 0xF5E0DCu,
        .selection = 0x45475Au,
        .accent = 0x89B4FAu,
        .tab_bg = 0x181825u,
        .tab_active_bg = 0x313244u,
        .pane_border = 0x313244u,
        .pane_active_border = 0x89B4FAu,
        .palette = {
            0x45475Au, 0xF38BA8u, 0xA6E3A1u, 0xF9E2AFu,
            0x89B4FAu, 0xF5C2E7u, 0x94E2D5u, 0xBAC2DEu,
            0x585B70u, 0xF38BA8u, 0xA6E3A1u, 0xF9E2AFu,
            0x89B4FAu, 0xF5C2E7u, 0x94E2D5u, 0xA6ADC8u,
        },
    },
    {
        .name = "nord",
        .bg = 0x2E3440u,
        .fg = 0xD8DEE9u,
        .cursor = 0xD8DEE9u,
        .selection = 0x434C5Eu,
        .accent = 0x88C0D0u,
        .tab_bg = 0x242933u,
        .tab_active_bg = 0x3B4252u,
        .pane_border = 0x434C5Eu,
        .pane_active_border = 0x88C0D0u,
        .palette = {
            0x3B4252u, 0xBF616Au, 0xA3BE8Cu, 0xEBCB8Bu,
            0x81A1C1u, 0xB48EADu, 0x88C0D0u, 0xE5E9F0u,
            0x4C566Au, 0xBF616Au, 0xA3BE8Cu, 0xEBCB8Bu,
            0x81A1C1u, 0xB48EADu, 0x8FBCBBu, 0xECEFF4u,
        },
    },
    {
        .name = "one-dark",
        .bg = 0x282C34u,
        .fg = 0xABB2BFu,
        .cursor = 0x528BFFu,
        .selection = 0x3E4451u,
        .accent = 0x61AFEFu,
        .tab_bg = 0x21252Bu,
        .tab_active_bg = 0x2C313Au,
        .pane_border = 0x3E4451u,
        .pane_active_border = 0x61AFEFu,
        .palette = {
            0x282C34u, 0xE06C75u, 0x98C379u, 0xE5C07Bu,
            0x61AFEFu, 0xC678DDu, 0x56B6C2u, 0xABB2BFu,
            0x5C6370u, 0xE06C75u, 0x98C379u, 0xE5C07Bu,
            0x61AFEFu, 0xC678DDu, 0x56B6C2u, 0xFFFFFFu,
        },
    },
    {
        .name = "solarized-dark",
        .bg = 0x002B36u,
        .fg = 0x839496u,
        .cursor = 0x93A1A1u,
        .selection = 0x073642u,
        .accent = 0x268BD2u,
        .tab_bg = 0x001E26u,
        .tab_active_bg = 0x073642u,
        .pane_border = 0x073642u,
        .pane_active_border = 0x268BD2u,
        .palette = {
            0x073642u, 0xDC322Fu, 0x859900u, 0xB58900u,
            0x268BD2u, 0xD33682u, 0x2AA198u, 0xEEE8D5u,
            0x002B36u, 0xCB4B16u, 0x586E75u, 0x657B83u,
            0x839496u, 0x6C71C4u, 0x93A1A1u, 0xFDF6E3u,
        },
    },
    {
        .name = "rose-pine",
        .bg = 0x191724u,
        .fg = 0xE0DEF4u,
        .cursor = 0x524F67u,
        .selection = 0x403D52u,
        .accent = 0xC4A7E7u,
        .tab_bg = 0x13111Cu,
        .tab_active_bg = 0x1F1D2Eu,
        .pane_border = 0x26233Au,
        .pane_active_border = 0xC4A7E7u,
        .palette = {
            0x26233Au, 0xEB6F92u, 0x31748Fu, 0xF6C177u,
            0x9CCFD8u, 0xC4A7E7u, 0xEBBCBAu, 0xE0DEF4u,
            0x6E6A86u, 0xEB6F92u, 0x31748Fu, 0xF6C177u,
            0x9CCFD8u, 0xC4A7E7u, 0xEBBCBAu, 0xE0DEF4u,
        },
    },
};

static const size_t kThemeCount = sizeof(kThemes) / sizeof(kThemes[0]);

static bool is_ascii_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static void trim_slice(const char **start, size_t *len)
{
    const char *s = *start;
    size_t n = *len;
    while (n > 0 && is_ascii_ws(s[0])) {
        s++;
        n--;
    }
    while (n > 0 && is_ascii_ws(s[n - 1])) {
        n--;
    }
    *start = s;
    *len = n;
}

static bool slice_ieq(const char *s, size_t len, const char *lit)
{
    size_t lit_len = strlen(lit);
    if (len != lit_len) {
        return false;
    }
    return strncasecmp(s, lit, len) == 0;
}

static void strip_inline_comment(const char *s, size_t *len)
{
    size_t n = *len;
    bool in_single = false;
    bool in_double = false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\'' && !in_double) {
            in_single = !in_single;
        } else if (c == '"' && !in_single) {
            in_double = !in_double;
        } else if (!in_single && !in_double && (c == '#' || c == ';')) {
            /* Require preceding whitespace so values like "#181A1F" stay intact */
            if (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t')) {
                *len = i;
                return;
            }
        }
    }
}

static void strip_matching_quotes(const char **start, size_t *len)
{
    if (*len >= 2) {
        char first = (*start)[0];
        char last = (*start)[*len - 1];
        if ((first == '"' && last == '"') || (first == '\'' && last == '\'')) {
            *start += 1;
            *len -= 2;
        }
    }
}

static bool parse_bool(const char *s, size_t len, bool *out)
{
    if (slice_ieq(s, len, "true") || slice_ieq(s, len, "yes") || slice_ieq(s, len, "1")) {
        *out = true;
        return true;
    }
    if (slice_ieq(s, len, "false") || slice_ieq(s, len, "no") || slice_ieq(s, len, "0")) {
        *out = false;
        return true;
    }
    return false;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static bool parse_hex_color(const char *s, size_t len, uint32_t *out)
{
    if (len != 7 || s[0] != '#') {
        return false;
    }
    uint32_t rgb = 0;
    for (size_t i = 1; i < 7; i++) {
        int d = hex_digit(s[i]);
        if (d < 0) {
            return false;
        }
        rgb = (rgb << 4) | (uint32_t)d;
    }
    *out = rgb;
    return true;
}

static bool parse_clamped_int(const char *s, size_t len, int min_v, int max_v, int *out)
{
    if (len == 0 || len >= 64) {
        return false;
    }
    char buf[64];
    memcpy(buf, s, len);
    buf[len] = '\0';

    errno = 0;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf || *end != '\0') {
        return false;
    }
    if (errno == ERANGE) {
        v = (buf[0] == '-') ? (long)min_v : (long)max_v;
    }
    if (v < (long)min_v) {
        v = (long)min_v;
    } else if (v > (long)max_v) {
        v = (long)max_v;
    }
    *out = (int)v;
    return true;
}

static bool parse_clamped_float(const char *s, size_t len, float min_v, float max_v, float *out)
{
    if (len == 0 || len >= 64) {
        return false;
    }
    char buf[64];
    memcpy(buf, s, len);
    buf[len] = '\0';

    errno = 0;
    char *end = NULL;
    float v = strtof(buf, &end);
    if (end == buf || *end != '\0') {
        return false;
    }
    if (errno == ERANGE && isinf(v)) {
        v = signbit(v) ? min_v : max_v;
    } else if (!isfinite(v)) {
        return false;
    }
    if (v < min_v) {
        v = min_v;
    } else if (v > max_v) {
        v = max_v;
    }
    *out = v;
    return true;
}

static bool parse_palette_index(const char *key, size_t key_len, int *out_idx)
{
    static const char kPrefix[] = "color";
    const size_t prefix_len = sizeof(kPrefix) - 1u;
    if (key_len <= prefix_len || key_len > prefix_len + 2u) {
        return false;
    }
    if (strncasecmp(key, kPrefix, prefix_len) != 0) {
        return false;
    }
    int idx = 0;
    for (size_t i = prefix_len; i < key_len; i++) {
        if (!isdigit((unsigned char)key[i])) {
            return false;
        }
        idx = idx * 10 + (key[i] - '0');
    }
    if (idx < 0 || idx > 15) {
        return false;
    }
    *out_idx = idx;
    return true;
}

static bool parse_cursor_style(const char *s, size_t len, int *out)
{
    if (slice_ieq(s, len, "block")) {
        *out = TERM_CFG_CURSOR_BLOCK;
        return true;
    }
    if (slice_ieq(s, len, "underline")) {
        *out = TERM_CFG_CURSOR_UNDERLINE;
        return true;
    }
    if (slice_ieq(s, len, "bar")) {
        *out = TERM_CFG_CURSOR_BAR;
        return true;
    }
    return parse_clamped_int(s, len, TERM_CFG_CURSOR_BLOCK, TERM_CFG_CURSOR_BAR, out);
}

bool config_apply_theme(TerminalAppConfig *cfg, const char *theme_name)
{
    if (!cfg || !theme_name || theme_name[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < kThemeCount; i++) {
        if (strcasecmp(theme_name, kThemes[i].name) == 0) {
            const TermThemePreset *t = &kThemes[i];
            snprintf(cfg->theme, sizeof(cfg->theme), "%s", t->name);
            cfg->bg = t->bg;
            cfg->fg = t->fg;
            cfg->cursor = t->cursor;
            cfg->selection = t->selection;
            cfg->accent = t->accent;
            cfg->tab_bg = t->tab_bg;
            cfg->tab_active_bg = t->tab_active_bg;
            cfg->pane_border = t->pane_border;
            cfg->pane_active_border = t->pane_active_border;
            memcpy(cfg->palette, t->palette, sizeof(cfg->palette));
            return true;
        }
    }
    return false;
}

void config_init_defaults(TerminalAppConfig *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->font_size = TERM_CFG_DEFAULT_FONT_SIZE;
    cfg->scrollback_lines = TERM_CFG_DEFAULT_SCROLLBACK;
    cfg->padding_x = TERM_CFG_DEFAULT_PADDING_X;
    cfg->padding_y = TERM_CFG_DEFAULT_PADDING_Y;
    cfg->cursor_style = TERM_CFG_CURSOR_BLOCK;
    cfg->cursor_blink = false;
    cfg->bidi_enabled = true;
    cfg->ligatures = true;
    cfg->confirm_multiline_paste = true;
    cfg->osc52_write = true;
    cfg->osc52_read = false;
    cfg->shell_integration = true;
    cfg->confirm_close_running = true;
    cfg->bold_is_bright = false;
    cfg->opacity = TERM_CFG_DEFAULT_OPACITY;
    (void)config_apply_theme(cfg, TERM_CFG_DEFAULT_THEME);
}

static void apply_kv(TerminalAppConfig *cfg,
                     const char *key,
                     size_t key_len,
                     const char *val,
                     size_t val_len)
{
    if (slice_ieq(key, key_len, "font_path")) {
        strip_matching_quotes(&val, &val_len);
        if (val_len < sizeof(cfg->font_path)) {
            memcpy(cfg->font_path, val, val_len);
            cfg->font_path[val_len] = '\0';
        }
        return;
    }
    if (slice_ieq(key, key_len, "shell")) {
        strip_matching_quotes(&val, &val_len);
        if (val_len < sizeof(cfg->shell)) {
            memcpy(cfg->shell, val, val_len);
            cfg->shell[val_len] = '\0';
        }
        return;
    }
    if (slice_ieq(key, key_len, "theme")) {
        strip_matching_quotes(&val, &val_len);
        if (val_len > 0 && val_len < sizeof(cfg->theme)) {
            char name[sizeof(cfg->theme)];
            memcpy(name, val, val_len);
            name[val_len] = '\0';
            (void)config_apply_theme(cfg, name);
        }
        return;
    }
    if (slice_ieq(key, key_len, "font_size")) {
        (void)parse_clamped_float(val, val_len,
                                  TERM_CFG_MIN_FONT_SIZE,
                                  TERM_CFG_MAX_FONT_SIZE,
                                  &cfg->font_size);
        return;
    }
    if (slice_ieq(key, key_len, "scrollback_lines")) {
        (void)parse_clamped_int(val, val_len,
                                TERM_CFG_MIN_SCROLLBACK,
                                TERM_CFG_MAX_SCROLLBACK,
                                &cfg->scrollback_lines);
        return;
    }
    if (slice_ieq(key, key_len, "padding_x")) {
        (void)parse_clamped_int(val, val_len,
                                TERM_CFG_MIN_PADDING,
                                TERM_CFG_MAX_PADDING,
                                &cfg->padding_x);
        return;
    }
    if (slice_ieq(key, key_len, "padding_y")) {
        (void)parse_clamped_int(val, val_len,
                                TERM_CFG_MIN_PADDING,
                                TERM_CFG_MAX_PADDING,
                                &cfg->padding_y);
        return;
    }
    if (slice_ieq(key, key_len, "cursor_style")) {
        (void)parse_cursor_style(val, val_len, &cfg->cursor_style);
        return;
    }
    if (slice_ieq(key, key_len, "cursor_blink")) {
        (void)parse_bool(val, val_len, &cfg->cursor_blink);
        return;
    }
    if (slice_ieq(key, key_len, "bidi_enabled")) {
        (void)parse_bool(val, val_len, &cfg->bidi_enabled);
        return;
    }
    if (slice_ieq(key, key_len, "ligatures")) {
        (void)parse_bool(val, val_len, &cfg->ligatures);
        return;
    }
    if (slice_ieq(key, key_len, "confirm_multiline_paste")) {
        (void)parse_bool(val, val_len, &cfg->confirm_multiline_paste);
        return;
    }
    if (slice_ieq(key, key_len, "osc52_write")) {
        (void)parse_bool(val, val_len, &cfg->osc52_write);
        return;
    }
    if (slice_ieq(key, key_len, "osc52_read")) {
        (void)parse_bool(val, val_len, &cfg->osc52_read);
        return;
    }
    if (slice_ieq(key, key_len, "shell_integration")) {
        (void)parse_bool(val, val_len, &cfg->shell_integration);
        return;
    }
    if (slice_ieq(key, key_len, "confirm_close_running")) {
        (void)parse_bool(val, val_len, &cfg->confirm_close_running);
        return;
    }
    if (slice_ieq(key, key_len, "bold_is_bright")) {
        (void)parse_bool(val, val_len, &cfg->bold_is_bright);
        return;
    }
    if (slice_ieq(key, key_len, "opacity")) {
        (void)parse_clamped_float(val, val_len,
                                  TERM_CFG_MIN_OPACITY,
                                  TERM_CFG_MAX_OPACITY,
                                  &cfg->opacity);
        return;
    }

    uint32_t color = 0;
    if (slice_ieq(key, key_len, "background") || slice_ieq(key, key_len, "bg")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->bg = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "foreground") || slice_ieq(key, key_len, "fg")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->fg = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "cursor")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->cursor = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "selection")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->selection = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "accent")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->accent = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "tab_bg")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->tab_bg = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "tab_active_bg")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->tab_active_bg = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "pane_border")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->pane_border = color;
        }
        return;
    }
    if (slice_ieq(key, key_len, "pane_active_border")) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->pane_active_border = color;
        }
        return;
    }

    int pal_idx = -1;
    if (parse_palette_index(key, key_len, &pal_idx)) {
        if (parse_hex_color(val, val_len, &color)) {
            cfg->palette[pal_idx] = color;
        }
        return;
    }

    /* Unknown keys are silently ignored */
}

bool config_parse_string(TerminalAppConfig *cfg, const char *text)
{
    if (!cfg || !text) {
        return false;
    }

    const char *p = text;
    while (*p != '\0') {
        const char *line = p;
        const char *nl = strchr(p, '\n');
        size_t line_len = nl ? (size_t)(nl - p) : strlen(p);
        p = nl ? nl + 1 : p + line_len;

        trim_slice(&line, &line_len);
        if (line_len == 0 || line[0] == '#' || line[0] == ';') {
            continue;
        }

        if (line[0] == '[') {
            /* Section header: validate closing ']' and ignore section name */
            const char *close = memchr(line, ']', line_len);
            if (!close) {
                continue;
            }
            continue;
        }

        const char *eq = memchr(line, '=', line_len);
        if (!eq) {
            continue;
        }

        const char *key = line;
        size_t key_len = (size_t)(eq - line);
        const char *val = eq + 1;
        size_t val_len = line_len - key_len - 1u;

        trim_slice(&key, &key_len);
        if (key_len == 0) {
            continue;
        }

        trim_slice(&val, &val_len);
        strip_inline_comment(val, &val_len);
        trim_slice(&val, &val_len);

        apply_kv(cfg, key, key_len, val, val_len);
    }

    return true;
}

bool config_load_file(TerminalAppConfig *cfg, const char *path)
{
    if (!cfg || !path || path[0] == '\0') {
        return false;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }

    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(fp);
        return false;
    }
    if (st.st_size < 0 || (uint64_t)st.st_size > TERM_CFG_MAX_FILE_BYTES) {
        fclose(fp);
        return false;
    }

    size_t file_size = (size_t)st.st_size;
    char *buf = malloc(file_size + 1u);
    if (!buf) {
        fclose(fp);
        return false;
    }

    size_t nread = 0;
    if (file_size > 0) {
        nread = fread(buf, 1u, file_size, fp);
        if (ferror(fp)) {
            free(buf);
            fclose(fp);
            return false;
        }
    }
    buf[nread] = '\0';
    fclose(fp);

    bool ok = config_parse_string(cfg, buf);
    free(buf);
    return ok;
}

bool config_load_default(TerminalAppConfig *cfg, char *out_path, size_t out_path_cap)
{
    if (!cfg) {
        return false;
    }
    config_init_defaults(cfg);

    if (out_path && out_path_cap > 0) {
        out_path[0] = '\0';
    }

    char path_buf[TERM_CFG_MAX_PATH_BYTES];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    int written = -1;

    if (xdg && xdg[0] != '\0') {
        written = snprintf(path_buf, sizeof(path_buf), "%s/terminal/config.ini", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || home[0] == '\0') {
            return true;
        }
        written = snprintf(path_buf, sizeof(path_buf), "%s/.config/terminal/config.ini", home);
    }

    if (written < 0 || (size_t)written >= sizeof(path_buf)) {
        return false;
    }

    if (out_path && out_path_cap > 0) {
        int out_n = snprintf(out_path, out_path_cap, "%s", path_buf);
        if (out_n < 0) {
            out_path[0] = '\0';
        }
    }

    struct stat st;
    if (stat(path_buf, &st) != 0) {
        if (errno == ENOENT) {
            return true;
        }
        return false;
    }

    return config_load_file(cfg, path_buf);
}

bool config_write_example(const char *path)
{
    if (!path || path[0] == '\0') {
        return false;
    }

    static const char kExample[] =
        "# Terminal configuration file (~/.config/terminal/config.ini)\n"
        "# Lines starting with '#' or ';' are comments.\n"
        "# Press Ctrl+Shift+R in the terminal to reload this file.\n"
        "\n"
        "[general]\n"
        "# Optional shell override (empty = /bin/bash)\n"
        "# shell = /bin/bash\n"
        "\n"
        "# Scrollback buffer lines (0..100000)\n"
        "scrollback_lines = 10000\n"
        "\n"
        "# Enable BiDi reordering and shaping for Persian/Arabic text\n"
        "bidi_enabled = true\n"
        "\n"
        "# Enable programming font ligatures (e.g. ->, =>, !==)\n"
        "ligatures = true\n"
        "\n"
        "# Confirm multi-line paste when bracketed paste mode is off\n"
        "confirm_multiline_paste = true\n"
        "\n"
        "# Allow OSC 52 clipboard writes (read defaults to false for security)\n"
        "osc52_write = true\n"
        "osc52_read = false\n"
        "\n"
        "# Enable Bash shell integration (OSC 133 prompt marks / OSC 7 cwd)\n"
        "shell_integration = true\n"
        "\n"
        "# Warn before closing a pane or window while a command is running\n"
        "confirm_close_running = true\n"
        "\n"
        "# Render bold ANSI colors 0..7 using their bright 8..15 palette entries\n"
        "bold_is_bright = false\n"
        "\n"
        "[appearance]\n"
        "# Optional monospace font file path override (empty = auto-discover)\n"
        "# font_path = /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf\n"
        "\n"
        "# Font size in points (6.0..72.0)\n"
        "font_size = 15.0\n"
        "\n"
        "# Window opacity (0.25..1.0)\n"
        "opacity = 1.0\n"
        "\n"
        "# Window padding in pixels (0..64)\n"
        "padding_x = 8\n"
        "padding_y = 6\n"
        "\n"
        "# Cursor style: 0 (block), 1 (underline), 2 (bar)\n"
        "cursor_style = 0\n"
        "cursor_blink = false\n"
        "\n"
        "[colors]\n"
        "# Built-in themes: charcoal, dracula, gruvbox, tokyo-night, light,\n"
        "#   catppuccin-mocha, nord, one-dark, solarized-dark, rose-pine\n"
        "theme = charcoal\n"
        "\n"
        "# Optional per-color hex overrides (#RRGGBB) applied on top of theme:\n"
        "# background = #181A1F\n"
        "# foreground = #D8DEE9\n"
        "# cursor = #5E81AC\n"
        "# selection = #365273\n"
        "# accent = #61AFEF\n"
        "# tab_bg = #121418\n"
        "# tab_active_bg = #1E222A\n"
        "# pane_border = #2C313A\n"
        "# pane_active_border = #5E81AC\n"
        "# color0 = #282C34\n"
        "# color1 = #E06C75\n"
        "# color2 = #98C379\n"
        "# color3 = #E5C07B\n"
        "# color4 = #61AFEF\n"
        "# color5 = #C678DD\n"
        "# color6 = #56B6C2\n"
        "# color7 = #ABB2BF\n"
        "# color8 = #5C6370\n"
        "# color9 = #EC8790\n"
        "# color10 = #AFD395\n"
        "# color11 = #F0D197\n"
        "# color12 = #7EC1F6\n"
        "# color13 = #D694E8\n"
        "# color14 = #73CAD4\n"
        "# color15 = #E6ECF5\n";

    FILE *fp = fopen(path, "w");
    if (!fp) {
        return false;
    }
    const size_t len = sizeof(kExample) - 1u;
    size_t written = fwrite(kExample, 1u, len, fp);
    bool err = (written != len) || ferror(fp) != 0;
    if (fclose(fp) != 0) {
        err = true;
    }
    return !err;
}
