#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Defaults and clamp bounds */
#define TERM_CFG_DEFAULT_FONT_SIZE 15.0f
#define TERM_CFG_MIN_FONT_SIZE 6.0f
#define TERM_CFG_MAX_FONT_SIZE 72.0f

#define TERM_CFG_DEFAULT_SCROLLBACK 10000
#define TERM_CFG_MIN_SCROLLBACK 0
#define TERM_CFG_MAX_SCROLLBACK 100000

#define TERM_CFG_DEFAULT_PADDING_X 8
#define TERM_CFG_DEFAULT_PADDING_Y 6
#define TERM_CFG_MIN_PADDING 0
#define TERM_CFG_MAX_PADDING 64

#define TERM_CFG_DEFAULT_OPACITY 1.0f
#define TERM_CFG_MIN_OPACITY 0.25f
#define TERM_CFG_MAX_OPACITY 1.0f

#define TERM_CFG_DEFAULT_INACTIVE_DIM 0.12f
#define TERM_CFG_MIN_INACTIVE_DIM 0.0f
#define TERM_CFG_MAX_INACTIVE_DIM 0.6f

#define TERM_CFG_CURSOR_BLOCK 0
#define TERM_CFG_CURSOR_UNDERLINE 1
#define TERM_CFG_CURSOR_BAR 2

#define TERM_TAB_BAR_AUTO 0
#define TERM_TAB_BAR_ALWAYS 1
#define TERM_TAB_BAR_NEVER 2

#define TERM_CFG_DEFAULT_WINDOW_WIDTH 1120
#define TERM_CFG_DEFAULT_WINDOW_HEIGHT 680
#define TERM_CFG_MIN_WINDOW_WIDTH 320
#define TERM_CFG_MAX_WINDOW_WIDTH 3840
#define TERM_CFG_MIN_WINDOW_HEIGHT 200
#define TERM_CFG_MAX_WINDOW_HEIGHT 2160

#define TERM_CFG_MAX_KEYBINDS 64

#define TERM_CFG_DEFAULT_THEME "charcoal"

typedef enum {
    TERM_MOD_CTRL  = (1u << 0),
    TERM_MOD_SHIFT = (1u << 1),
    TERM_MOD_ALT   = (1u << 2),
    TERM_MOD_SUPER = (1u << 3),
} TermKeybindMod;

typedef enum {
    TERM_KB_NONE = 0,
    TERM_KB_NEW_TAB,
    TERM_KB_CLOSE_PANE,
    TERM_KB_SPLIT_RIGHT,
    TERM_KB_SPLIT_DOWN,
    TERM_KB_NEXT_TAB,
    TERM_KB_PREV_TAB,
    TERM_KB_FOCUS_LEFT,
    TERM_KB_FOCUS_RIGHT,
    TERM_KB_FOCUS_UP,
    TERM_KB_FOCUS_DOWN,
    TERM_KB_COPY,
    TERM_KB_PASTE,
    TERM_KB_SEARCH,
    TERM_KB_PROMPT_PREV,
    TERM_KB_PROMPT_NEXT,
    TERM_KB_ZOOM_IN,
    TERM_KB_ZOOM_OUT,
    TERM_KB_ZOOM_RESET,
    TERM_KB_ZOOM_PANE,
    TERM_KB_NEW_WINDOW,
    TERM_KB_RELOAD_CONFIG,
    TERM_KB_TOGGLE_INSPECTOR,
    TERM_KB_CYCLE_THEME,
    TERM_KB_CLEAR_SCROLLBACK,
    TERM_KB_RESET_TERMINAL,
    TERM_KB_NOOP,
} TermKeybindAction;

typedef struct {
    uint8_t mods;
    char key[24];
    TermKeybindAction action;
} TermKeybind;

/* Unpack 0x00RRGGBB color components */
#define TERM_CFG_COLOR_R(rgb) ((uint8_t)(((rgb) >> 16) & 0xFFu))
#define TERM_CFG_COLOR_G(rgb) ((uint8_t)(((rgb) >> 8) & 0xFFu))
#define TERM_CFG_COLOR_B(rgb) ((uint8_t)((rgb) & 0xFFu))

typedef struct {
    char font_path[512];          /* Optional override; empty = auto-discover monospace */
    float font_size;              /* Default 15.0f, clamped [6.0f, 72.0f] */
    int scrollback_lines;         /* Default 10000, clamped [0, 100000] */
    int padding_x;                /* Default 8, clamped [0, 64] */
    int padding_y;                /* Default 6, clamped [0, 64] */
    int cursor_style;             /* Default 0 (0=block, 1=underline, 2=bar) */
    bool cursor_blink;            /* Default false */
    bool bidi_enabled;            /* Default true */
    bool ligatures;               /* Default true (programming font ligatures) */
    bool confirm_multiline_paste; /* Default true */
    bool osc52_write;             /* Default true (allow OSC 52 clipboard write) */
    bool osc52_read;              /* Default false (secure default: deny read) */
    bool shell_integration;       /* Default true (OSC 133/7 integration) */
    bool cli_toolkit;             /* Default true (yazi/starship/eza/bat/zoxide/fzf) */
    bool confirm_close_running;   /* Default true (warn closing active command) */
    bool bold_is_bright;          /* Default false (render bold ANSI 0..7 bright) */
    bool bell_visual;             /* Default true (subtle visual bell flash) */
    bool desktop_notifications;   /* Default true (allow OSC 9/777 notifications) */
    bool detect_urls;             /* Default true (plain-text URL auto-detection) */
    bool color_emoji;             /* Default true (NotoColorEmoji full-color rendering) */
    bool smooth_cursor;           /* Default true (120Hz smooth cursor glide) */
    bool smooth_scroll;           /* Default true (sub-pixel momentum scrollback) */
    bool integrated_titlebar;     /* Default true (unified macOS-style headerbar + traffic lights) */
    int tab_bar_style;            /* Default TERM_TAB_BAR_AUTO (0=auto, 1=always, 2=never) */
    int window_width;             /* Default 920, clamped [320, 3840] */
    int window_height;            /* Default 580, clamped [200, 2160] */
    float opacity;                /* Default 1.0f, clamped [0.25f, 1.0f] */
    float inactive_pane_dim;      /* Default 0.12f, clamped [0.0f, 0.6f] */
    char shell[256];              /* Optional override; empty = /bin/bash */
    char theme[64];               /* Default "charcoal"; 15 built-in presets */

    TermKeybind keybinds[TERM_CFG_MAX_KEYBINDS];
    int keybind_count;

    /* Packed 0x00RRGGBB colors populated by theme and overridable per key */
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
} TerminalAppConfig;

/* Initialize cfg with all defaults and the built-in "charcoal" theme. */
void config_init_defaults(TerminalAppConfig *cfg);

/* Apply a named built-in theme preset ("charcoal", "dracula", "gruvbox",
 * "tokyo-night", "light", "catppuccin-mocha", "nord", "one-dark",
 * "solarized-dark", "rose-pine", "kanagawa", "everforest", "ayu-dark",
 * "monokai-pro", "github-dark"). Returns true if the theme was recognized and
 * applied; returns false (leaving cfg unchanged) if unknown or invalid. */
bool config_apply_theme(TerminalAppConfig *cfg, const char *theme_name);

/* Return the next built-in theme name after current (case-insensitive),
 * wrapping around all 15 presets. Returns "charcoal" if current is NULL,
 * empty, or unrecognized. */
const char *config_next_theme_name(const char *current);

/* Print all 15 built-in theme names to out, one per line. */
void config_list_themes(FILE *out);

/* Print the active resolved config as valid config.ini text to out. */
void config_print_effective(const TerminalAppConfig *cfg, FILE *out);

/* Match a key event against cfg->keybinds in reverse order so later entries
 * override earlier ones. key_name is normalized case-insensitively (including
 * common aliases like "esc"->"escape", "return"->"enter", "equal"->"=").
 * If a rule matches, sets *matched_out = true (when non-NULL) and returns its
 * action (which may be TERM_KB_NOOP to unbind a default shortcut). Otherwise
 * sets *matched_out = false and returns TERM_KB_NONE. */
TermKeybindAction config_match_keybind(const TerminalAppConfig *cfg,
                                       uint8_t mods,
                                       const char *key_name,
                                       bool *matched_out);

/* Pure, testable INI parser over an in-memory NUL-terminated string.
 * Supports '#' and ';' comments, [sections], whitespace trimming, booleans
 * (true/false/yes/no/1/0), hex colors (#RRGGBB), theme presets (with
 * subsequent color keys overriding the selected theme), safe numeric clamping,
 * and ignoring unknown keys/malformed lines without crashing.
 * Returns true on success (false only if cfg or text is NULL). */
bool config_parse_string(TerminalAppConfig *cfg, const char *text);

/* Parse config file at path into cfg. Does not call config_init_defaults,
 * allowing callers to layer overrides onto an existing config or defaults.
 * Returns false if cfg/path is NULL, the file cannot be opened/read, or
 * parsing fails. */
bool config_load_file(TerminalAppConfig *cfg, const char *path);

/* Initialize defaults and load from $XDG_CONFIG_HOME/terminal/config.ini
 * (if $XDG_CONFIG_HOME is set and non-empty) or $HOME/.config/terminal/config.ini.
 * If out_path != NULL and out_path_cap > 0, writes the resolved path there.
 * A missing config file is NOT an error: returns true with defaults applied. */
bool config_load_default(TerminalAppConfig *cfg, char *out_path, size_t out_path_cap);

/* Write a well-commented example config.ini file at path.
 * Returns true on success, false on invalid arguments or I/O error. */
bool config_write_example(const char *path);

#ifdef __cplusplus
}
#endif
