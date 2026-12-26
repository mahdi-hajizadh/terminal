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
    {
        .name = "kanagawa",
        .bg = 0x1F1F28u,
        .fg = 0xDCD7BAu,
        .cursor = 0xC8C093u,
        .selection = 0x2D4F67u,
        .accent = 0x7E9CD8u,
        .tab_bg = 0x16161Du,
        .tab_active_bg = 0x2A2A37u,
        .pane_border = 0x363646u,
        .pane_active_border = 0x7E9CD8u,
        .palette = {
            0x16161Du, 0xC34043u, 0x76946Au, 0xC0A36Eu,
            0x7E9CD8u, 0x957FB8u, 0x6A9589u, 0xC8C093u,
            0x727169u, 0xE82424u, 0x98BB6Cu, 0xE6C384u,
            0x7FB4CAu, 0x938AA9u, 0x7AA89Fu, 0xDCD7BAu,
        },
    },
    {
        .name = "everforest",
        .bg = 0x2D353Bu,
        .fg = 0xD3C6AAu,
        .cursor = 0xD3C6AAu,
        .selection = 0x475258u,
        .accent = 0xA7C080u,
        .tab_bg = 0x232A2Eu,
        .tab_active_bg = 0x343F44u,
        .pane_border = 0x475258u,
        .pane_active_border = 0xA7C080u,
        .palette = {
            0x475258u, 0xE67E80u, 0xA7C080u, 0xDBBC7Fu,
            0x7FBBB3u, 0xD699B6u, 0x83C092u, 0xD3C6AAu,
            0x859289u, 0xE67E80u, 0xA7C080u, 0xDBBC7Fu,
            0x7FBBB3u, 0xD699B6u, 0x83C092u, 0xD3C6AAu,
        },
    },
    {
        .name = "ayu-dark",
        .bg = 0x0B0E14u,
        .fg = 0xBFBDB6u,
        .cursor = 0xE6B450u,
        .selection = 0x273747u,
        .accent = 0x39BAE6u,
        .tab_bg = 0x07090Du,
        .tab_active_bg = 0x131721u,
        .pane_border = 0x1E2430u,
        .pane_active_border = 0xE6B450u,
        .palette = {
            0x11151Cu, 0xEA6C73u, 0x7FD962u, 0xF9AF4Fu,
            0x53BDFAu, 0xCDA1FAu, 0x90E1C6u, 0xC7C7C7u,
            0x686868u, 0xF07178u, 0xAAD94Cu, 0xFFB454u,
            0x59C2FFu, 0xD2A6FFu, 0x95E6CBu, 0xFFFFFFu,
        },
    },
    {
        .name = "monokai-pro",
        .bg = 0x2D2A2Eu,
        .fg = 0xFCFCFAu,
        .cursor = 0xFCFCFAu,
        .selection = 0x403E41u,
        .accent = 0xFFD866u,
        .tab_bg = 0x221F22u,
        .tab_active_bg = 0x363337u,
        .pane_border = 0x49464Au,
        .pane_active_border = 0xFFD866u,
        .palette = {
            0x403E41u, 0xFF6188u, 0xA9DC76u, 0xFFD866u,
            0xFC9867u, 0xAB9DF2u, 0x78DCE8u, 0xFCFCFAu,
            0x727072u, 0xFF6188u, 0xA9DC76u, 0xFFD866u,
            0xFC9867u, 0xAB9DF2u, 0x78DCE8u, 0xFCFCFAu,
        },
    },
    {
        .name = "github-dark",
        .bg = 0x0D1117u,
        .fg = 0xC9D1D9u,
        .cursor = 0x58A6FFu,
        .selection = 0x1F6FEBu,
        .accent = 0x58A6FFu,
        .tab_bg = 0x090C10u,
        .tab_active_bg = 0x161B22u,
        .pane_border = 0x30363Du,
        .pane_active_border = 0x58A6FFu,
        .palette = {
            0x484F58u, 0xFF7B72u, 0x3FB950u, 0xD29922u,
            0x58A6FFu, 0xBC8CFFu, 0x39C5CFu, 0xB1BAC4u,
            0x6E7681u, 0xFFA198u, 0x56D364u, 0xE3B341u,
            0x79C0FFu, 0xD2A8FFu, 0x56D4DDu, 0xFFFFFFu,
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

static bool parse_tab_bar_style(const char *s, size_t len, int *out)
{
    if (slice_ieq(s, len, "auto")) {
        *out = TERM_TAB_BAR_AUTO;
        return true;
    }
    if (slice_ieq(s, len, "always")) {
        *out = TERM_TAB_BAR_ALWAYS;
        return true;
    }
    if (slice_ieq(s, len, "never")) {
        *out = TERM_TAB_BAR_NEVER;
        return true;
    }
    return parse_clamped_int(s, len, TERM_TAB_BAR_AUTO, TERM_TAB_BAR_NEVER, out);
}

static bool parse_keybind_mod(const char *s, size_t len, uint8_t *out_bit)
{
    if (slice_ieq(s, len, "ctrl") || slice_ieq(s, len, "control")) {
        *out_bit = (uint8_t)TERM_MOD_CTRL;
        return true;
    }
    if (slice_ieq(s, len, "shift")) {
        *out_bit = (uint8_t)TERM_MOD_SHIFT;
        return true;
    }
    if (slice_ieq(s, len, "alt") || slice_ieq(s, len, "opt") || slice_ieq(s, len, "option")) {
        *out_bit = (uint8_t)TERM_MOD_ALT;
        return true;
    }
    if (slice_ieq(s, len, "super") || slice_ieq(s, len, "cmd") ||
        slice_ieq(s, len, "command") || slice_ieq(s, len, "meta") ||
        slice_ieq(s, len, "win") || slice_ieq(s, len, "gui")) {
        *out_bit = (uint8_t)TERM_MOD_SUPER;
        return true;
    }
    return false;
}

static bool normalize_key_name(const char *s, size_t len, char *out, size_t out_cap)
{
    trim_slice(&s, &len);
    if (len == 0 || out_cap == 0) {
        return false;
    }

    const char *canonical = NULL;
    if (slice_ieq(s, len, "esc") || slice_ieq(s, len, "escape")) {
        canonical = "escape";
    } else if (slice_ieq(s, len, "return") || slice_ieq(s, len, "enter")) {
        canonical = "enter";
    } else if (slice_ieq(s, len, "pgup") || slice_ieq(s, len, "page_up") ||
               slice_ieq(s, len, "pageup") || slice_ieq(s, len, "prior")) {
        canonical = "pageup";
    } else if (slice_ieq(s, len, "pgdn") || slice_ieq(s, len, "page_down") ||
               slice_ieq(s, len, "pagedown") || slice_ieq(s, len, "next")) {
        canonical = "pagedown";
    } else if (slice_ieq(s, len, "equal") || slice_ieq(s, len, "equals")) {
        canonical = "=";
    } else if (slice_ieq(s, len, "minus") || slice_ieq(s, len, "dash")) {
        canonical = "-";
    } else if (slice_ieq(s, len, "plus")) {
        canonical = "+";
    } else if (slice_ieq(s, len, "arrow_left")) {
        canonical = "left";
    } else if (slice_ieq(s, len, "arrow_right")) {
        canonical = "right";
    } else if (slice_ieq(s, len, "arrow_up")) {
        canonical = "up";
    } else if (slice_ieq(s, len, "arrow_down")) {
        canonical = "down";
    }

    if (canonical) {
        size_t clen = strlen(canonical);
        if (clen >= out_cap) {
            return false;
        }
        memcpy(out, canonical, clen + 1u);
        return true;
    }

    if (len >= out_cap) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21u || c > 0x7Eu) {
            return false;
        }
        out[i] = (char)tolower(c);
    }
    out[len] = '\0';
    return true;
}

static bool parse_keybind_action(const char *s, size_t len, TermKeybindAction *out)
{
    static const struct {
        const char *name;
        TermKeybindAction action;
    } kActions[] = {
        { "new_tab",          TERM_KB_NEW_TAB },
        { "close_pane",       TERM_KB_CLOSE_PANE },
        { "split_right",      TERM_KB_SPLIT_RIGHT },
        { "split_down",       TERM_KB_SPLIT_DOWN },
        { "next_tab",         TERM_KB_NEXT_TAB },
        { "prev_tab",         TERM_KB_PREV_TAB },
        { "previous_tab",     TERM_KB_PREV_TAB },
        { "focus_left",       TERM_KB_FOCUS_LEFT },
        { "focus_right",      TERM_KB_FOCUS_RIGHT },
        { "focus_up",         TERM_KB_FOCUS_UP },
        { "focus_down",       TERM_KB_FOCUS_DOWN },
        { "copy",             TERM_KB_COPY },
        { "paste",            TERM_KB_PASTE },
        { "search",           TERM_KB_SEARCH },
        { "prompt_prev",      TERM_KB_PROMPT_PREV },
        { "prompt_next",      TERM_KB_PROMPT_NEXT },
        { "zoom_in",          TERM_KB_ZOOM_IN },
        { "zoom_out",         TERM_KB_ZOOM_OUT },
        { "zoom_reset",       TERM_KB_ZOOM_RESET },
        { "zoom_pane",        TERM_KB_ZOOM_PANE },
        { "new_window",       TERM_KB_NEW_WINDOW },
        { "reload_config",    TERM_KB_RELOAD_CONFIG },
        { "toggle_inspector", TERM_KB_TOGGLE_INSPECTOR },
        { "inspector",        TERM_KB_TOGGLE_INSPECTOR },
        { "cycle_theme",      TERM_KB_CYCLE_THEME },
        { "clear_scrollback", TERM_KB_CLEAR_SCROLLBACK },
        { "reset_terminal",   TERM_KB_RESET_TERMINAL },
        { "noop",             TERM_KB_NOOP },
        { "unbind",           TERM_KB_NOOP },
        { "ignore",           TERM_KB_NOOP },
    };

    for (size_t i = 0; i < sizeof(kActions) / sizeof(kActions[0]); i++) {
        if (slice_ieq(s, len, kActions[i].name)) {
            *out = kActions[i].action;
            return true;
        }
    }
    return false;
}

static bool parse_keybind(const char *val, size_t val_len, TermKeybind *out)
{
    strip_matching_quotes(&val, &val_len);
    trim_slice(&val, &val_len);
    if (val_len == 0) {
        return false;
    }

    /* Split on the LAST '=' so bindings like "ctrl+==zoom_in" parse cleanly. */
    const char *sep = NULL;
    for (size_t i = val_len; i > 0; i--) {
        if (val[i - 1u] == '=') {
            sep = &val[i - 1u];
            break;
        }
    }
    if (!sep) {
        return false;
    }

    const char *lhs = val;
    size_t lhs_len = (size_t)(sep - val);
    const char *rhs = sep + 1;
    size_t rhs_len = val_len - lhs_len - 1u;
    trim_slice(&lhs, &lhs_len);
    trim_slice(&rhs, &rhs_len);
    if (lhs_len == 0 || rhs_len == 0) {
        return false;
    }

    TermKeybindAction action = TERM_KB_NONE;
    if (!parse_keybind_action(rhs, rhs_len, &action)) {
        return false;
    }

    /* Special-case trailing "++" (e.g. "ctrl++=zoom_in") or bare "+" */
    const char *key_tok = NULL;
    size_t key_tok_len = 0;
    const char *mods_slice = lhs;
    size_t mods_len = 0;
    bool has_mods = false;

    if (lhs_len == 1u && lhs[0] == '+') {
        key_tok = "+";
        key_tok_len = 1u;
    } else if (lhs_len >= 2u && lhs[lhs_len - 1u] == '+' && lhs[lhs_len - 2u] == '+') {
        key_tok = "+";
        key_tok_len = 1u;
        mods_len = lhs_len - 2u;
        has_mods = true;
    } else {
        const char *last_plus = NULL;
        for (size_t i = lhs_len; i > 0; i--) {
            if (lhs[i - 1u] == '+') {
                last_plus = &lhs[i - 1u];
                break;
            }
        }
        if (last_plus) {
            mods_len = (size_t)(last_plus - lhs);
            has_mods = true;
            key_tok = last_plus + 1;
            key_tok_len = lhs_len - mods_len - 1u;
        } else {
            key_tok = lhs;
            key_tok_len = lhs_len;
        }
    }

    uint8_t mods = 0;
    if (has_mods) {
        if (mods_len == 0 || mods_slice[mods_len - 1u] == '+') {
            return false;
        }
        size_t pos = 0;
        while (pos < mods_len) {
            const char *tok = mods_slice + pos;
            const char *plus = memchr(tok, '+', mods_len - pos);
            size_t tok_len = plus ? (size_t)(plus - tok) : (mods_len - pos);
            trim_slice(&tok, &tok_len);
            if (tok_len == 0) {
                return false;
            }
            uint8_t bit = 0;
            if (!parse_keybind_mod(tok, tok_len, &bit)) {
                return false;
            }
            mods |= bit;
            pos = plus ? (size_t)(plus - mods_slice) + 1u : mods_len;
        }
    }

    trim_slice(&key_tok, &key_tok_len);
    uint8_t dummy_mod = 0;
    if (key_tok_len == 0 || parse_keybind_mod(key_tok, key_tok_len, &dummy_mod)) {
        return false;
    }

    char norm_key[sizeof(out->key)];
    if (!normalize_key_name(key_tok, key_tok_len, norm_key, sizeof(norm_key))) {
        return false;
    }

    out->mods = mods;
    memcpy(out->key, norm_key, sizeof(out->key));
    out->action = action;
    return true;
}

static const char *keybind_action_name(TermKeybindAction action)
{
    switch (action) {
    case TERM_KB_NEW_TAB:          return "new_tab";
    case TERM_KB_CLOSE_PANE:       return "close_pane";
    case TERM_KB_SPLIT_RIGHT:      return "split_right";
    case TERM_KB_SPLIT_DOWN:       return "split_down";
    case TERM_KB_NEXT_TAB:         return "next_tab";
    case TERM_KB_PREV_TAB:         return "prev_tab";
    case TERM_KB_FOCUS_LEFT:       return "focus_left";
    case TERM_KB_FOCUS_RIGHT:      return "focus_right";
    case TERM_KB_FOCUS_UP:         return "focus_up";
    case TERM_KB_FOCUS_DOWN:       return "focus_down";
    case TERM_KB_COPY:             return "copy";
    case TERM_KB_PASTE:            return "paste";
    case TERM_KB_SEARCH:           return "search";
    case TERM_KB_PROMPT_PREV:      return "prompt_prev";
    case TERM_KB_PROMPT_NEXT:      return "prompt_next";
    case TERM_KB_ZOOM_IN:          return "zoom_in";
    case TERM_KB_ZOOM_OUT:         return "zoom_out";
    case TERM_KB_ZOOM_RESET:       return "zoom_reset";
    case TERM_KB_ZOOM_PANE:        return "zoom_pane";
    case TERM_KB_NEW_WINDOW:       return "new_window";
    case TERM_KB_RELOAD_CONFIG:    return "reload_config";
    case TERM_KB_TOGGLE_INSPECTOR: return "toggle_inspector";
    case TERM_KB_CYCLE_THEME:      return "cycle_theme";
    case TERM_KB_CLEAR_SCROLLBACK: return "clear_scrollback";
    case TERM_KB_RESET_TERMINAL:   return "reset_terminal";
    case TERM_KB_NOOP:             return "noop";
    case TERM_KB_NONE:
    default:
        return NULL;
    }
}

static const char *cursor_style_name(int style)
{
    switch (style) {
    case TERM_CFG_CURSOR_UNDERLINE: return "underline";
    case TERM_CFG_CURSOR_BAR:       return "bar";
    case TERM_CFG_CURSOR_BLOCK:
    default:                        return "block";
    }
}

static const char *tab_bar_style_name(int style)
{
    switch (style) {
    case TERM_TAB_BAR_ALWAYS: return "always";
    case TERM_TAB_BAR_NEVER:  return "never";
    case TERM_TAB_BAR_AUTO:
    default:                  return "auto";
    }
}

static void print_ini_string(FILE *out, const char *key, const char *val)
{
    if (!val || val[0] == '\0') {
        return;
    }
    bool needs_quote = false;
    bool has_double = false;
    for (const char *p = val; *p != '\0'; p++) {
        if (*p == '"') {
            has_double = true;
            needs_quote = true;
        } else if (*p == '\'' || *p == ' ' || *p == '\t' || *p == '#' || *p == ';') {
            needs_quote = true;
        }
    }
    if (needs_quote) {
        char q = has_double ? '\'' : '"';
        fprintf(out, "%s = %c%s%c\n", key, q, val, q);
    } else {
        fprintf(out, "%s = %s\n", key, val);
    }
}

void config_list_themes(FILE *out)
{
    if (!out) {
        return;
    }
    for (size_t i = 0; i < kThemeCount; i++) {
        fprintf(out, "%s\n", kThemes[i].name);
    }
}

void config_print_effective(const TerminalAppConfig *cfg, FILE *out)
{
    if (!cfg || !out) {
        return;
    }

    fprintf(out, "[general]\n");
    print_ini_string(out, "shell", cfg->shell);
    fprintf(out, "scrollback_lines = %d\n", cfg->scrollback_lines);
    fprintf(out, "bidi_enabled = %s\n", cfg->bidi_enabled ? "true" : "false");
    fprintf(out, "ligatures = %s\n", cfg->ligatures ? "true" : "false");
    fprintf(out, "confirm_multiline_paste = %s\n",
            cfg->confirm_multiline_paste ? "true" : "false");
    fprintf(out, "osc52_write = %s\n", cfg->osc52_write ? "true" : "false");
    fprintf(out, "osc52_read = %s\n", cfg->osc52_read ? "true" : "false");
    fprintf(out, "shell_integration = %s\n", cfg->shell_integration ? "true" : "false");
    fprintf(out, "cli_toolkit = %s\n", cfg->cli_toolkit ? "true" : "false");
    fprintf(out, "confirm_close_running = %s\n",
            cfg->confirm_close_running ? "true" : "false");
    fprintf(out, "desktop_notifications = %s\n",
            cfg->desktop_notifications ? "true" : "false");
    fprintf(out, "detect_urls = %s\n", cfg->detect_urls ? "true" : "false");
    fprintf(out, "bold_is_bright = %s\n", cfg->bold_is_bright ? "true" : "false");
    fprintf(out, "bell_visual = %s\n", cfg->bell_visual ? "true" : "false");

    fprintf(out, "\n[appearance]\n");
    print_ini_string(out, "font_path", cfg->font_path);
    fprintf(out, "font_size = %.6g\n", (double)cfg->font_size);
    fprintf(out, "color_emoji = %s\n", cfg->color_emoji ? "true" : "false");
    fprintf(out, "window_width = %d\n", cfg->window_width);
    fprintf(out, "window_height = %d\n", cfg->window_height);
    fprintf(out, "tab_bar_style = %s\n", tab_bar_style_name(cfg->tab_bar_style));
    fprintf(out, "integrated_titlebar = %s\n",
            cfg->integrated_titlebar ? "true" : "false");
    fprintf(out, "smooth_cursor = %s\n", cfg->smooth_cursor ? "true" : "false");
    fprintf(out, "smooth_scroll = %s\n", cfg->smooth_scroll ? "true" : "false");
    fprintf(out, "inactive_pane_dim = %.6g\n", (double)cfg->inactive_pane_dim);
    fprintf(out, "opacity = %.6g\n", (double)cfg->opacity);
    fprintf(out, "padding_x = %d\n", cfg->padding_x);
    fprintf(out, "padding_y = %d\n", cfg->padding_y);
    fprintf(out, "cursor_style = %s\n", cursor_style_name(cfg->cursor_style));
    fprintf(out, "cursor_blink = %s\n", cfg->cursor_blink ? "true" : "false");

    fprintf(out, "\n[keybinds]\n");
    int count = cfg->keybind_count;
    if (count > TERM_CFG_MAX_KEYBINDS) {
        count = TERM_CFG_MAX_KEYBINDS;
    }
    for (int i = 0; i < count; i++) {
        const TermKeybind *kb = &cfg->keybinds[i];
        const char *action = keybind_action_name(kb->action);
        if (!action || kb->key[0] == '\0') {
            continue;
        }
        fprintf(out, "keybind = ");
        if (kb->mods & TERM_MOD_CTRL)  fprintf(out, "ctrl+");
        if (kb->mods & TERM_MOD_SHIFT) fprintf(out, "shift+");
        if (kb->mods & TERM_MOD_ALT)   fprintf(out, "alt+");
        if (kb->mods & TERM_MOD_SUPER) fprintf(out, "super+");
        fprintf(out, "%s=%s\n", kb->key, action);
    }

    fprintf(out, "\n[colors]\n");
    print_ini_string(out, "theme", cfg->theme);
    fprintf(out, "background = #%06X\n", cfg->bg & 0xFFFFFFu);
    fprintf(out, "foreground = #%06X\n", cfg->fg & 0xFFFFFFu);
    fprintf(out, "cursor = #%06X\n", cfg->cursor & 0xFFFFFFu);
    fprintf(out, "selection = #%06X\n", cfg->selection & 0xFFFFFFu);
    fprintf(out, "accent = #%06X\n", cfg->accent & 0xFFFFFFu);
    fprintf(out, "tab_bg = #%06X\n", cfg->tab_bg & 0xFFFFFFu);
    fprintf(out, "tab_active_bg = #%06X\n", cfg->tab_active_bg & 0xFFFFFFu);
    fprintf(out, "pane_border = #%06X\n", cfg->pane_border & 0xFFFFFFu);
    fprintf(out, "pane_active_border = #%06X\n", cfg->pane_active_border & 0xFFFFFFu);
    for (int i = 0; i < 16; i++) {
        fprintf(out, "color%d = #%06X\n", i, cfg->palette[i] & 0xFFFFFFu);
    }
}

const char *config_next_theme_name(const char *current)
{
    if (!current || current[0] == '\0') {
        return kThemes[0].name;
    }
    for (size_t i = 0; i < kThemeCount; i++) {
        if (strcasecmp(current, kThemes[i].name) == 0) {
            return kThemes[(i + 1u) % kThemeCount].name;
        }
    }
    return kThemes[0].name;
}

TermKeybindAction config_match_keybind(const TerminalAppConfig *cfg,
                                       uint8_t mods,
                                       const char *key_name,
                                       bool *matched_out)
{
    if (matched_out) {
        *matched_out = false;
    }
    if (!cfg || !key_name || key_name[0] == '\0') {
        return TERM_KB_NONE;
    }

    char norm[sizeof(cfg->keybinds[0].key)];
    if (!normalize_key_name(key_name, strlen(key_name), norm, sizeof(norm))) {
        return TERM_KB_NONE;
    }

    int count = cfg->keybind_count;
    if (count > TERM_CFG_MAX_KEYBINDS) {
        count = TERM_CFG_MAX_KEYBINDS;
    }
    for (int i = count - 1; i >= 0; i--) {
        if (cfg->keybinds[i].mods == mods && strcmp(cfg->keybinds[i].key, norm) == 0) {
            if (matched_out) {
                *matched_out = true;
            }
            return cfg->keybinds[i].action;
        }
    }
    return TERM_KB_NONE;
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
    cfg->cli_toolkit = true;
    cfg->confirm_close_running = true;
    cfg->bold_is_bright = false;
    cfg->bell_visual = true;
    cfg->desktop_notifications = true;
    cfg->detect_urls = true;
    cfg->color_emoji = true;
    cfg->smooth_cursor = true;
    cfg->smooth_scroll = true;
    cfg->integrated_titlebar = true;
    cfg->tab_bar_style = TERM_TAB_BAR_AUTO;
    cfg->window_width = TERM_CFG_DEFAULT_WINDOW_WIDTH;
    cfg->window_height = TERM_CFG_DEFAULT_WINDOW_HEIGHT;
    cfg->opacity = TERM_CFG_DEFAULT_OPACITY;
    cfg->inactive_pane_dim = TERM_CFG_DEFAULT_INACTIVE_DIM;
    cfg->keybind_count = 0;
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
    if (slice_ieq(key, key_len, "cli_toolkit")) {
        (void)parse_bool(val, val_len, &cfg->cli_toolkit);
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
    if (slice_ieq(key, key_len, "bell_visual")) {
        (void)parse_bool(val, val_len, &cfg->bell_visual);
        return;
    }
    if (slice_ieq(key, key_len, "desktop_notifications")) {
        (void)parse_bool(val, val_len, &cfg->desktop_notifications);
        return;
    }
    if (slice_ieq(key, key_len, "detect_urls")) {
        (void)parse_bool(val, val_len, &cfg->detect_urls);
        return;
    }
    if (slice_ieq(key, key_len, "color_emoji")) {
        (void)parse_bool(val, val_len, &cfg->color_emoji);
        return;
    }
    if (slice_ieq(key, key_len, "smooth_cursor")) {
        (void)parse_bool(val, val_len, &cfg->smooth_cursor);
        return;
    }
    if (slice_ieq(key, key_len, "smooth_scroll")) {
        (void)parse_bool(val, val_len, &cfg->smooth_scroll);
        return;
    }
    if (slice_ieq(key, key_len, "integrated_titlebar")) {
        (void)parse_bool(val, val_len, &cfg->integrated_titlebar);
        return;
    }
    if (slice_ieq(key, key_len, "inactive_pane_dim")) {
        (void)parse_clamped_float(val, val_len,
                                  TERM_CFG_MIN_INACTIVE_DIM,
                                  TERM_CFG_MAX_INACTIVE_DIM,
                                  &cfg->inactive_pane_dim);
        return;
    }
    if (slice_ieq(key, key_len, "tab_bar_style")) {
        (void)parse_tab_bar_style(val, val_len, &cfg->tab_bar_style);
        return;
    }
    if (slice_ieq(key, key_len, "window_width")) {
        (void)parse_clamped_int(val, val_len,
                                TERM_CFG_MIN_WINDOW_WIDTH,
                                TERM_CFG_MAX_WINDOW_WIDTH,
                                &cfg->window_width);
        return;
    }
    if (slice_ieq(key, key_len, "window_height")) {
        (void)parse_clamped_int(val, val_len,
                                TERM_CFG_MIN_WINDOW_HEIGHT,
                                TERM_CFG_MAX_WINDOW_HEIGHT,
                                &cfg->window_height);
        return;
    }
    if (slice_ieq(key, key_len, "keybind")) {
        if (cfg->keybind_count < TERM_CFG_MAX_KEYBINDS) {
            TermKeybind kb;
            memset(&kb, 0, sizeof(kb));
            if (parse_keybind(val, val_len, &kb)) {
                cfg->keybinds[cfg->keybind_count++] = kb;
            }
        }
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
        "# Enable zero-config Modern CLI Toolkit integration (yazi, starship, eza, bat, zoxide, fzf)\n"
        "cli_toolkit = true\n"
        "\n"
        "# Warn before closing a pane or window while a command is running\n"
        "confirm_close_running = true\n"
        "\n"
        "# Render bold ANSI colors 0..7 using their bright 8..15 palette entries\n"
        "bold_is_bright = false\n"
        "\n"
        "# Flash pane subtly on terminal BEL (0x07)\n"
        "bell_visual = true\n"
        "\n"
        "# Allow OSC 9 / OSC 777 desktop notifications\n"
        "desktop_notifications = true\n"
        "\n"
        "# Auto-detect plain-text URLs (https://, http://, file://, mailto:)\n"
        "detect_urls = true\n"
        "\n"
        "[appearance]\n"
        "# Optional monospace font file path override (empty = auto-discover)\n"
        "# font_path = /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf\n"
        "\n"
        "# Font size in points (6.0..72.0)\n"
        "font_size = 15.0\n"
        "\n"
        "# Render emoji in full color using NotoColorEmoji\n"
        "color_emoji = true\n"
        "\n"
        "# Initial window dimensions in pixels (320..3840 x 200..2160)\n"
        "window_width = 1120\n"
        "window_height = 680\n"
        "\n"
        "# Tab bar visibility: auto (when >1 tab), always, or never\n"
        "tab_bar_style = auto\n"
        "\n"
        "# Unified macOS-style dark headerbar + tabs + traffic lights (false = OS native titlebar)\n"
        "integrated_titlebar = true\n"
        "\n"
        "# Smooth 120Hz cursor glide and sub-pixel momentum scrollback\n"
        "smooth_cursor = true\n"
        "smooth_scroll = true\n"
        "\n"
        "# Dim veil opacity over inactive split panes (0.0..0.6)\n"
        "inactive_pane_dim = 0.12\n"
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
        "[keybinds]\n"
        "# Ghostty-style custom keybindings: keybind = <mods>+<key>=<action>\n"
        "# Multiple keybind lines are allowed; later entries override earlier ones.\n"
        "# Modifiers: ctrl, shift, alt, super\n"
        "# Actions: new_tab, close_pane, split_right, split_down, next_tab, prev_tab,\n"
        "#   focus_left, focus_right, focus_up, focus_down, copy, paste, search,\n"
        "#   prompt_prev, prompt_next, zoom_in, zoom_out, zoom_reset, zoom_pane,\n"
        "#   new_window, reload_config, toggle_inspector, cycle_theme,\n"
        "#   clear_scrollback, reset_terminal, noop\n"
        "# Use noop to explicitly unbind a built-in shortcut:\n"
        "# keybind = ctrl+shift+t=new_tab\n"
        "# keybind = ctrl+shift+n=new_window\n"
        "# keybind = ctrl+shift+d=split_right\n"
        "# keybind = ctrl+shift+enter=zoom_pane\n"
        "# keybind = ctrl+shift+i=toggle_inspector\n"
        "# keybind = ctrl+alt+t=cycle_theme\n"
        "# keybind = ctrl+shift+w=noop\n"
        "\n"
        "[colors]\n"
        "# Built-in themes (15): charcoal, dracula, gruvbox, tokyo-night, light,\n"
        "#   catppuccin-mocha, nord, one-dark, solarized-dark, rose-pine,\n"
        "#   kanagawa, everforest, ayu-dark, monokai-pro, github-dark\n"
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
