# Architecture

`terminal` (v0.5.0) is a standalone native Linux x86-64 graphical terminal emulator written in C17 with two small NASM assembly modules, using SDL3, SDL3_ttf, FriBidi, HarfBuzz, libpng, and zlib.

## Core Principles

1. **Engine isolation:** `termcore` (assembly + UTF-8 + parser + screen + reflow + BiDi/ligatures + Kitty graphics + terminal engine) never calls SDL or process/PTY APIs. Every engine subsystem is unit-testable and fuzzable headless.
2. **Thread separation:** Only the UI thread touches terminal engines, screen models, workspace trees, and SDL state. Each pane owns a dedicated I/O thread for `poll()`/`eventfd()` transfers on its PTY master fd.
3. **Non-blocking UI:** The UI thread never blocks on PTY reads or writes, sleeps cleanly via `SDL_WaitEvent` when idle (0% CPU when cursor blink and visual bell are inactive), and uses bounded timeouts only for cursor blink, active 120 ms visual bell flashes, or active `?2026` synchronized-output holds.
4. **Untrusted output:** All PTY bytes, parameters, strings, URIs, Base64 payloads, PNG/zlib images, and titles are bounded and sanitized. Automatic replies emit fixed formats and drop safely under backpressure.

## Layering & Libraries

```text
+-------------------------------------------------------------------+
| terminal executable (src/main.c, src/frontend/*.c)                |
|   config.c, layout.c, window.c, font.c, sprites.c,                |
|   renderer.c, input.c                                             |
|   SDL3 window, GPU glyph atlas, multi-tab/split workspace         |
+------------------------------+------------------------------------+
                               |
          +--------------------+--------------------+
          v                                         v
+------------------------+             +----------------------------+
| termpty                |             | termcore                   |
|   src/process/pty.c    |             |   termasm (OBJECT lib):    |
|   src/process/child.c  |             |     src/assembly/syscall   |
|   src/process/io_thread|             |     src/assembly/scan      |
|   (POSIX PTY + poll +  |             |   src/terminal/utf8.c      |
|    eventfd + rings)    |             |   src/terminal/parser.c    |
|                        |             |   src/terminal/screen.c    |
|                        |             |   src/terminal/bidi.c      |
|                        |             |   src/terminal/graphics.c  |
|                        |             |   src/terminal/terminal.c  |
|                        |             |   + FriBidi + HarfBuzz     |
|                        |             |   + libpng + zlib          |
+------------------------+             +----------------------------+
```

- `termasm` is a separate `OBJECT` library so NASM never receives C/pkg-config compiler flags (such as `-pthread` from HarfBuzz's `.pc` file or `-fsanitize=...`).
- `termcore` links `PkgConfig::BIDI_PKG` (`harfbuzz`, `fribidi`) and `PkgConfig::GFX_PKG` (`libpng`, `zlib`) publicly and has zero dependency on SDL3, POSIX threads, or PTY APIs. It is linked directly by `test_asm`, `test_utf8`, `test_parser`, `test_screen`, `test_reflow`, `test_bidi`, `test_graphics`, `bench_scan`, and `fuzz_terminal`.
- `termpty` manages PTY allocation, child `fork`/`execve`, cleanup, and the per-pane background I/O thread. It is linked by `test_pty`, `pty_relay`, and `terminal`.
- `test_config` compiles `src/frontend/config.c` directly with zero extra libraries.
- `test_sprites` compiles `src/frontend/sprites.c` with `SDL3` and `m`.
- `terminal` links `termpty`, `termcore`, `SDL3`, `SDL3_ttf`, `Threads::Threads`, and `m`.

## Threading & Data Flow

```text
UI thread (per pane)                        I/O thread (1 per pane)
+---------------------------+              +------------------------+
| SDL events -> input.c ----|--> outbound -|-> write(master_fd)     |
| terminal_feed() <---------|--- inbound <-|-- read(master_fd)      |
|   -> TerminalScreen       |  (256 KiB)   | poll(master, eventfd)  |
|   -> TerminalGraphics     |              |                        |
| renderer (batched atlas)  |<- SDL event -|                        |
+---------------------------+              +------------------------+
```

### Wakeup Coalescing & Backpressure

- `inbound` and `outbound` are bounded 256 KiB mutex-protected ring buffers (`TERMINAL_IO_INBOUND_CAP`, `TERMINAL_IO_OUTBOUND_CAP`).
- Master fd is `O_NONBLOCK`. Each I/O thread polls `POLLIN` only while `inbound` has free space and `POLLOUT` only while `outbound` has queued bytes.
- When `eof_seen || (in_avail == 0 && !have_out)`, `pollfd.fd` for the master is set to `-1` so Linux `POLLHUP`/`POLLERR` cannot spin the I/O thread while `inbound` is full.
- `event_pending` coalesces wakeups: the I/O thread invokes `wake_ui_cb` (`SDL_PushEvent`) only on `false -> true`.
- `io_thread_drain_inbound()` copies up to 64 KiB into a UI-local buffer, clears `event_pending` only if `inbound` is empty, wakes `eventfd` when transitioning from full to non-full, and releases the mutex **before** calling `terminal_feed()`.
- `outbound` writes never block the UI: large pastes drain incrementally via per-pane `TermPasteQueue`, and automatic replies pass `drop_if_full = true`.

## Process & PTY Lifecycle

1. `main()` loads `TerminalAppConfig` via `config_load_default()`, calls `setlocale(LC_CTYPE, "")`, ignores `SIGPIPE`, and spawns the initial PTY **before `SDL_Init`** so `fork()` happens while single-threaded.
2. Parent creates master via `posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)`, `grantpt`, `unlockpt`, `ptsname_r`, sets `O_NONBLOCK`, configures `TIOCSWINSZ`, opens a `pipe2(O_CLOEXEC)` error pipe, and resolves paths strictly before `fork()`:
   - `pty_spawn_ex()` resolves shell (`opts->shell_path` -> executable `$SHELL` -> `"/bin/bash"`), while `pty_spawn(NULL)` preserves its `"/bin/bash"` default.
   - When `shell_integration` is enabled and `integration_dir` exists (discovered from `$XDG_DATA_HOME/terminal/shell-integration`, `$HOME/.local/share/terminal/shell-integration`, `./assets/shell-integration`, `../assets/shell-integration`, or `SDL_GetBasePath()/../share/terminal/shell-integration`), the parent prepares `bash --rcfile <abs>/bash-init.sh` (Bash) or `ZDOTDIR=<abs>/zsh` + `TERMINAL_ORIG_ZDOTDIR` (Zsh) via `realpath()`.
   - `fish.fish` is installed alongside them for Fish users to source.
3. Child calls only async-signal-safe functions: `setsid`, opens slave (`O_RDWR`), `TIOCSCTTY`, `dup2` to 0/1/2, `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)`, restores default signal handlers (`SIGPIPE` -> `SIG_DFL`) and clears the signal mask, `chdir` to `working_dir` (falling back to `HOME`, then current directory), injects `TERM_PROGRAM=terminal`, `TERM_PROGRAM_VERSION=0.5.0`, and any Zsh integration env vars via a stack-allocated pointer array (zero heap allocation, deduplicating pre-existing entries), and calls `execve(...)`.
4. Slave termios enables `IUTF8` so line erase removes whole UTF-8 characters.
5. `pty_child_cwd()` reads `/proc/<fg_pgrp_or_child_pid>/cwd` via `readlink` as a fallback when `OSC 7` has not been emitted; new tabs and splits prefer `terminal_cwd()` and fall back to `pty_child_cwd()`.
6. Closing a pane or window stops/joins **all** I/O threads (`io_thread_stop_and_join`) and reaps **all** child process groups (`pty_close_and_reap`) with zero zombies or leaks.

## Terminal Engine Subsystems

- **UTF-8 decoder (`src/terminal/utf8.c`):** Incremental decoding with maximal-subpart `U+FFFD` replacement preserving the next valid start byte.
- **Parser (`src/terminal/parser.c`):** Paul Williams DEC ANSI state machine with all 8-bit C1 (`0x80..0x9F`) transitions disabled in every state. Uses `terminal_scan_ascii` on the `GROUND` hot path. Supports lazy heap buffers for large OSC 52 payloads (`TERM_PARSER_MAX_OSC52_LEN = 1,500,000`) and APC payloads (`TERM_PARSER_MAX_APC_LEN = 16 MiB`), with `apc_dispatch` callback and `terminal_parser_destroy()`.
- **Screen model, reflow & search (`src/terminal/screen.c`):**
  - `TerminalCell` stores `codepoint` (`0` = empty/erased vs `0x20` = space), up to 2 combining marks, packed fg/bg colors, v0.2 attribute flags, `underline_color`, `underline_style` (`0..5`), `hyperlink_id`, and cell width (`0`/`1`/`2`).
  - `TerminalLine` tracks `wrapped`, `dirty`, and `prompt_mark` (`TERM_PROMPT_NONE/A/B/C/D`), preserved across reflow.
  - Per-screen 8-entry Kitty keyboard flag stack (`kbd_stack`) and monotonic `sb_dropped` eviction counter.
  - `screen_resize_reflow()` handles primary screen resizes (skips wide-char wrap padding, preserves explicit spaces up to cursor/content, safe at `1x1`, tracks cursor/`DECSC`/`CSI s`, pulls from scrollback on grow); alternate screen (`?1049`) keeps `screen_resize()`.
  - `screen_search()` scans scrollback + live screen for UTF-8 needles (case-sensitive or ASCII case-insensitive, skipping empty cells).
- **Kitty graphics (`src/terminal/graphics.c`):** Parses APC `'G'` payloads (`a=t/T/p/d/q`, chunked `m=1`/`m=0`, `f=24/32/100`, `o=z` zlib inflate) across direct (`t=d`), file (`t=f`), temp-file (`t=t`), and POSIX shared-memory (`t=s`, `shm_open`/`shm_unlink` on glibc without `-lrt`) mediums with `S`/`O` offset/size slicing. File opens enforce `O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK`, `S_ISREG`, and `<= 16 MiB` before `pread()`; `t=t` unlinks only regular paths without `/../` under `/tmp/` or `$TMPDIR/` containing `"tty-graphics-protocol"`. Source sub-rectangle cropping (`x`/`y`/`w`/`h` on `a=T`/`a=p`) is clamped and stored on `TerminalGfxPlacement.src_x/src_y/src_w/src_h`. Uses `libpng` with custom `png_error_fn`/`png_longjmp` + `setjmp` + `png_set_user_limits` + bounds-checked memory reader. Caps dimensions (`4096x4096`), payload (`16 MiB`), RGBA store (`64 MiB` with LRU eviction), and placements (`1024`). Exposes `gfx_image_count()` and `gfx_memory_bytes()` for the Inspector and is automatically pruned via `gfx_on_scrollback_prune()` on ring eviction, reflow drop, and `ED 3`.
- **BiDi & programming ligatures (`src/terminal/bidi.c`):**
  - `bidi_analyze_line_ex(cells, cols, bidi_enabled, ligatures_enabled, out)` takes a fast path on pure LTR/ASCII/CJK lines without calling FriBidi.
  - For RTL/mixed lines, runs FriBidi (`FRIBIDI_PAR_LTR` base direction) with atomic wide-char pairs, bijective `v2l`/`l2v` maps, and HarfBuzz/SDL3_ttf shaping in logical order preserving combining marks and ZWNJ (`U+200C`).
  - When `ligatures_enabled` is true, scans LTR code runs for contiguous operator sequences (`! # $ % & * + - . / : ; < = > ? @ \ ^ | ~`) of length `2..8` with identical fg/bg/attributes/`hyperlink_id`/`underline_style`/`underline_color`, emitting `BidiRun{ is_rtl=false, needs_shaping=true, is_ligature=true }`.
- **Engine (`src/terminal/terminal.c`):** Wires Kitty keyboard stack, `DECRQM` (`CSI ? Ps $ p` / `CSI Ps $ p`), `CSI 18 t` text-area size query, `DECSCNM` (`?5` reverse video), monotonic `bell_count` (incremented only on standalone `BEL`), OSC 7 URL-decoded CWD tracking (`TERM_MAX_CWD_BYTES = 4096`), OSC 8 deduplicated hyperlink table (`TERM_MAX_HYPERLINKS = 2048`, `TERM_MAX_URI_BYTES = 2048`, scheme allowlist `http://`, `https://`, `file://`, `mailto:`), OSC 133 prompt marks/exit status, OSC 52 strict Base64 clipboard write callback (1 MiB cap), OSC 10/11/12 default color queries, OSC 4 palette color queries (`terminal_set_palette_color`), `terminal_clear_scrollback()` / `terminal_reset()` (synced with graphics state), undercurl/colored underline SGR, Kitty graphics APC dispatch, programmable tab stops, and sanitized window/tab titles.

## Frontend (`src/frontend/`)

- **Configuration (`config.c`):** Pure INI parser supporting 15 built-in themes (`charcoal`, `dracula`, `gruvbox`, `tokyo-night`, `light`, `catppuccin-mocha`, `nord`, `one-dark`, `solarized-dark`, `rose-pine`, `kanagawa`, `everforest`, `ayu-dark`, `monokai-pro`, `github-dark`) with `config_next_theme_name()`, custom `keybind` rules (`TERM_CFG_MAX_KEYBINDS = 64`, reverse-order `config_match_keybind()`, `TERM_KB_NOOP` unbinding), `#RRGGBB` overrides, `window_width`/`window_height`, `tab_bar_style` (`auto`/`always`/`never`), `bell_visual`, `opacity` (`0.25..1.0`), `ligatures`, `osc52_write`, `osc52_read`, `shell_integration`, `confirm_close_running`, `bold_is_bright`, safe clamping, 1 MiB regular-file check, and `config_write_example()`.
- **Workspace layout (`layout.c`):** Up to 16 tabs (`TERM_MAX_TABS`), binary split tree per tab, configurable tab bar (`auto`/`always`/`never`) with shared `workspace_tab_bar_layout()` for `+` / `×` buttons and drag reordering (`workspace_move_tab()`), `layout_hit_divider()` with DPI-scaled ~6px grab zone for drag resizing (`0.15..0.85`), non-overlapping split borders, directional focus (`Alt+Arrows`), and hit testing.
- **Window (`window.c`):** Resizable HiDPI SDL3 window sized from `cfg.window_width`/`window_height` with `SDL_SetWindowOpacity`, rect-relative grid/pixel mapping, focus tracking, and cursor shape switching (`DEFAULT`, `POINTER`, `EW_RESIZE`, `NS_RESIZE`).
- **Fonts & GPU glyph atlas (`font.c`):** Single `2048x2048` RGBA32 streaming shelf-packed glyph atlas (`TERM_ATLAS_PAD = 1`, `atlas_gen` reset tracking, white RGB + alpha tinted by `SDL_Vertex.color`), real bold/italic/bold-italic faces with resilient `font_reload()`, dedicated `NotoNaskhArabic` shaping faces + `TTF_AddFallbackFont` fallbacks, and shaped-run LRU cache for RTL Arabic/Persian and LTR programming ligatures.
- **Sprites (`sprites.c`):** Pixel-snapped geometric rendering with shared edge rounding (`floorf(x+w+0.5f)`) for Box Drawing (`U+2500..U+257F`), Block Elements (`U+2580..U+259F`), Braille (`U+2800..U+28FF`), and Powerline (`U+E0B0..U+E0B3`) — zero 1px seams across DPI scales.
- **Renderer (`renderer.c`):** Batched `SDL_RenderFillRects` backgrounds + single batched `SDL_RenderGeometry` call for atlas glyphs per pane, `sprite_draw()` for geometric sprites, Kitty Graphics texture cache (`z < 0` behind text, `z >= 0` over text, `src_x/y/w/h` source-rect cropping, LRU cap 256), `SGR 4:1..5` underlines (including sine-wave curly undercurl) with `underline_color`, `?5` reverse-video fg/bg swap, subtle 120 ms visual bell tint flash, shaped RTL/ligature runs, translucent block cursor over shaped RTL runs, OSC 8 hover underline, tab bar `+`/`×` buttons with hover highlights and UTF-8-safe titles, themed right-click context menu overlay (10 actions), `Ctrl+Shift+I` semi-transparent Terminal Inspector HUD (grid, scrollback, cursor, modes `DECCKM`/`DECTCEM`/`ALT`/`BP`/`MOUSE`/`SGR`/`FOCUS`/`SYNC`/`REV`/`KITTY_KBD`, CWD, exit code, theme/font/scale, atlas stats, Kitty gfx stats, bell state), `Ctrl+Shift+F` search bar + match highlights, `bold_is_bright`, and `?2026` synchronized output hold (200 ms ceiling).
- **Input (`input.c`):** `config_match_keybind()` dispatch before built-in shortcuts, `SDL_StartTextInput` deduplication, Kitty Keyboard Protocol encoding, `DECCKM`, Left Alt `ESC` prefix without breaking `AltGr`, tab/split/zoom/reload/search/prompt-jump/inspector/theme-cycle shortcuts, split-divider drag resizing, tab drag-reorder / `+` / `×` / middle-click close, right-click context menu interaction, mouse reporting (`?9`/`?1000`/`?1002`/`?1003`/`?1006`; `Shift` bypass), `?1004` focus events across window/mouse/keyboard switches, BiDi- and ligature-aware selection mapping, safe OSC 8 `Ctrl+Click` launcher (scheme allowlist + control strip + double-fork `setsid` + `execvp("xdg-open")`, never `system()`), and paste safety.

## Security Model

1. Parser bounds CSI params (16 params, 8 sub-params, clamped `0..65535`), general strings (4096 B), OSC 52 (`1,500,000` B raw / `1 MiB` decoded), and APC (`16 MiB` raw).
2. Replies (`DSR`, `DA`, `DA2`, `XTVERSION`, Kitty keyboard `? u`, Kitty graphics `OK`/error, `OSC 10/11/12`) emit fixed/sanitized formats only, drop on full `outbound`, and are rate-limited.
3. OSC 52 read queries (`?`) are ignored by default (`osc52_read = false`).
4. OSC 8 hyperlinks allow only `http://`, `https://`, `file://`, and `mailto:`, strip controls, cap at 2048 B / 2048 entries, and launch strictly via `execvp("xdg-open", ...)`.
5. Kitty Graphics enforces `O_NOFOLLOW` + `S_ISREG` + `<= 16 MiB` before `pread()` on `t=f`/`t=t`, unlinks `t=t` files only when regular without `/../` under `/tmp/` or `$TMPDIR/` containing `"tty-graphics-protocol"`, validates single-segment POSIX names before `shm_open`/`shm_unlink` on `t=s`, caps dimensions (`4096x4096`) with overflow-safe math, bounds zlib inflation, uses `png_set_error_fn`/`setjmp` against corrupt PNGs, and enforces a 64 MiB LRU budget.
6. `OSC 7` CWD payloads validate `file://`, URL-decode safely, strip C0/DEL/UTF-8 C1 without splitting multibyte UTF-8, and cap at 4096 bytes.
7. Window/tab titles strip C0/DEL/C1 and cap at 512 bytes; `config_load_file()` enforces a regular-file check and 1 MiB cap.
8. Terminal contents and keystrokes are never logged.
