# terminal

A standalone native Linux x86-64 graphical terminal emulator written in C17 with two narrow NASM assembly modules (`syscall.asm` and `scan.asm`), using SDL3, SDL3_ttf, FriBidi, and HarfBuzz.

## Features (v0.3.0)

- **Multi-tab & split panes:** Up to 16 tabs with a binary split tree per tab, crisp active/inactive borders, compact auto-hidden tab bar (hidden when only 1 tab is open), mouse focus & tab clicking, and full per-pane PTY/I/O-thread isolation
- **Native POSIX PTY:** Bash (or configured `shell`) over `posix_openpt` + `fork` (no `libutil`), non-blocking `poll()` + `eventfd()` I/O thread per pane with bounded 256 KiB ring buffers, wakeup coalescing, and 0% idle CPU (when cursor blink is off)
- **Persian / Arabic BiDi & shaping:** FriBidi logical/visual reordering (`v2l`/`l2v` bijective maps, zero-overhead fast path on pure LTR/ASCII/CJK lines, atomic wide-char pairs) paired with HarfBuzz shaping via SDL3_ttf (`TTF_SetFontDirection`), dedicated `NotoNaskhArabic` faces with fallback, shaped Persian tab titles, visual cursor mapping, and BiDi-aware selection copy
- **Primary screen reflow:** Unwraps/re-wraps soft-wrapped lines across window and split resizes without phantom spaces, preserves wide-char boundaries (safe down to `1x1`), tracks cursor and saved cursor slots, trims trailing blanks into scrollback, and keeps alternate screen (`?1049`) non-reflowing
- **Expanded VT / XTerm protocol (v0.2):** `DECSCUSR` cursor styles (block/underline/bar, steady/blink), programmable tab stops (`HTS`/`TBC`/`CHT`/`CBT`), `RIS` (`ESC c`), `DECSTR` (`CSI ! p`), `DECALN` (`ESC # 8`), `HPA`/`HPR`/`VPR`, `DA2`, `XTVERSION`, mouse reporting (`?9`/`?1000`/`?1002`/`?1003`/`?1006` SGR & X10; `Shift` bypasses for selection), focus reporting (`?1004`), synchronized output (`?2026` with 200 ms safety ceiling), and SGR bold/dim/italic/underline/blink/inverse/hidden/strikethrough + 16/256/24-bit RGB colors
- **SSE2 hot-path scanner:** `terminal_scan_ascii` speeds up printable-ASCII runs >= 16 bytes by 3.5x–8.0x over scalar C at `-O2` (see [docs/ABI.md](docs/ABI.md))
- **UTF-8 & DEC ANSI parser:** Incremental decoder with maximal-subpart `U+FFFD` recovery and Paul Williams state machine with all 8-bit C1 (`0x80..0x9F`) transitions disabled in every state
- **Fonts & HiDPI:** Real regular/bold/italic/bold-italic faces (synthetic fallback if missing), `TTF_AddFallbackFont` for Arabic/Persian, CJK, and box-drawing glyphs, per-cell glyph LRU cache (2048 entries), shaped-run LRU cache (256 entries), and live zoom (`Ctrl+=`/`Ctrl+-`/`Ctrl+0`)
- **Configuration & themes:** XDG `config.ini` with 5 built-in theme presets (`charcoal`, `dracula`, `gruvbox`, `tokyo-night`, `light`), per-color `#RRGGBB` overrides, safe clamping, and live reload (`Ctrl+Shift+R`)
- **Paste safety:** `\r\n`/`\n` normalized to `\r`, strips C0 (keeps `\t`), `DEL`, and C1 controls, wraps bracketed paste (`?2004`), and confirms multi-line unbracketed pastes via `SDL_ShowMessageBox` (configurable via `confirm_multiline_paste`)

## Dependencies (Ubuntu 26.04 x86-64)

- GCC 15+ (or Clang 18+ for fuzzing)
- NASM (`elf64`)
- CMake 3.25+, Ninja, and `pkg-config`
- `libsdl3-dev` (3.x — never SDL2) and `libsdl3-ttf-dev`
- `libharfbuzz-dev` and `libfribidi-dev`
- Installed monospace font (e.g. DejaVu Sans Mono, Noto Sans Mono, Ubuntu Mono, or Liberation Mono); recommended Arabic/Persian font (`NotoNaskhArabic-Regular.ttf` / `NotoNaskhArabic-Bold.ttf`) and CJK/symbol fallbacks

## Build & Test

### Debug with ASan + UBSan

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_SANITIZE=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Runs all 8 test suites: `asm`, `utf8`, `parser`, `screen`, `reflow`, `bidi`, `config`, and `pty`.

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

Install the Release binary, SVG icon, and desktop launcher (`Native Terminal`) for the current user:

```bash
cmake --install build-release
update-desktop-database "$HOME/.local/share/applications"
```

## Keyboard & Mouse Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy selection / paste clipboard |
| `Ctrl+Shift+T` | New tab |
| `Ctrl+Shift+D` | Split pane vertically |
| `Ctrl+Shift+E` | Split pane horizontally |
| `Ctrl+Shift+W` | Close active pane (exits when last pane closes) |
| `Ctrl+Shift+R` | Hot-reload `config.ini` |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / previous tab |
| `Alt+1` .. `Alt+9` | Switch to tab 1–9 |
| `Alt+Left` / `Right` / `Up` / `Down` | Move focus between split panes |
| `Ctrl+=` / `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Zoom in / zoom out / reset font size |
| `Shift+PageUp` / `Shift+PageDown` or wheel | Scroll scrollback history |
| `Shift` + mouse click/drag/wheel | Bypass app mouse reporting (`?9`/`?1000`/`?1002`/`?1003`) for local selection/scroll |
| `Ctrl+C` / `Ctrl+D` | Passed directly to the active PTY line discipline |

## Configuration (`config.ini`)

Loaded on startup (and on `Ctrl+Shift+R`) from `$XDG_CONFIG_HOME/terminal/config.ini` if set, otherwise `$HOME/.config/terminal/config.ini`. A missing file silently falls back to defaults.

- Comments begin with `#` or `;` (inline comments require preceding whitespace so `#RRGGBB` values stay intact).
- `[sections]` are supported for organization.
- Built-in `theme` presets (case-insensitive): `charcoal` (default), `dracula`, `gruvbox`, `tokyo-night`, `light`.
- Keys parsed after `theme = ...` override individual `#RRGGBB` colors from the selected preset.

```ini
[general]
# shell = /bin/bash                # optional override (empty = /bin/bash)
scrollback_lines = 10000           # clamped 0..100000
bidi_enabled = true                # Persian/Arabic BiDi + HarfBuzz shaping
confirm_multiline_paste = true     # prompt before unbracketed multi-line paste

[appearance]
# font_path = /path/to/font.ttf    # optional monospace override (empty = auto-discover)
font_size = 15.0                   # clamped 6.0..72.0
padding_x = 8                      # clamped 0..64
padding_y = 6                      # clamped 0..64
cursor_style = 0                   # 0/block, 1/underline, 2/bar
cursor_blink = false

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
```

Booleans accept `true`/`false`, `yes`/`no`, or `1`/`0`. Invalid values and unknown keys are safely ignored without crashing.

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — layering, BiDi/shaping pipeline, multi-pane lifecycle, threading, PTY lifecycle, security model
- [docs/PROTOCOL.md](docs/PROTOCOL.md) — supported DEC ANSI / XTerm sequences, modes, reflow behavior, and known gaps
- [docs/ABI.md](docs/ABI.md) — System V AMD64 & syscall ABI notes, SSE2 algorithm, `-O2` benchmark results

## Known Limitations (v0.3.0)

- No OSC 52 clipboard access, OSC 8 hyperlinks, or programming ligatures.
- No curly/colored underlines (standard underline only) and no audible bell.
- No GUI settings panel (configured via `config.ini` + `Ctrl+Shift+R`).

## License

[MIT](LICENSE)
