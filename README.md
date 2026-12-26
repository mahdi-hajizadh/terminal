# terminal

A standalone native Linux x86-64 graphical terminal emulator written in C17 with two narrow NASM assembly modules (`syscall.asm` and `scan.asm`), using SDL3, SDL3_ttf, FriBidi, HarfBuzz, libpng, and zlib.

## Features (v0.5.0)

- **Batched GPU glyph atlas & pixel-perfect sprites:** Single `2048x2048` RGBA32 shelf-packed glyph texture atlas rendered in one batched `SDL_RenderGeometry` call and one batched `SDL_RenderFillRects` background pass per pane; pixel-snapped geometric sprites (`sprites.c`) with zero 1px seams for Box Drawing (`U+2500..U+257F`), Block Elements (`U+2580..U+259F`), Braille (`U+2800..U+28FF`), and Powerline (`U+E0B0..U+E0B3`)
- **Kitty Graphics Protocol:** Inline direct (`t=d`), file (`t=f`), temp-file (`t=t`, unlinked only under `/tmp/` or `$TMPDIR/` containing `tty-graphics-protocol`), and POSIX shared-memory (`t=s`, `shm_open`/`shm_unlink`) transfers with `S`/`O` offset/size slicing, RGB (`f=24`), RGBA (`f=32`), PNG (`f=100`, `libpng`), zlib compression (`o=z`), chunked multi-APC transfers (`m=1`/`m=0`), `a=t`/`T`/`p`/`d`/`q` actions, source sub-rectangle cropping (`x`/`y`/`w`/`h`), z-index layering, scrollback pruning, strict `4096x4096` / `16 MiB` payload / `64 MiB` LRU memory / `1024` placement caps, and live Inspector telemetry
- **Kitty Keyboard Protocol:** Per-screen 8-entry flag stack (`CSI > flags u`, `< n u`, `? u`, `= flags ; mode u`) with disambiguated key encoding (`CSI codepoint ; mods u`)
- **Multi-tab & split panes with desktop polish:** Up to 16 tabs with a binary split tree per tab, crisp active/inactive borders, mouse drag-resize split dividers (`EW`/`NS` resize cursors, clamped `0.15..0.85`), configurable tab bar (`auto`/`always`/`never`) with `+` new-tab button, `×` close button, middle-click close, and horizontal drag-to-reorder tabs, plus a themed right-click context menu (`Copy`, `Paste`, `Split Right`, `Split Down`, `New Tab`, `Search`, `Cycle Theme`, `Clear Scrollback`, `Inspector`, `Close Pane`)
- **Built-in Terminal Inspector (`Ctrl+Shift+I`):** Semi-transparent live HUD panel showing active pane grid, scrollback, cursor, terminal modes (`DECCKM`, `DECTCEM`, `ALT`, `BP`, `MOUSE`, `SGR`, `FOCUS`, `SYNC`, `REV`, `KITTY_KBD`), CWD, exit code, theme/font/DPI scale, GPU atlas usage, Kitty graphics counts/memory, and bell status
- **Zero-config shell integration & CWD inheritance:** Automatic Bash (`bash-init.sh` via `--rcfile`) and Zsh (`zsh/.zshrc` via `ZDOTDIR` + `TERMINAL_ORIG_ZDOTDIR`) integration preserving user startup files, plus installed `fish.fish` for Fish; `OSC 7` URL-decoded CWD tracking (with `/proc/<pgrp>/cwd` fallback) inherited by new tabs and splits; `TERM_PROGRAM=terminal`, `TERM_PROGRAM_VERSION=0.5.0`, prompt jumping (`Ctrl+Shift+Up`/`Down`), and running-command close confirmation (`confirm_close_running`)
- **Persian / Arabic BiDi & programming ligatures:** FriBidi logical/visual reordering (`v2l`/`l2v` bijective maps, zero-overhead fast path on pure LTR/ASCII/CJK lines, atomic wide-char pairs), HarfBuzz shaping via SDL3_ttf (`TTF_SetFontDirection`), dedicated `NotoNaskhArabic` faces with fallback, shaped Persian tab titles, visual cursor mapping, BiDi-aware selection copy, and LTR programming operator ligatures (`bidi_analyze_line_ex`, configurable via `ligatures = true`)
- **OSC 8 hyperlinks, OSC 10/11/12 & OSC 4 colors, OSC 52 clipboard & OSC 133:** Clickable sanitized hyperlinks (`http://`, `https://`, `file://`, `mailto:`, `Ctrl+Click` via safe `fork`+`execvp("xdg-open")`), dynamic default (`OSC 10/11/12`) and palette (`OSC 4;idx;?`) color queries synced with theme cycling, and write-only default OSC 52 clipboard (1 MiB Base64 cap)
- **In-terminal scrollback search:** `Ctrl+Shift+F` overlay bar with `Enter`/`Shift+Enter` navigation, match counter, and visible match highlighting across scrollback + live screen
- **Primary screen reflow:** Unwraps/re-wraps soft-wrapped lines across resizes without phantom spaces, preserves wide-char boundaries (safe down to `1x1`), tracks cursor and saved cursor slots, keeps alternate screen (`?1049`) non-reflowing
- **Expanded VT / XTerm protocol:** `DECRQM` (`CSI ? Ps $ p`, `CSI Ps $ p`), `CSI 18 t` text-area size query, `DECSCNM` (`?5` reverse video), visual bell flash (`bell_visual`, monotonic `BEL` counter), `DECSCUSR`, programmable tab stops (`HTS`/`TBC`/`CHT`/`CBT`), `RIS`, `DECSTR`, `DECALN`, `HPA`/`HPR`/`VPR`, `DA2`, `XTVERSION`, mouse reporting (`?9`/`?1000`/`?1002`/`?1003`/`?1006`; `Shift` bypasses for selection), focus reporting (`?1004`), synchronized output (`?2026`), SGR bold/dim/italic/underline/blink/inverse/hidden/strikethrough, undercurl & colored underlines (`SGR 4:0..5`, `58`/`59`), and 16/256/24-bit RGB colors
- **SSE2 hot-path scanner:** `terminal_scan_ascii` speeds up printable-ASCII runs >= 16 bytes by 3.5x–8.0x over scalar C at `-O2` (see [docs/ABI.md](docs/ABI.md))
- **Configuration, custom keybinds & 15 themes:** XDG `config.ini` with 15 built-in themes (`charcoal`, `dracula`, `gruvbox`, `tokyo-night`, `light`, `catppuccin-mocha`, `nord`, `one-dark`, `solarized-dark`, `rose-pine`, `kanagawa`, `everforest`, `ayu-dark`, `monokai-pro`, `github-dark`), live `Ctrl+Alt+T` theme cycling, Ghostty-style `keybind = ...` remapping & `noop` unbinding (up to 64 rules), `window_width`/`window_height`, `tab_bar_style`, `bell_visual`, per-color `#RRGGBB` overrides, window `opacity`, `bold_is_bright`, safe clamping, and live reload (`Ctrl+Shift+R`)
- **Native POSIX PTY & paste safety:** Non-blocking `poll()` + `eventfd()` I/O thread per pane with bounded 256 KiB ring buffers, wakeup coalescing, 0% idle CPU (blink off and no active visual bell), paste control-byte stripping, bracketed paste (`?2004`), and multi-line unbracketed paste confirmation

## Dependencies (Ubuntu 26.04 x86-64)

- GCC 15+ (or Clang 18+ for fuzzing)
- NASM (`elf64`)
- CMake 3.25+, Ninja, and `pkg-config`
- `libsdl3-dev` (3.x — never SDL2) and `libsdl3-ttf-dev`
- `libharfbuzz-dev`, `libfribidi-dev`, `libpng-dev`, and `zlib1g-dev`
- Installed monospace font (e.g. DejaVu Sans Mono, Noto Sans Mono, Ubuntu Mono, or Liberation Mono); recommended Arabic/Persian font (`NotoNaskhArabic-Regular.ttf` / `NotoNaskhArabic-Bold.ttf`) and CJK/symbol fallbacks

## Build & Test

### Debug with ASan + UBSan

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_SANITIZE=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Runs all 10 test suites: `asm`, `utf8`, `parser`, `screen`, `reflow`, `bidi`, `graphics`, `config`, `pty`, and `sprites`.

Verify the stack is non-executable (`RW`, not `RWE`):

```bash
readelf -lW build/terminal | grep GNU_STACK
```

### Release (`-O2`) & Scanner Benchmark

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build-release
ctest --test-dir build-release --output-on-failure
./build-release/bench_scan
```

### Fuzzing (`terminal_feed` with Clang libFuzzer)

```bash
cmake -S . -B build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_FUZZ=ON
cmake --build build-fuzz
./build-fuzz/fuzz_terminal -max_total_time=30
```

### Run & Install as Desktop App

```bash
./build-release/terminal
```

Install the Release binary, SVG icon, desktop launcher (`Native Terminal`), and shell-integration scripts (`bash.sh`, `bash-init.sh`, `fish.fish`, `zsh/.zshrc`) for the current user:

```bash
cmake --install build-release
update-desktop-database "$HOME/.local/share/applications"
```

Shell integration (`OSC 133` + `OSC 7`) is enabled automatically for Bash and Zsh with zero configuration while preserving `/etc/bash.bashrc`, `~/.bashrc`, and your existing `${ZDOTDIR:-$HOME}/.zshrc`. For Fish, source the installed script from `~/.config/fish/config.fish`:

```fish
test -f "$HOME/.local/share/terminal/shell-integration/fish.fish"; and source "$HOME/.local/share/terminal/shell-integration/fish.fish"
```

## Keyboard & Mouse Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy selection / paste clipboard |
| `Ctrl+Shift+F` | Toggle scrollback search bar (`Enter` next, `Shift+Enter` prev, `Esc` close) |
| `Ctrl+Shift+Up` / `Ctrl+Shift+Down` | Jump to previous / next OSC 133 prompt |
| `Ctrl+Shift+T` | New tab |
| `Ctrl+Shift+D` | Split pane vertically |
| `Ctrl+Shift+E` | Split pane horizontally |
| `Ctrl+Shift+W` | Close active pane (exits when last pane closes; prompts if command running) |
| `Ctrl+Shift+I` | Toggle live Terminal Inspector HUD |
| `Ctrl+Alt+T` | Cycle built-in theme (15 presets; syncs `OSC 10/11/12` & `OSC 4`) |
| `Ctrl+Shift+R` | Hot-reload `config.ini` |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / previous tab |
| `Alt+1` .. `Alt+9` | Switch to tab 1–9 |
| `Alt+Left` / `Right` / `Up` / `Down` | Move focus between split panes |
| `Ctrl+=` / `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Zoom in / zoom out / reset font size |
| `Shift+PageUp` / `Shift+PageDown` or wheel | Scroll scrollback history |
| Drag split divider | Resize split pane ratio (`0.15..0.85`) |
| Drag tab / click `+` or `×` / middle-click tab | Reorder tabs / new tab / close tab |
| Right-click (hold `Shift` when mouse tracking is active) | Open context menu |
| `Ctrl+Click` | Open hovered OSC 8 hyperlink via `xdg-open` |
| `Shift` + mouse click/drag/wheel | Bypass app mouse reporting (`?9`/`?1000`/`?1002`/`?1003`) for local selection/scroll |
| `Ctrl+C` / `Ctrl+D` | Passed directly to the active PTY line discipline |

## Configuration (`config.ini`)

Loaded on startup (and on `Ctrl+Shift+R`) from `$XDG_CONFIG_HOME/terminal/config.ini` if set, otherwise `$HOME/.config/terminal/config.ini`. A missing file silently falls back to defaults.

- Comments begin with `#` or `;` (inline comments require preceding whitespace so `#RRGGBB` values stay intact).
- `[sections]` are supported for organization.
- Built-in `theme` presets (case-insensitive, 15 total): `charcoal` (default), `dracula`, `gruvbox`, `tokyo-night`, `light`, `catppuccin-mocha`, `nord`, `one-dark`, `solarized-dark`, `rose-pine`, `kanagawa`, `everforest`, `ayu-dark`, `monokai-pro`, `github-dark`.
- Keys parsed after `theme = ...` override individual `#RRGGBB` colors from the selected preset.
- Multiple `keybind = <mods>+<key>=<action>` lines are supported (up to 64 rules, later rules override earlier ones). Supported modifiers: `ctrl`, `shift`, `alt`, `super`. Actions include `new_tab`, `close_pane`, `split_right`, `split_down`, `next_tab`, `prev_tab`, `focus_left`/`right`/`up`/`down`, `copy`, `paste`, `search`, `prompt_prev`/`next`, `zoom_in`/`out`/`reset`, `reload_config`, `toggle_inspector`, `cycle_theme`, `clear_scrollback`, `reset_terminal`, and `noop`/`unbind`/`ignore` to disable a default shortcut.

```ini
[general]
# shell = /bin/bash                # optional override (empty = $SHELL, fallback /bin/bash)
scrollback_lines = 10000           # clamped 0..100000
bidi_enabled = true                # Persian/Arabic BiDi + HarfBuzz shaping
ligatures = true                   # LTR programming operator ligatures
shell_integration = true           # zero-config OSC 133/7 shell integration
confirm_multiline_paste = true     # prompt before unbracketed multi-line paste
confirm_close_running = true       # prompt before closing a running command
osc52_write = true                 # allow OSC 52 clipboard writes (max 1 MiB)
osc52_read = false                 # secure default: disable OSC 52 reads
bell_visual = true                 # subtle 120ms visual bell tint flash

[appearance]
# font_path = /path/to/font.ttf    # optional monospace override (empty = auto-discover)
font_size = 15.0                   # clamped 6.0..72.0
window_width = 920                 # clamped 320..3840
window_height = 580                # clamped 200..2160
tab_bar_style = auto               # auto (show when >1 tab), always, never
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
# keybind = ctrl+shift+i=toggle_inspector
# keybind = ctrl+alt+t=cycle_theme
# keybind = ctrl+shift+w=noop      # unbind default shortcut
```

Booleans accept `true`/`false`, `yes`/`no`, or `1`/`0`. Invalid values and unknown keys are safely ignored without crashing.

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — layering, GPU atlas, sprites, Kitty graphics, BiDi/ligature pipeline, multi-pane lifecycle, threading, PTY lifecycle, security model
- [docs/PROTOCOL.md](docs/PROTOCOL.md) — supported DEC ANSI / XTerm / Kitty sequences, OSC 8/10/11/12/52/133, reflow behavior, and known gaps
- [docs/ABI.md](docs/ABI.md) — System V AMD64 & syscall ABI notes, SSE2 algorithm, `-O2` benchmark results

## Known Limitations (v0.5.0)

- Fish shell integration script (`fish.fish`) is installed but not auto-injected on spawn; source it from `~/.config/fish/config.fish`.
- No Sixel graphics, audible bell, or GUI settings panel (configured via `config.ini` + `Ctrl+Shift+R`).

## License

[MIT](LICENSE)
