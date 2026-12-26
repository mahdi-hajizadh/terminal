# terminal

A standalone native Linux x86-64 graphical terminal emulator written in C17 with two narrow NASM assembly modules (`syscall.asm` and `scan.asm`), using SDL3, SDL3_ttf, FriBidi, HarfBuzz, libpng, and zlib. Also builds and installs the embeddable `libterminal.so` shared engine library with `pkg-config` (`terminal.pc`).

## Features (v0.8.0)

- **Fluid 120Hz macOS-class UI & integrated titlebar:** Unified borderless headerbar (`integrated_titlebar = true`) with native Wayland hit-test resize edges (`6px` border, disabled when maximized) and draggable title region, anti-aliased macOS traffic-light buttons (close/minimize/maximize with hover glyphs), rounded tab pills with elevated active pill + `+`/`×`/drag-reorder, adaptive display refresh pacing (`8 ms` at 120Hz, `0.00%` idle CPU via `SDL_WaitEvent`), subtle hairline window outline, top ambient depth gradient, and inactive split-pane dimming (`inactive_pane_dim = 0.12`)
- **Smooth cursor glide, momentum scrollback & floating tactile overlays:** Frame-rate-independent 120Hz cursor glide (`smooth_cursor = true`) with rounded pill + 2-layer accent glow halo, sub-pixel momentum scrollback (`smooth_scroll = true`) with fractional trackpad deltas and fading `6px` pill overlay scrollbar, anti-aliased `SDL_RenderGeometry` vector UI primitives (`motion.c`), bottom-right floating glass toasts (`Copy`, `Theme`, `Font Zoom`, `Config Reload`, `Zoom Pane`), and shadowed rounded floating Search Bar, Context Menu, Zoom Badge, and Inspector HUD

- **Zero-config Modern CLI Toolkit & Nerd Font fallback:** Automatic integration (`cli_toolkit = true`, `TERMINAL_CLI_TOOLKIT=1`) for **`yazi`** (`y()` cwd-on-exit wrapper), **`starship`** (rounded pill caps `U+E0B4..U+E0B7` + preserved `OSC 133`/`OSC 7` hooks), **`eza`** (`ls`/`ll`/`la`/`lt` with icons & hyperlinks), **`bat`** (`catp` + `MANPAGER`), **`zoxide`** (`z`/`zi`), and **`fzf`** (dark palette + `bat`/`eza` previews + shell keybindings) across Bash, Zsh, and Fish; automatic `SymbolsNerdFontMono-Regular.ttf` fallback rendering via the GPU glyph atlas (scaled without clipping) and exact pixel-geometry reporting (`TIOCSWINSZ` `ws_xpixel`/`ws_ypixel`, `CSI 14 t`, `CSI 16 t`) for native Yazi Kitty Graphics image previews
- **Grapheme clusters (`?2027`) & full-color emoji:** Lazy bounded deduplicated grapheme store (`4096` clusters × `8` codepoints) supporting ZWJ sequences (`👨‍👩‍👧‍👦`), Regional Indicator flags (`🇮🇷`), skin tones (`👍🏽`), and VS16 width promotion (`❤️`); un-tinted `NotoColorEmoji.ttf` 256-entry RGBA texture LRU cache (`color_emoji = true`) with full UTF-8 copy via `terminal_cell_utf8()`
- **Batched GPU glyph atlas & pixel-perfect sprites:** Single `2048x2048` RGBA32 shelf-packed glyph texture atlas rendered in one batched `SDL_RenderGeometry` call and one batched `SDL_RenderFillRects` background pass per pane; pixel-snapped geometric sprites (`sprites.c`) with zero 1px seams for Box Drawing (`U+2500..U+257F`), Block Elements (`U+2580..U+259F`), Braille (`U+2800..U+28FF`), and Powerline + Starship rounded pill caps (`U+E0B0..U+E0B7`)
- **Kitty Graphics Protocol:** Inline direct (`t=d`), file (`t=f`), temp-file (`t=t`, unlinked only under `/tmp/` or `$TMPDIR/` containing `tty-graphics-protocol`), and POSIX shared-memory (`t=s`, `shm_open`/`shm_unlink`) transfers with `S`/`O` offset/size slicing, RGB (`f=24`), RGBA (`f=32`), PNG (`f=100`, `libpng`), zlib compression (`o=z`), chunked multi-APC transfers (`m=1`/`m=0`), `a=t`/`T`/`p`/`d`/`q` actions, source sub-rectangle cropping (`x`/`y`/`w`/`h`), z-index layering, scrollback pruning, strict `4096x4096` / `16 MiB` payload / `64 MiB` LRU memory / `1024` placement caps, and live Inspector telemetry
- **Kitty Keyboard Protocol:** Per-screen 8-entry flag stack (`CSI > flags u`, `< n u`, `? u`, `= flags ; mode u`) with disambiguated key encoding (`CSI codepoint ; mods u`)
- **Smart mouse selection & plain-text URL auto-detection:** Double-click word selection (`url_word_bounds_at_col()`, atomic wide chars, Persian/ZWNJ/CJK/paths), triple-click logical-line selection across soft wraps, `Alt+Drag` rectangular block selection (`terminal_extract_rect()`), and automatic plain-text URL detection (`detect_urls = true`, `http://`, `https://`, `file://`, `mailto:`, balanced parens & trailing punctuation trimming) with hover underline + `Ctrl+Click` via safe double-fork `execvp("xdg-open")`
- **Multi-tab, split panes, pane zoom & multi-window:** Up to 16 tabs with a binary split tree per tab, mouse drag-resize split dividers (`0.15..0.85`), `Ctrl+Shift+Enter` split pane zoom/maximize (`[ZOOM]` badge, context menu entry, preserves split tree ratios), `Ctrl+Shift+N` new OS window (`/proc/self/exe` + double-fork preserving CWD), configurable tab bar (`auto`/`always`/`never`) with `+`/`×`/middle-click/drag-reorder, and themed right-click context menu (11 actions)
- **Desktop notifications (`OSC 9`/`777`) & progress bar (`OSC 9;4`):** Control-stripped, capped notifications via rate-limited (1000 ms) double-fork `notify-send --` (`desktop_notifications = true`) and a crisp 3 px top-edge pane progress bar (normal/error/paused/animated indeterminate)
- **Ghostty-style CLI:** `-e`/`--command`, `-d`/`--working-directory`, `-t`/`--title`, `-c`/`--config-file`, `--theme`, `--font-size`, `--opacity`, `--list-themes`/`+list-themes`, `--show-config`/`+show-config`, `--validate-config`/`+validate-config`, `-h`/`--help`, `-v`/`--version`; direct `exec_argv` execution via async-signal-safe PATH lookup without an intermediate shell
- **Built-in Terminal Inspector (`Ctrl+Shift+I`):** Semi-transparent live HUD panel showing active pane grid, scrollback, cursor, modes (`DECCKM`, `DECTCEM`, `ALT`, `BP`, `MOUSE`, `SGR`, `FOCUS`, `SYNC`, `REV`, `KITTY_KBD`, `GRAPHEME(?2027)`, `DECSLRM(?69)`), `Progress` state, CWD, exit code, theme/font/DPI scale, GPU atlas usage, Kitty graphics counts/memory, and bell status
- **Zero-config shell integration & CWD inheritance:** Automatic Bash (`bash-init.sh` via `--rcfile`), Zsh (`zsh/.zshrc` via `ZDOTDIR` + `TERMINAL_ORIG_ZDOTDIR`), and Fish (`fish/vendor_conf.d/terminal-shell-integration.fish` via `XDG_DATA_DIRS`) integration preserving user startup files; `OSC 7` URL-decoded CWD tracking (with `/proc/<pgrp>/cwd` fallback) inherited by new tabs/splits/windows; `TERM_PROGRAM=terminal`, `TERM_PROGRAM_VERSION=0.8.0`, prompt jumping (`Ctrl+Shift+Up`/`Down`), and running-command close confirmation (`confirm_close_running`)
- **Persian / Arabic BiDi & programming ligatures:** FriBidi logical/visual reordering (`v2l`/`l2v` bijective maps, zero-overhead fast path on pure LTR/ASCII/CJK lines, atomic wide-char pairs), HarfBuzz shaping via SDL3_ttf (`TTF_SetFontDirection`), dedicated `NotoNaskhArabic` faces with fallback, shaped Persian tab titles, visual cursor mapping, BiDi-aware selection copy, and LTR programming operator ligatures (`bidi_analyze_line_ex`, configurable via `ligatures = true`)
- **Expanded VT / XTerm protocol:** `XTGETTCAP` (`DCS + q`), `DECSLRM` (`?69` left/right margins), `DECRQM` (`CSI ? Ps $ p`, `CSI Ps $ p`), `CSI 14 t` / `CSI 16 t` / `CSI 18 t`, `DECSCNM` (`?5`), visual bell flash (`bell_visual`, monotonic `BEL` counter), `DECSCUSR`, programmable tab stops (`HTS`/`TBC`/`CHT`/`CBT`), `RIS`, `DECSTR`, `DECALN`, `HPA`/`HPR`/`VPR`, `DA2`, `XTVERSION` (`terminal 0.8.0`), mouse reporting (`?9`/`?1000`/`?1002`/`?1003`/`?1006`; `Shift` bypasses for selection), focus reporting (`?1004`), synchronized output (`?2026`), `OSC 4`/`8`/`10`/`11`/`12`/`52`/`133`, SGR bold/dim/italic/underline/blink/inverse/hidden/strikethrough, undercurl & colored underlines (`SGR 4:0..5`, `58`/`59`), and 16/256/24-bit RGB colors
- **SSE2 hot-path scanner & verified throughput:** `terminal_scan_ascii` speeds up printable-ASCII runs >= 16 bytes by 3.4x–7.1x over scalar C at `-O2`; full engine throughput (`bench_throughput`) hits ~82.4 MiB/s plain ASCII, ~123.8 MiB/s dense TrueColor SGR, and ~11.8 ms 10k-line reflow (see [docs/BENCHMARKS.md](docs/BENCHMARKS.md))
- **Embeddable `libterminal.so`:** PIC-clean shared engine library (`libterminal.so.0.8.0`, `SONAME libterminal.so.0`, zero `TEXTREL`, `GNU_STACK RW`) installed with `include/terminal/*.h` and `pkgconfig/terminal.pc`
- **Configuration, custom keybinds & 15 themes:** XDG `config.ini` with 15 built-in themes (`charcoal`, `dracula`, `gruvbox`, `tokyo-night`, `light`, `catppuccin-mocha`, `nord`, `one-dark`, `solarized-dark`, `rose-pine`, `kanagawa`, `everforest`, `ayu-dark`, `monokai-pro`, `github-dark`), live `Ctrl+Alt+T` theme cycling, Ghostty-style `keybind = ...` remapping & `noop` unbinding (up to 64 rules), `window_width`/`window_height`, `tab_bar_style`, `bell_visual`, `desktop_notifications`, `detect_urls`, `color_emoji`, per-color `#RRGGBB` overrides, window `opacity`, `bold_is_bright`, safe clamping, and live reload (`Ctrl+Shift+R`)
- **Native POSIX PTY & paste safety:** Non-blocking `poll()` + `eventfd()` I/O thread per pane with bounded 256 KiB ring buffers, wakeup coalescing, 0% idle CPU (blink/visual bell/indeterminate progress inactive), paste control-byte stripping, bracketed paste (`?2004`), and multi-line unbracketed paste confirmation

## Dependencies (Ubuntu 26.04 x86-64)

- GCC 15+ (or Clang 18+ for fuzzing)
- NASM (`elf64`)
- CMake 3.25+, Ninja, and `pkg-config`
- `libsdl3-dev` (3.x — never SDL2) and `libsdl3-ttf-dev`
- `libharfbuzz-dev`, `libfribidi-dev`, `libpng-dev`, and `zlib1g-dev`
- Installed monospace font (e.g. DejaVu Sans Mono, Noto Sans Mono, Ubuntu Mono, or Liberation Mono); recommended `SymbolsNerdFontMono-Regular.ttf` (Nerd Font icons), `NotoColorEmoji.ttf`, and `NotoNaskhArabic-Regular.ttf` / `NotoNaskhArabic-Bold.ttf`

## Build & Test

### Debug with ASan + UBSan

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_SANITIZE=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Runs all 13 test suites: `asm`, `utf8`, `parser`, `screen`, `reflow`, `bidi`, `graphics`, `url`, `config`, `cli`, `pty`, `sprites`, and `motion`.

Verify non-executable stack (`RW`) and zero text relocations on `libterminal.so`:

```bash
readelf -lW build/terminal | grep GNU_STACK
readelf -lW build/libterminal.so.0.8.0 | grep GNU_STACK
readelf -d build/libterminal.so.0.8.0 | grep TEXTREL  # empty
```

### Release (`-O2`) & Benchmarks

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build-release
ctest --test-dir build-release --output-on-failure
./build-release/bench_throughput
./build-release/bench_scan
```

### Fuzzing (`terminal_feed` with Clang libFuzzer)

```bash
cmake -S . -B build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_FUZZ=ON
cmake --build build-fuzz
./build-fuzz/fuzz_terminal -max_total_time=30
```

### CLI Usage

```bash
terminal --help
terminal --version
terminal --list-themes                  # alias: +list-themes
terminal --show-config                  # alias: +show-config
terminal --validate-config              # alias: +validate-config
terminal --theme dracula --opacity 0.92 --font-size 14 -d ~/src -t "Dev"
terminal -e htop                        # passes remaining args verbatim (no shell)
```

### Run & Install as Desktop App + `libterminal`

```bash
cmake --install build-release
update-desktop-database "$HOME/.local/share/applications"
```

Installs `~/.local/bin/terminal`, `libterminal.so*`, `include/terminal/*.h`, `lib/pkgconfig/terminal.pc`, desktop launcher, SVG icon, and shell-integration files for Bash (`bash.sh`, `bash-init.sh`), Zsh (`zsh/.zshrc`), Fish (`fish/vendor_conf.d/terminal-shell-integration.fish` plus legacy `fish.fish`), and the modern CLI toolkit loaders (`cli-tools.sh`, `cli-tools.fish`). Shell integration (`OSC 133` + `OSC 7`) and CLI toolkit integration (`TERMINAL_CLI_TOOLKIT=1`) are enabled automatically with zero configuration while preserving user startup files.

## Keyboard & Mouse Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy selection / paste clipboard |
| `Ctrl+Shift+F` | Toggle scrollback search bar (`Enter` next, `Shift+Enter` prev, `Esc` close) |
| `Ctrl+Shift+Up` / `Ctrl+Shift+Down` | Jump to previous / next OSC 133 prompt |
| `Ctrl+Shift+T` / `Ctrl+Shift+N` | New tab / new OS window |
| `Ctrl+Shift+D` / `Ctrl+Shift+E` | Split pane vertically / horizontally |
| `Ctrl+Shift+Enter` | Toggle split pane zoom / maximize |
| `Ctrl+Shift+W` | Close active pane (exits when last pane closes; prompts if command running) |
| `Ctrl+Shift+I` | Toggle live Terminal Inspector HUD |
| `Ctrl+Alt+T` | Cycle built-in theme (15 presets; syncs `OSC 10/11/12` & `OSC 4`) |
| `Ctrl+Shift+R` | Hot-reload `config.ini` (respects `--config-file`) |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / previous tab |
| `Alt+1` .. `Alt+9` | Switch to tab 1–9 |
| `Alt+Left` / `Right` / `Up` / `Down` | Move focus between split panes |
| `Ctrl+=` / `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Zoom in / zoom out / reset font size |
| `Shift+PageUp` / `Shift+PageDown` or wheel | Scroll scrollback history |
| Double-click / triple-click | Select word (atomic wide chars) / select logical wrapped line |
| `Alt+Drag` | Rectangular / block column selection |
| Drag split divider | Resize split pane ratio (`0.15..0.85`) |
| Drag tab / click `+` or `×` / middle-click tab | Reorder tabs / new tab / close tab |
| Right-click (hold `Shift` when mouse tracking is active) | Open context menu (11 actions incl. `Zoom Pane`) |
| `Ctrl+Click` | Open hovered OSC 8 hyperlink or plain-text URL via `xdg-open` |
| `Shift` + mouse click/drag/wheel | Bypass app mouse reporting (`?9`/`?1000`/`?1002`/`?1003`) for local selection/scroll |
| `Ctrl+C` / `Ctrl+D` | Passed directly to the active PTY line discipline |

## Configuration (`config.ini`)

Loaded on startup (and on `Ctrl+Shift+R`) from `--config-file`, else `$XDG_CONFIG_HOME/terminal/config.ini`, else `$HOME/.config/terminal/config.ini`. Inspect the active resolved config anytime with `terminal --show-config`.

- Comments begin with `#` or `;` (inline comments require preceding whitespace so `#RRGGBB` values stay intact).
- `[sections]` are supported for organization.
- Built-in `theme` presets (case-insensitive, 15 total): `charcoal` (default), `dracula`, `gruvbox`, `tokyo-night`, `light`, `catppuccin-mocha`, `nord`, `one-dark`, `solarized-dark`, `rose-pine`, `kanagawa`, `everforest`, `ayu-dark`, `monokai-pro`, `github-dark`.
- Multiple `keybind = <mods>+<key>=<action>` lines are supported (up to 64 rules, later rules override earlier ones). Actions include `new_tab`, `new_window`, `close_pane`, `split_right`, `split_down`, `zoom_pane`, `next_tab`, `prev_tab`, `focus_left`/`right`/`up`/`down`, `copy`, `paste`, `search`, `prompt_prev`/`next`, `zoom_in`/`out`/`reset`, `reload_config`, `toggle_inspector`, `cycle_theme`, `clear_scrollback`, `reset_terminal`, and `noop`/`unbind`/`ignore`.

```ini
[general]
# shell = /bin/bash                # optional override (empty = $SHELL, fallback /bin/bash)
scrollback_lines = 10000           # clamped 0..100000
bidi_enabled = true                # Persian/Arabic BiDi + HarfBuzz shaping
ligatures = true                   # LTR programming operator ligatures
shell_integration = true           # zero-config OSC 133/7 shell integration
cli_toolkit = true                 # auto-load yazi/starship/eza/bat/zoxide/fzf
confirm_multiline_paste = true     # prompt before unbracketed multi-line paste
confirm_close_running = true       # prompt before closing a running command
osc52_write = true                 # allow OSC 52 clipboard writes (max 1 MiB)
osc52_read = false                 # secure default: disable OSC 52 reads
bell_visual = true                 # subtle 120ms visual bell tint flash
desktop_notifications = true       # OSC 9 / 777 via rate-limited notify-send
detect_urls = true                 # plain-text URL hover/Ctrl+Click detection
color_emoji = true                 # full-color NotoColorEmoji rendering

[appearance]
# font_path = /path/to/font.ttf    # optional monospace override (empty = auto-discover)
font_size = 15.0                   # clamped 6.0..72.0
window_width = 920                 # clamped 320..3840
window_height = 580                # clamped 200..2160
tab_bar_style = auto               # auto (show when >1 tab), always, never
integrated_titlebar = true         # unified borderless headerbar + traffic lights
smooth_cursor = true               # 120Hz exponential cursor glide + soft glow
smooth_scroll = true               # sub-pixel momentum scroll + overlay scrollbar
inactive_pane_dim = 0.12           # dim veil on unfocused split panes (0.0..0.6)
opacity = 1.0                      # window opacity, clamped 0.25..1.0
padding_x = 8                      # clamped 0..64
padding_y = 6                      # clamped 0..64
cursor_style = 0                   # 0/block, 1/underline, 2/bar
cursor_blink = false
bold_is_bright = false             # map bold ANSI 0..7 to bright 8..15

[colors]
theme = charcoal
# background = #181A1F             # alias: bg
# foreground = #D8DEE9             # alias: fg
# cursor = #5E81AC
# selection = #365273
# accent = #61AFEF
# tab_bg = #121418
# tab_active_bg = #1E222A
# pane_border = #2C313A
# pane_active_border = #5E81AC
# color0 = #282C34                 # color0..color15 ANSI palette overrides

# [keybinds]
# keybind = ctrl+shift+enter=zoom_pane
# keybind = ctrl+shift+n=new_window
# keybind = ctrl+shift+w=noop      # unbind default shortcut
```

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — layering, `libterminal.so`, GPU atlas, color emoji, sprites, Kitty graphics, BiDi/ligature pipeline, multi-pane/zoom lifecycle, threading, PTY lifecycle, security model
- [docs/PROTOCOL.md](docs/PROTOCOL.md) — supported DEC ANSI / XTerm / Kitty sequences, `?2027` grapheme clusters, `XTGETTCAP`, `DECSLRM`, `OSC 7/8/9/10/11/12/52/133/777`, reflow behavior, and known gaps
- [docs/BENCHMARKS.md](docs/BENCHMARKS.md) — Release `-O2` end-to-end throughput (`bench_throughput`) and SSE2 scanner microbenchmark (`bench_scan`) results
- [docs/ABI.md](docs/ABI.md) — System V AMD64 & syscall ABI notes and SSE2 `terminal_scan_ascii` algorithm

## Known Limitations (v0.8.0)

- No Sixel graphics, audible bell, or GUI settings panel (configured via `config.ini` + `Ctrl+Shift+R`).

## License

[MIT](LICENSE)