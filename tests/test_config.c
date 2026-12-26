#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "terminal/config.h"

#define CHECK(expr) do {                                                \
    if (!(expr)) {                                                      \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n",                  \
                __FILE__, __LINE__, #expr);                             \
        exit(1);                                                        \
    }                                                                   \
} while (0)

static bool float_near(float a, float b)
{
    return fabsf(a - b) < 1e-4f;
}

static void assert_theme_distinct_and_populated(const TerminalAppConfig *cfg,
                                                const char *expected_name)
{
    CHECK(strcmp(cfg->theme, expected_name) == 0);
    /* Every theme must have distinct bg vs fg and pane border contrast */
    CHECK(cfg->bg != cfg->fg);
    CHECK(cfg->bg != cfg->accent);
    CHECK(cfg->palette[0] != cfg->palette[1]);
    CHECK(cfg->palette[0] != cfg->palette[7]);
    /* Packed 0x00RRGGBB: top byte must always be 0 */
    CHECK((cfg->bg & 0xFF000000u) == 0u);
    CHECK((cfg->fg & 0xFF000000u) == 0u);
    CHECK((cfg->cursor & 0xFF000000u) == 0u);
    CHECK((cfg->selection & 0xFF000000u) == 0u);
    CHECK((cfg->accent & 0xFF000000u) == 0u);
    CHECK((cfg->tab_bg & 0xFF000000u) == 0u);
    CHECK((cfg->tab_active_bg & 0xFF000000u) == 0u);
    CHECK((cfg->pane_border & 0xFF000000u) == 0u);
    CHECK((cfg->pane_active_border & 0xFF000000u) == 0u);
    for (int i = 0; i < 16; i++) {
        CHECK((cfg->palette[i] & 0xFF000000u) == 0u);
    }
}

static void test_defaults(void)
{
    TerminalAppConfig cfg;
    config_init_defaults(&cfg);

    CHECK(cfg.font_path[0] == '\0');
    CHECK(float_near(cfg.font_size, 15.0f));
    CHECK(cfg.scrollback_lines == 10000);
    CHECK(cfg.padding_x == 8);
    CHECK(cfg.padding_y == 6);
    CHECK(cfg.cursor_style == TERM_CFG_CURSOR_BLOCK);
    CHECK(cfg.cursor_blink == false);
    CHECK(cfg.bidi_enabled == true);
    CHECK(cfg.ligatures == true);
    CHECK(cfg.confirm_multiline_paste == true);
    CHECK(cfg.osc52_write == true);
    CHECK(cfg.osc52_read == false);
    CHECK(cfg.shell_integration == true);
    CHECK(cfg.cli_toolkit == true);
    CHECK(cfg.confirm_close_running == true);
    CHECK(cfg.bold_is_bright == false);
    CHECK(cfg.bell_visual == true);
    CHECK(cfg.desktop_notifications == true);
    CHECK(cfg.detect_urls == true);
    CHECK(cfg.color_emoji == true);
    CHECK(cfg.smooth_cursor == true);
    CHECK(cfg.smooth_scroll == true);
    CHECK(cfg.integrated_titlebar == true);
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_AUTO);
    CHECK(cfg.window_width == TERM_CFG_DEFAULT_WINDOW_WIDTH);
    CHECK(cfg.window_height == TERM_CFG_DEFAULT_WINDOW_HEIGHT);
    CHECK(cfg.keybind_count == 0);
    CHECK(float_near(cfg.opacity, 1.0f));
    CHECK(float_near(cfg.inactive_pane_dim, TERM_CFG_DEFAULT_INACTIVE_DIM));
    CHECK(cfg.shell[0] == '\0');
    CHECK(strcmp(cfg.theme, "charcoal") == 0);
    CHECK(cfg.bg == 0x181A1Fu);
    CHECK(cfg.fg == 0xD8DEE9u);
    CHECK(TERM_CFG_COLOR_R(cfg.bg) == 0x18u);
    CHECK(TERM_CFG_COLOR_G(cfg.bg) == 0x1Au);
    CHECK(TERM_CFG_COLOR_B(cfg.bg) == 0x1Fu);
    assert_theme_distinct_and_populated(&cfg, "charcoal");
}

static void test_themes(void)
{
    const char *names[] = {
        "charcoal", "dracula", "gruvbox", "tokyo-night", "light",
        "catppuccin-mocha", "nord", "one-dark", "solarized-dark", "rose-pine",
        "kanagawa", "everforest", "ayu-dark", "monokai-pro", "github-dark"
    };
    const size_t n_themes = sizeof(names) / sizeof(names[0]);
    uint32_t bgs[15];

    TerminalAppConfig cfg;
    config_init_defaults(&cfg);

    for (size_t i = 0; i < n_themes; i++) {
        CHECK(config_apply_theme(&cfg, names[i]));
        assert_theme_distinct_and_populated(&cfg, names[i]);
        bgs[i] = cfg.bg;
    }

    /* Check specific preset identity and case-insensitive matching */
    CHECK(config_apply_theme(&cfg, "DRACULA"));
    CHECK(strcmp(cfg.theme, "dracula") == 0);
    CHECK(cfg.bg == 0x282A36u);
    CHECK(cfg.fg == 0xF8F8F2u);

    CHECK(config_apply_theme(&cfg, "Tokyo-Night"));
    CHECK(strcmp(cfg.theme, "tokyo-night") == 0);
    CHECK(cfg.bg == 0x1A1B26u);

    CHECK(config_apply_theme(&cfg, "LIGHT"));
    CHECK(strcmp(cfg.theme, "light") == 0);
    CHECK(TERM_CFG_COLOR_R(cfg.bg) > 0xE0u);
    CHECK(TERM_CFG_COLOR_R(cfg.fg) < 0x50u);

    CHECK(config_apply_theme(&cfg, "Catppuccin-Mocha"));
    CHECK(strcmp(cfg.theme, "catppuccin-mocha") == 0);
    CHECK(cfg.bg == 0x1E1E2Eu);

    CHECK(config_apply_theme(&cfg, "NORD"));
    CHECK(strcmp(cfg.theme, "nord") == 0);
    CHECK(cfg.bg == 0x2E3440u);

    CHECK(config_apply_theme(&cfg, "One-Dark"));
    CHECK(strcmp(cfg.theme, "one-dark") == 0);
    CHECK(cfg.bg == 0x282C34u);

    CHECK(config_apply_theme(&cfg, "Solarized-Dark"));
    CHECK(strcmp(cfg.theme, "solarized-dark") == 0);
    CHECK(cfg.bg == 0x002B36u);

    CHECK(config_apply_theme(&cfg, "Rose-Pine"));
    CHECK(strcmp(cfg.theme, "rose-pine") == 0);
    CHECK(cfg.bg == 0x191724u);

    CHECK(config_apply_theme(&cfg, "Kanagawa"));
    CHECK(strcmp(cfg.theme, "kanagawa") == 0);
    CHECK(cfg.bg == 0x1F1F28u);

    CHECK(config_apply_theme(&cfg, "Everforest"));
    CHECK(strcmp(cfg.theme, "everforest") == 0);
    CHECK(cfg.bg == 0x2D353Bu);

    CHECK(config_apply_theme(&cfg, "Ayu-Dark"));
    CHECK(strcmp(cfg.theme, "ayu-dark") == 0);
    CHECK(cfg.bg == 0x0B0E14u);

    CHECK(config_apply_theme(&cfg, "Monokai-Pro"));
    CHECK(strcmp(cfg.theme, "monokai-pro") == 0);
    CHECK(cfg.bg == 0x2D2A2Eu);

    CHECK(config_apply_theme(&cfg, "GitHub-Dark"));
    CHECK(strcmp(cfg.theme, "github-dark") == 0);
    CHECK(cfg.bg == 0x0D1117u);

    /* Ensure all 15 themes have distinct background colors */
    for (size_t i = 0; i < n_themes; i++) {
        for (size_t j = i + 1; j < n_themes; j++) {
            CHECK(bgs[i] != bgs[j]);
        }
    }

    /* config_next_theme_name cycles through all 15 presets and wraps cleanly */
    const char *cur = names[0];
    for (size_t i = 0; i < n_themes; i++) {
        cur = config_next_theme_name(cur);
        CHECK(cur != NULL);
        CHECK(strcmp(cur, names[(i + 1) % n_themes]) == 0);
    }
    CHECK(strcmp(config_next_theme_name("DRACULA"), "gruvbox") == 0);
    CHECK(strcmp(config_next_theme_name("github-dark"), "charcoal") == 0);
    CHECK(strcmp(config_next_theme_name(NULL), "charcoal") == 0);
    CHECK(strcmp(config_next_theme_name(""), "charcoal") == 0);
    CHECK(strcmp(config_next_theme_name("nonexistent"), "charcoal") == 0);

    /* Unknown/invalid themes fail and leave cfg unchanged */
    TerminalAppConfig before = cfg;
    CHECK(!config_apply_theme(&cfg, "nonexistent-theme"));
    CHECK(!config_apply_theme(&cfg, ""));
    CHECK(!config_apply_theme(&cfg, NULL));
    CHECK(!config_apply_theme(NULL, "dracula"));
    CHECK(memcmp(&before, &cfg, sizeof(cfg)) == 0);
}

static void test_theme_and_hex_overrides(void)
{
    TerminalAppConfig cfg;
    config_init_defaults(&cfg);

    const char *ini =
        "[colors]\n"
        "theme = gruvbox\n"
        "background = #102030 # dark override\n"
        "foreground = #AABBCC ; light override\n"
        "cursor = #010203\n"
        "selection = #112233\n"
        "accent = #445566\n"
        "tab_bg = #0A0B0C\n"
        "tab_active_bg = #1A1B1C\n"
        "pane_border = #2A2B2C\n"
        "pane_active_border = #3A3B3C\n"
        "color0 = #000001\n"
        "color1 = #ff0000\n"
        "color7 = #777777\n"
        "color15 = #fFfFeE\n"
        /* Invalid overrides must be ignored without clobbering */
        "color2 = #123\n"
        "color3 = #GGGGGG\n"
        "color4 = 112233\n"
        "color5 = #11223344\n"
        "color16 = #123456\n"
        "color-1 = #123456\n"
        "background = notacolor\n";

    CHECK(config_parse_string(&cfg, ini));
    CHECK(strcmp(cfg.theme, "gruvbox") == 0);
    CHECK(cfg.bg == 0x102030u);
    CHECK(cfg.fg == 0xAABBCCu);
    CHECK(cfg.cursor == 0x010203u);
    CHECK(cfg.selection == 0x112233u);
    CHECK(cfg.accent == 0x445566u);
    CHECK(cfg.tab_bg == 0x0A0B0Cu);
    CHECK(cfg.tab_active_bg == 0x1A1B1Cu);
    CHECK(cfg.pane_border == 0x2A2B2Cu);
    CHECK(cfg.pane_active_border == 0x3A3B3Cu);
    CHECK(cfg.palette[0] == 0x000001u);
    CHECK(cfg.palette[1] == 0xFF0000u);
    CHECK(cfg.palette[7] == 0x777777u);
    CHECK(cfg.palette[15] == 0xFFFFEEu);
    /* Gruvbox color2..5 preserved because invalid values were ignored */
    CHECK(cfg.palette[2] == 0x98971Au);
    CHECK(cfg.palette[3] == 0xD79921u);
    CHECK(cfg.palette[4] == 0x458588u);
    CHECK(cfg.palette[5] == 0xB16286u);

    /* Short aliases bg/fg work too */
    CHECK(config_parse_string(&cfg, "bg = #010101\nfg = #fefefe\n"));
    CHECK(cfg.bg == 0x010101u);
    CHECK(cfg.fg == 0xFEFEFEu);
}

static void test_booleans_strings_and_clamping(void)
{
    TerminalAppConfig cfg;
    config_init_defaults(&cfg);

    /* Booleans: true/false/yes/no/1/0, case-insensitive */
    CHECK(config_parse_string(&cfg,
        "cursor_blink = YES\n"
        "bidi_enabled = No\n"
        "confirm_multiline_paste = 0\n"));
    CHECK(cfg.cursor_blink == true);
    CHECK(cfg.bidi_enabled == false);
    CHECK(cfg.confirm_multiline_paste == false);

    CHECK(config_parse_string(&cfg,
        "cursor_blink = 0\n"
        "bidi_enabled = 1\n"
        "confirm_multiline_paste = True\n"
        "cursor_blink = maybe\n")); /* invalid ignored */
    CHECK(cfg.cursor_blink == false);
    CHECK(cfg.bidi_enabled == true);
    CHECK(cfg.confirm_multiline_paste == true);

    /* v0.4.0 Ghostty-parity booleans & opacity */
    CHECK(config_parse_string(&cfg,
        "ligatures = false\n"
        "osc52_write = no\n"
        "osc52_read = yes\n"
        "shell_integration = 0\n"
        "confirm_close_running = false\n"
        "bold_is_bright = 1\n"
        "opacity = 0.82\n"));
    CHECK(cfg.ligatures == false);
    CHECK(cfg.osc52_write == false);
    CHECK(cfg.osc52_read == true);
    CHECK(cfg.shell_integration == false);
    CHECK(cfg.confirm_close_running == false);
    CHECK(cfg.bold_is_bright == true);
    CHECK(float_near(cfg.opacity, 0.82f));

    /* Opacity clamping & non-finite rejection */
    CHECK(config_parse_string(&cfg, "opacity = 0.05\n"));
    CHECK(float_near(cfg.opacity, 0.25f));
    CHECK(config_parse_string(&cfg, "opacity = 1.75\n"));
    CHECK(float_near(cfg.opacity, 1.0f));
    CHECK(config_parse_string(&cfg, "opacity = 0.65\n"));
    CHECK(config_parse_string(&cfg, "opacity = nan\nopacity = inf\nopacity = nope\n"));
    CHECK(float_near(cfg.opacity, 0.65f));
    CHECK(config_parse_string(&cfg, "opacity = 1e309\n"));
    CHECK(float_near(cfg.opacity, 1.0f));
    CHECK(config_parse_string(&cfg, "opacity = -1e309\n"));
    CHECK(float_near(cfg.opacity, 0.25f));
    CHECK(config_parse_string(&cfg, "ligatures = invalid\nosc52_read = nope\n"));
    CHECK(cfg.ligatures == false);
    CHECK(cfg.osc52_read == true);

    /* Strings with quotes and inline comments */
    CHECK(config_parse_string(&cfg,
        "font_path = \"/usr/share/fonts/My Font #1.ttf\" # custom\n"
        "shell = '/bin/zsh'\n"));
    CHECK(strcmp(cfg.font_path, "/usr/share/fonts/My Font #1.ttf") == 0);
    CHECK(strcmp(cfg.shell, "/bin/zsh") == 0);

    /* Cursor styles (numeric + named + clamped) */
    CHECK(config_parse_string(&cfg, "cursor_style = underline\n"));
    CHECK(cfg.cursor_style == TERM_CFG_CURSOR_UNDERLINE);
    CHECK(config_parse_string(&cfg, "cursor_style = BAR\n"));
    CHECK(cfg.cursor_style == TERM_CFG_CURSOR_BAR);
    CHECK(config_parse_string(&cfg, "cursor_style = block\n"));
    CHECK(cfg.cursor_style == TERM_CFG_CURSOR_BLOCK);
    CHECK(config_parse_string(&cfg, "cursor_style = 9\n"));
    CHECK(cfg.cursor_style == TERM_CFG_CURSOR_BAR);
    CHECK(config_parse_string(&cfg, "cursor_style = -3\n"));
    CHECK(cfg.cursor_style == TERM_CFG_CURSOR_BLOCK);

    /* Lower clamping */
    CHECK(config_parse_string(&cfg,
        "font_size = 2.0\n"
        "scrollback_lines = -50\n"
        "padding_x = -10\n"
        "padding_y = -1\n"));
    CHECK(float_near(cfg.font_size, 6.0f));
    CHECK(cfg.scrollback_lines == 0);
    CHECK(cfg.padding_x == 0);
    CHECK(cfg.padding_y == 0);

    /* Upper clamping */
    CHECK(config_parse_string(&cfg,
        "font_size = 200.5\n"
        "scrollback_lines = 500000\n"
        "padding_x = 128\n"
        "padding_y = 999\n"));
    CHECK(float_near(cfg.font_size, 72.0f));
    CHECK(cfg.scrollback_lines == 100000);
    CHECK(cfg.padding_x == 64);
    CHECK(cfg.padding_y == 64);

    /* ERANGE overflow clamping */
    CHECK(config_parse_string(&cfg,
        "font_size = 1e309\n"
        "scrollback_lines = 99999999999999999999999999\n"));
    CHECK(float_near(cfg.font_size, 72.0f));
    CHECK(cfg.scrollback_lines == 100000);

    CHECK(config_parse_string(&cfg,
        "font_size = -1e309\n"
        "scrollback_lines = -99999999999999999999999999\n"));
    CHECK(float_near(cfg.font_size, 6.0f));
    CHECK(cfg.scrollback_lines == 0);

    /* Non-finite and invalid numeric values must be ignored */
    CHECK(config_parse_string(&cfg, "font_size = 18.5\nscrollback_lines = 4200\n"));
    CHECK(config_parse_string(&cfg,
        "font_size = nan\n"
        "font_size = inf\n"
        "font_size = 14px\n"
        "font_size = abc\n"
        "scrollback_lines = abc\n"
        "padding_x = 12.5\n"));
    CHECK(float_near(cfg.font_size, 18.5f));
    CHECK(cfg.scrollback_lines == 4200);
    CHECK(cfg.padding_x == 64);

    /* v0.5.0 options: bell_visual, tab_bar_style, window_width, window_height */
    CHECK(config_parse_string(&cfg,
        "bell_visual = false\n"
        "tab_bar_style = always\n"
        "window_width = 1280\n"
        "window_height = 720\n"));
    CHECK(cfg.bell_visual == false);
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_ALWAYS);
    CHECK(cfg.window_width == 1280);
    CHECK(cfg.window_height == 720);

    CHECK(config_parse_string(&cfg,
        "bell_visual = yes\n"
        "tab_bar_style = NEVER\n"));
    CHECK(cfg.bell_visual == true);
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_NEVER);

    CHECK(config_parse_string(&cfg, "tab_bar_style = auto\n"));
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_AUTO);
    CHECK(config_parse_string(&cfg, "tab_bar_style = 9\n"));
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_NEVER);
    CHECK(config_parse_string(&cfg, "tab_bar_style = -2\n"));
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_AUTO);
    CHECK(config_parse_string(&cfg, "tab_bar_style = sometimes\n"));
    CHECK(cfg.tab_bar_style == TERM_TAB_BAR_AUTO);

    CHECK(config_parse_string(&cfg,
        "window_width = 100\n"
        "window_height = 50\n"));
    CHECK(cfg.window_width == 320);
    CHECK(cfg.window_height == 200);

    CHECK(config_parse_string(&cfg,
        "window_width = 9999\n"
        "window_height = 9999\n"));
    CHECK(cfg.window_width == 3840);
    CHECK(cfg.window_height == 2160);

    CHECK(config_parse_string(&cfg,
        "window_width = 1024\n"
        "window_height = 640\n"
        "window_width = bad\n"
        "window_height = 12.5\n"));
    CHECK(cfg.window_width == 1024);
    CHECK(cfg.window_height == 640);

    /* v0.6.0 flags: desktop_notifications, detect_urls, color_emoji */
    CHECK(config_parse_string(&cfg,
        "desktop_notifications = false\n"
        "detect_urls = no\n"
        "color_emoji = 0\n"));
    CHECK(cfg.desktop_notifications == false);
    CHECK(cfg.detect_urls == false);
    CHECK(cfg.color_emoji == false);

    CHECK(config_parse_string(&cfg,
        "desktop_notifications = yes\n"
        "detect_urls = 1\n"
        "color_emoji = TRUE\n"
        "desktop_notifications = maybe\n"
        "detect_urls = nope\n"
        "color_emoji = invalid\n"));
    CHECK(cfg.desktop_notifications == true);
    CHECK(cfg.detect_urls == true);
    CHECK(cfg.color_emoji == true);

    /* v0.7.0 flags: cli_toolkit */
    CHECK(config_parse_string(&cfg, "cli_toolkit = false\n"));
    CHECK(cfg.cli_toolkit == false);
    CHECK(config_parse_string(&cfg, "cli_toolkit = 1\ncli_toolkit = maybe\n"));
    CHECK(cfg.cli_toolkit == true);
    CHECK(config_parse_string(&cfg, "cli_toolkit = no\ncli_toolkit = nope\n"));
    CHECK(cfg.cli_toolkit == false);
    CHECK(config_parse_string(&cfg, "cli_toolkit = YES\n"));
    CHECK(cfg.cli_toolkit == true);

    /* v0.8.0 fluid UI/UX options */
    CHECK(config_parse_string(&cfg,
        "smooth_cursor = false\n"
        "smooth_scroll = no\n"
        "integrated_titlebar = 0\n"
        "inactive_pane_dim = 0.25\n"));
    CHECK(cfg.smooth_cursor == false);
    CHECK(cfg.smooth_scroll == false);
    CHECK(cfg.integrated_titlebar == false);
    CHECK(float_near(cfg.inactive_pane_dim, 0.25f));

    CHECK(config_parse_string(&cfg,
        "smooth_cursor = yes\n"
        "smooth_scroll = 1\n"
        "integrated_titlebar = TRUE\n"
        "smooth_cursor = maybe\n"
        "smooth_scroll = nope\n"
        "integrated_titlebar = invalid\n"));
    CHECK(cfg.smooth_cursor == true);
    CHECK(cfg.smooth_scroll == true);
    CHECK(cfg.integrated_titlebar == true);

    /* inactive_pane_dim clamping & invalid/non-finite float rejection */
    CHECK(config_parse_string(&cfg, "inactive_pane_dim = -0.2\n"));
    CHECK(float_near(cfg.inactive_pane_dim, TERM_CFG_MIN_INACTIVE_DIM));
    CHECK(config_parse_string(&cfg, "inactive_pane_dim = 0.95\n"));
    CHECK(float_near(cfg.inactive_pane_dim, TERM_CFG_MAX_INACTIVE_DIM));
    CHECK(config_parse_string(&cfg, "inactive_pane_dim = 0.33\n"));
    CHECK(config_parse_string(&cfg,
        "inactive_pane_dim = nan\n"
        "inactive_pane_dim = inf\n"
        "inactive_pane_dim = -inf\n"
        "inactive_pane_dim = nope\n"
        "inactive_pane_dim = 0.2px\n"));
    CHECK(float_near(cfg.inactive_pane_dim, 0.33f));
    CHECK(config_parse_string(&cfg, "inactive_pane_dim = 1e309\n"));
    CHECK(float_near(cfg.inactive_pane_dim, TERM_CFG_MAX_INACTIVE_DIM));
    CHECK(config_parse_string(&cfg, "inactive_pane_dim = -1e309\n"));
    CHECK(float_near(cfg.inactive_pane_dim, TERM_CFG_MIN_INACTIVE_DIM));
}

static void test_keybinds(void)
{
    TerminalAppConfig cfg;
    config_init_defaults(&cfg);

    const char *ini =
        "[keybinds]\n"
        "keybind = ctrl+shift+t=new_tab # open tab\n"
        "keybind = CTRL+ALT+T=cycle_theme\n"
        "keybind = super+d=split_right\n"
        "keybind = option+left=focus_left\n"
        "keybind = ctrl+==zoom_in\n"
        "keybind = ctrl++=zoom_in\n"
        "keybind = ctrl+minus=zoom_out\n"
        "keybind = ctrl+0=zoom_reset\n"
        "keybind = f12=toggle_inspector\n"
        "keybind = ctrl+shift+esc=reset_terminal\n"
        "keybind = ctrl+shift+return=clear_scrollback\n"
        "keybind = ctrl+shift+pgup=prompt_prev\n"
        "keybind = ctrl+shift+pgdn=prompt_next\n"
        "keybind = ctrl+shift+z=zoom_pane\n"
        "keybind = ctrl+shift+n=new_window\n"
        "keybind = \"ctrl+shift+k=search\"\n"
        /* Later override & noop unbind */
        "keybind = ctrl+shift+t=split_down\n"
        "keybind = ctrl+shift+w=noop\n"
        /* Malformed entries must be rejected cleanly */
        "keybind = \n"
        "keybind = no_equals_sign\n"
        "keybind = =new_tab\n"
        "keybind = ctrl+shift+x=\n"
        "keybind = ctrl+shift+x=not_an_action\n"
        "keybind = bogusmod+x=new_tab\n"
        "keybind = ctrl+shift=new_tab\n"
        "keybind = +x=new_tab\n"
        "keybind = ctrl++x=new_tab\n"
        "keybind = x+ctrl=new_tab\n"
        "keybind = ctrl+thiskeynameiswaytoolongtofitin24bytes=new_tab\n";

    CHECK(config_parse_string(&cfg, ini));
    CHECK(cfg.keybind_count == 18);

    bool matched = false;
    TermKeybindAction act;

    /* Later rule overrides earlier ctrl+shift+t=new_tab -> split_down */
    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "T", &matched);
    CHECK(matched && act == TERM_KB_SPLIT_DOWN);

    /* Explicit noop unbinds ctrl+shift+w with matched=true */
    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "w", &matched);
    CHECK(matched && act == TERM_KB_NOOP);

    /* Unbound combo returns TERM_KB_NONE with matched=false */
    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "q", &matched);
    CHECK(!matched && act == TERM_KB_NONE);

    /* Modifier mismatch does not match */
    act = config_match_keybind(&cfg, TERM_MOD_CTRL, "t", &matched);
    CHECK(!matched && act == TERM_KB_NONE);

    /* Other parsed bindings and alias normalization */
    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_ALT, "t", &matched);
    CHECK(matched && act == TERM_KB_CYCLE_THEME);

    act = config_match_keybind(&cfg, TERM_MOD_SUPER, "d", &matched);
    CHECK(matched && act == TERM_KB_SPLIT_RIGHT);

    act = config_match_keybind(&cfg, TERM_MOD_ALT, "arrow_left", &matched);
    CHECK(matched && act == TERM_KB_FOCUS_LEFT);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL, "equal", &matched);
    CHECK(matched && act == TERM_KB_ZOOM_IN);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL, "plus", &matched);
    CHECK(matched && act == TERM_KB_ZOOM_IN);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL, "-", &matched);
    CHECK(matched && act == TERM_KB_ZOOM_OUT);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL, "0", &matched);
    CHECK(matched && act == TERM_KB_ZOOM_RESET);

    act = config_match_keybind(&cfg, 0, "F12", &matched);
    CHECK(matched && act == TERM_KB_TOGGLE_INSPECTOR);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "escape", &matched);
    CHECK(matched && act == TERM_KB_RESET_TERMINAL);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "enter", &matched);
    CHECK(matched && act == TERM_KB_CLEAR_SCROLLBACK);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "pageup", &matched);
    CHECK(matched && act == TERM_KB_PROMPT_PREV);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "pagedown", &matched);
    CHECK(matched && act == TERM_KB_PROMPT_NEXT);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "k", &matched);
    CHECK(matched && act == TERM_KB_SEARCH);

    /* v0.6.0 actions */
    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "Z", &matched);
    CHECK(matched && act == TERM_KB_ZOOM_PANE);

    act = config_match_keybind(&cfg, TERM_MOD_CTRL | TERM_MOD_SHIFT, "N", &matched);
    CHECK(matched && act == TERM_KB_NEW_WINDOW);

    /* NULL/empty safety */
    matched = true;
    CHECK(config_match_keybind(NULL, 0, "t", &matched) == TERM_KB_NONE && !matched);
    matched = true;
    CHECK(config_match_keybind(&cfg, 0, NULL, &matched) == TERM_KB_NONE && !matched);
    matched = true;
    CHECK(config_match_keybind(&cfg, 0, "", &matched) == TERM_KB_NONE && !matched);

    /* Overflow cap at TERM_CFG_MAX_KEYBINDS (64) */
    config_init_defaults(&cfg);
    for (int i = 0; i < TERM_CFG_MAX_KEYBINDS + 10; i++) {
        CHECK(config_parse_string(&cfg, "keybind = ctrl+a=new_tab\n"));
    }
    CHECK(cfg.keybind_count == TERM_CFG_MAX_KEYBINDS);
}

static void test_comments_whitespace_and_malformed(void)
{
    TerminalAppConfig cfg;
    config_init_defaults(&cfg);

    const char *ini =
        "   # hash comment\r\n"
        "\t; semicolon comment\r\n"
        "\r\n"
        "  [  appearance  ]  \r\n"
        "  [unclosed section\r\n"
        "malformed line with no equals\r\n"
        "   = empty_key\r\n"
        "unknown_key_123 = whatever\r\n"
        "   font_size   =   21.25   \r\n"
        "padding_x\t=\t12"; /* no trailing newline */

    CHECK(config_parse_string(&cfg, ini));
    CHECK(float_near(cfg.font_size, 21.25f));
    CHECK(cfg.padding_x == 12);

    /* Very long unknown/comment line must not overflow or break subsequent lines */
    size_t big_cap = 4096;
    char *big = malloc(big_cap);
    CHECK(big != NULL);
    memset(big, 'x', 2500);
    big[0] = '#';
    strcpy(big + 2500, "\npadding_y = 22\n");
    CHECK(config_parse_string(&cfg, big));
    CHECK(cfg.padding_y == 22);
    free(big);

    /* NULL arguments */
    config_init_defaults(NULL);
    CHECK(!config_parse_string(NULL, "font_size = 12\n"));
    CHECK(!config_parse_string(&cfg, NULL));
    CHECK(!config_load_file(NULL, "/nonexistent"));
    CHECK(!config_load_file(&cfg, NULL));
    CHECK(!config_load_file(&cfg, ""));
    CHECK(!config_load_default(NULL, NULL, 0));
    CHECK(!config_write_example(NULL));
    CHECK(!config_write_example(""));
}

static void test_file_and_xdg_resolution(void)
{
    char tmpl[] = "/tmp/term_cfg_test_XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);

    /* Save original env */
    const char *orig_xdg = getenv("XDG_CONFIG_HOME");
    const char *orig_home = getenv("HOME");
    char saved_xdg[1024] = {0};
    char saved_home[1024] = {0};
    bool had_xdg = (orig_xdg != NULL);
    bool had_home = (orig_home != NULL);
    if (had_xdg) {
        snprintf(saved_xdg, sizeof(saved_xdg), "%s", orig_xdg);
    }
    if (had_home) {
        snprintf(saved_home, sizeof(saved_home), "%s", orig_home);
    }

    char example_path[1024];
    snprintf(example_path, sizeof(example_path), "%s/example.ini", dir);
    CHECK(config_write_example(example_path));

    TerminalAppConfig cfg_ex, cfg_def;
    config_init_defaults(&cfg_def);
    config_init_defaults(&cfg_ex);
    CHECK(config_load_file(&cfg_ex, example_path));
    CHECK(memcmp(&cfg_ex, &cfg_def, sizeof(cfg_def)) == 0);

    /* Missing file and directory path fail config_load_file */
    char missing_path[1024];
    snprintf(missing_path, sizeof(missing_path), "%s/does_not_exist.ini", dir);
    CHECK(!config_load_file(&cfg_def, missing_path));
    CHECK(!config_load_file(&cfg_def, dir));

    /* XDG_CONFIG_HOME missing config -> returns true with defaults */
    CHECK(setenv("XDG_CONFIG_HOME", dir, 1) == 0);
    TerminalAppConfig cfg;
    char resolved[1024];
    CHECK(config_load_default(&cfg, resolved, sizeof(resolved)));
    char expected[1024];
    snprintf(expected, sizeof(expected), "%s/terminal/config.ini", dir);
    CHECK(strcmp(resolved, expected) == 0);
    CHECK(memcmp(&cfg, &cfg_def, sizeof(cfg_def)) == 0);

    /* Create $XDG_CONFIG_HOME/terminal/config.ini and reload */
    char term_dir[1024];
    snprintf(term_dir, sizeof(term_dir), "%s/terminal", dir);
    CHECK(mkdir(term_dir, 0700) == 0);
    FILE *fp = fopen(expected, "w");
    CHECK(fp != NULL);
    fputs("theme = dracula\nfont_size = 19.5\npadding_x = 14\n", fp);
    CHECK(fclose(fp) == 0);

    CHECK(config_load_default(&cfg, resolved, sizeof(resolved)));
    CHECK(strcmp(resolved, expected) == 0);
    CHECK(strcmp(cfg.theme, "dracula") == 0);
    CHECK(float_near(cfg.font_size, 19.5f));
    CHECK(cfg.padding_x == 14);

    /* Unset XDG_CONFIG_HOME -> falls back to $HOME/.config/terminal/config.ini */
    CHECK(unsetenv("XDG_CONFIG_HOME") == 0);
    CHECK(setenv("HOME", dir, 1) == 0);
    char dot_config[1024];
    snprintf(dot_config, sizeof(dot_config), "%s/.config", dir);
    CHECK(mkdir(dot_config, 0700) == 0);
    char home_term_dir[1024];
    snprintf(home_term_dir, sizeof(home_term_dir), "%s/.config/terminal", dir);
    CHECK(mkdir(home_term_dir, 0700) == 0);
    char home_cfg_path[1024];
    snprintf(home_cfg_path, sizeof(home_cfg_path), "%s/.config/terminal/config.ini", dir);
    fp = fopen(home_cfg_path, "w");
    CHECK(fp != NULL);
    fputs("theme = tokyo-night\nscrollback_lines = 2500\n", fp);
    CHECK(fclose(fp) == 0);

    CHECK(config_load_default(&cfg, resolved, sizeof(resolved)));
    CHECK(strcmp(resolved, home_cfg_path) == 0);
    CHECK(strcmp(cfg.theme, "tokyo-night") == 0);
    CHECK(cfg.scrollback_lines == 2500);

    /* Neither XDG_CONFIG_HOME nor HOME set -> defaults, no error */
    CHECK(unsetenv("HOME") == 0);
    CHECK(config_load_default(&cfg, resolved, sizeof(resolved)));
    CHECK(resolved[0] == '\0');
    CHECK(strcmp(cfg.theme, "charcoal") == 0);

    /* Restore env */
    if (had_xdg) {
        (void)setenv("XDG_CONFIG_HOME", saved_xdg, 1);
    } else {
        (void)unsetenv("XDG_CONFIG_HOME");
    }
    if (had_home) {
        (void)setenv("HOME", saved_home, 1);
    } else {
        (void)unsetenv("HOME");
    }

    /* Clean up temp files */
    (void)unlink(home_cfg_path);
    (void)rmdir(home_term_dir);
    (void)rmdir(dot_config);
    (void)unlink(expected);
    (void)rmdir(term_dir);
    (void)unlink(example_path);
    (void)rmdir(dir);
}

static void test_list_themes_and_effective_roundtrip(void)
{
    const char *expected_themes[] = {
        "charcoal", "dracula", "gruvbox", "tokyo-night", "light",
        "catppuccin-mocha", "nord", "one-dark", "solarized-dark", "rose-pine",
        "kanagawa", "everforest", "ayu-dark", "monokai-pro", "github-dark"
    };
    const size_t n_themes = sizeof(expected_themes) / sizeof(expected_themes[0]);

    /* NULL safety */
    config_list_themes(NULL);
    TerminalAppConfig def;
    config_init_defaults(&def);
    config_print_effective(NULL, stdout);
    config_print_effective(&def, NULL);

    /* config_list_themes prints all 15 built-in themes, one per line */
    char *themes_buf = NULL;
    size_t themes_len = 0;
    FILE *mf = open_memstream(&themes_buf, &themes_len);
    CHECK(mf != NULL);
    config_list_themes(mf);
    CHECK(fclose(mf) == 0);
    CHECK(themes_buf != NULL);

    size_t count = 0;
    char *p = themes_buf;
    while (*p != '\0') {
        char *nl = strchr(p, '\n');
        CHECK(nl != NULL);
        *nl = '\0';
        CHECK(count < n_themes);
        CHECK(strcmp(p, expected_themes[count]) == 0);
        count++;
        p = nl + 1;
    }
    CHECK(count == n_themes);
    free(themes_buf);

    /* config_print_effective round-trip back through config_parse_string */
    TerminalAppConfig src;
    config_init_defaults(&src);
    CHECK(config_parse_string(&src,
        "theme = tokyo-night\n"
        "font_path = \"/usr/share/fonts/My Font #1.ttf\"\n"
        "font_size = 18.25\n"
        "scrollback_lines = 25000\n"
        "padding_x = 12\n"
        "padding_y = 10\n"
        "cursor_style = bar\n"
        "cursor_blink = true\n"
        "bidi_enabled = false\n"
        "ligatures = false\n"
        "confirm_multiline_paste = false\n"
        "osc52_write = false\n"
        "osc52_read = true\n"
        "shell_integration = false\n"
        "cli_toolkit = false\n"
        "confirm_close_running = false\n"
        "desktop_notifications = false\n"
        "detect_urls = false\n"
        "color_emoji = false\n"
        "bold_is_bright = true\n"
        "bell_visual = false\n"
        "tab_bar_style = always\n"
        "integrated_titlebar = false\n"
        "smooth_cursor = false\n"
        "smooth_scroll = false\n"
        "inactive_pane_dim = 0.27\n"
        "window_width = 1440\n"
        "window_height = 900\n"
        "opacity = 0.85\n"
        "shell = /bin/zsh\n"
        "background = #112233\n"
        "foreground = #DDEEFF\n"
        "cursor = #AABBCC\n"
        "selection = #223344\n"
        "accent = #FF55AA\n"
        "tab_bg = #010203\n"
        "tab_active_bg = #102030\n"
        "pane_border = #405060\n"
        "pane_active_border = #708090\n"
        "color0 = #020304\n"
        "color7 = #C0C1C2\n"
        "color15 = #FAFAFB\n"
        "keybind = ctrl+shift+enter=zoom_pane\n"
        "keybind = ctrl+shift+n=new_window\n"
        "keybind = ctrl++=zoom_in\n"
        "keybind = ctrl+==zoom_in\n"
        "keybind = alt+super+k=noop\n"));

    char *eff_buf = NULL;
    size_t eff_len = 0;
    mf = open_memstream(&eff_buf, &eff_len);
    CHECK(mf != NULL);
    config_print_effective(&src, mf);
    CHECK(fclose(mf) == 0);
    CHECK(eff_buf != NULL && eff_len > 0);

    TerminalAppConfig dst;
    config_init_defaults(&dst);
    CHECK(config_parse_string(&dst, eff_buf));
    free(eff_buf);

    /* Struct-level verification of all fields */
    CHECK(strcmp(src.font_path, dst.font_path) == 0);
    CHECK(float_near(src.font_size, dst.font_size));
    CHECK(src.scrollback_lines == dst.scrollback_lines);
    CHECK(src.padding_x == dst.padding_x);
    CHECK(src.padding_y == dst.padding_y);
    CHECK(src.cursor_style == dst.cursor_style);
    CHECK(src.cursor_blink == dst.cursor_blink);
    CHECK(src.bidi_enabled == dst.bidi_enabled);
    CHECK(src.ligatures == dst.ligatures);
    CHECK(src.confirm_multiline_paste == dst.confirm_multiline_paste);
    CHECK(src.osc52_write == dst.osc52_write);
    CHECK(src.osc52_read == dst.osc52_read);
    CHECK(src.shell_integration == dst.shell_integration);
    CHECK(src.cli_toolkit == dst.cli_toolkit);
    CHECK(src.confirm_close_running == dst.confirm_close_running);
    CHECK(src.desktop_notifications == dst.desktop_notifications);
    CHECK(src.detect_urls == dst.detect_urls);
    CHECK(src.color_emoji == dst.color_emoji);
    CHECK(src.bold_is_bright == dst.bold_is_bright);
    CHECK(src.bell_visual == dst.bell_visual);
    CHECK(src.tab_bar_style == dst.tab_bar_style);
    CHECK(src.integrated_titlebar == dst.integrated_titlebar);
    CHECK(src.smooth_cursor == dst.smooth_cursor);
    CHECK(src.smooth_scroll == dst.smooth_scroll);
    CHECK(float_near(src.inactive_pane_dim, dst.inactive_pane_dim));
    CHECK(src.window_width == dst.window_width);
    CHECK(src.window_height == dst.window_height);
    CHECK(float_near(src.opacity, dst.opacity));
    CHECK(strcmp(src.shell, dst.shell) == 0);
    CHECK(strcmp(src.theme, dst.theme) == 0);
    CHECK(src.keybind_count == dst.keybind_count);
    for (int i = 0; i < src.keybind_count; i++) {
        CHECK(src.keybinds[i].mods == dst.keybinds[i].mods);
        CHECK(strcmp(src.keybinds[i].key, dst.keybinds[i].key) == 0);
        CHECK(src.keybinds[i].action == dst.keybinds[i].action);
    }
    bool kb_matched = false;
    CHECK(config_match_keybind(&dst, TERM_MOD_CTRL | TERM_MOD_SHIFT, "return", &kb_matched) == TERM_KB_ZOOM_PANE && kb_matched);
    CHECK(config_match_keybind(&dst, TERM_MOD_CTRL | TERM_MOD_SHIFT, "n", &kb_matched) == TERM_KB_NEW_WINDOW && kb_matched);
    CHECK(src.bg == dst.bg);
    CHECK(src.fg == dst.fg);
    CHECK(src.cursor == dst.cursor);
    CHECK(src.selection == dst.selection);
    CHECK(src.accent == dst.accent);
    CHECK(src.tab_bg == dst.tab_bg);
    CHECK(src.tab_active_bg == dst.tab_active_bg);
    CHECK(src.pane_border == dst.pane_border);
    CHECK(src.pane_active_border == dst.pane_active_border);
    CHECK(memcmp(src.palette, dst.palette, sizeof(src.palette)) == 0);

    /* Default config also round-trips identically */
    eff_buf = NULL;
    eff_len = 0;
    mf = open_memstream(&eff_buf, &eff_len);
    CHECK(mf != NULL);
    config_print_effective(&def, mf);
    CHECK(fclose(mf) == 0);
    config_init_defaults(&dst);
    CHECK(config_parse_string(&dst, eff_buf));
    free(eff_buf);
    CHECK(memcmp(&def, &dst, sizeof(def)) == 0);
}

int main(void)
{
    test_defaults();
    test_themes();
    test_theme_and_hex_overrides();
    test_booleans_strings_and_clamping();
    test_keybinds();
    test_comments_whitespace_and_malformed();
    test_file_and_xdg_resolution();
    test_list_themes_and_effective_roundtrip();
    printf("test_config: all tests passed\n");
    return 0;
}
