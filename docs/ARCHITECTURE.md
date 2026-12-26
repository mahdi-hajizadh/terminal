# Architecture

`terminal` (v0.8.0) is a standalone native Linux x86-64 graphical terminal emulator written in C17 with two small NASM assembly modules, using SDL3, SDL3_ttf, FriBidi, HarfBuzz, libpng, and zlib. It also builds a PIC-clean embeddable shared library (`libterminal.so.0.8.0`, `pkg-config` name `terminal`).

## Core Principles

1. **Engine isolation:** `termcore` / `libterminal.so` (assembly + UTF-8 + parser + screen + reflow + grapheme clusters + BiDi/ligatures + Kitty graphics + URL/word detection + terminal engine) never calls SDL or process/PTY APIs. Every engine subsystem is unit-testable and fuzzable headless.
2. **Thread separation:** Only the UI thread touches terminal engines, screen models, workspace trees, and SDL state. Each pane owns a dedicated I/O thread for `poll()`/`eventfd()` transfers on its PTY master fd.
3. **Non-blocking UI:** The UI thread never blocks on PTY reads or writes, sleeps cleanly via `SDL_WaitEvent` when idle (0% CPU once cursor glide, momentum scroll, scrollbar fade, toast, cursor blink, visual bell, and indeterminate progress bar settle), and paces active animations at the display's native refresh interval (`frame_interval_ms`, `8 ms` on 120Hz displays, clamped `4..16 ms`) or bounded timeouts for blink/bell/progress/`?2026` synchronized-output holds.
4. **Untrusted output:** All PTY bytes, parameters, strings, URIs, Base64 payloads, PNG/zlib images, grapheme clusters, notifications, and titles are bounded and sanitized. Automatic replies emit fixed formats and drop safely under backpressure.

## Layering & Libraries

```text
+-------------------------------------------------------------------+
| terminal executable (src/main.c, src/frontend/*.c)                |
|   cli.c, config.c, layout.c, window.c, font.c, sprites.c,         |
|   motion.c, renderer.c, input.c                                   |
|   SDL3 window (borderless hit-test), GPU glyph atlas,             |
|   color emoji cache, 120Hz motion physics, multi-tab/split/zoom   |
+------------------------------+------------------------------------+
                               |
          +--------------------+--------------------+
          v                                         v
+------------------------+             +----------------------------+
| termpty                |             | termcore / libterminal.so  |
|   src/process/pty.c    |             |   termasm (OBJECT, PIC):   |
|   src/process/child.c  |             |     src/assembly/syscall   |
|   src/process/io_thread|             |     src/assembly/scan      |
|   (POSIX PTY + poll +  |             |   src/terminal/utf8.c      |
|    eventfd + rings)    |             |   src/terminal/parser.c    |
|                        |             |   src/terminal/screen.c    |
|                        |             |   src/terminal/bidi.c      |
|                        |             |   src/terminal/graphics.c  |
|                        |             |   src/terminal/url.c       |
|                        |             |   src/terminal/terminal.c  |
|                        |             |   + FriBidi + HarfBuzz     |
|                        |             |   + libpng + zlib          |
+------------------------+             +----------------------------+
```

- `termasm` is a separate `OBJECT` library with `POSITION_INDEPENDENT_CODE ON` so NASM never receives C/pkg-config compiler flags. Both `.asm` files use `default rel` and `section .note.GNU-stack noalloc noexec nowrite progbits`, producing zero `TEXTREL`s and `GNU_STACK RW` in `libterminal.so.0.8.0`.
- `termcore` (static) and `terminal_shared` (`libterminal.so.0.8.0`, `SOVERSION 0`, gated off under `TERMINAL_FUZZ`) build from `TERMCORE_SOURCES` + `termasm` and link `harfbuzz`, `fribidi`, `libpng`, and `zlib`. `terminal.pc` declares `Requires.private: harfbuzz fribidi libpng zlib` and installs alongside `include/terminal/*.h`.
- `termpty` manages PTY allocation, child `fork`/`execve`/`execvpe_safe`, cleanup, and the per-pane background I/O thread. It is linked by `test_pty`, `pty_relay`, and `terminal`.
- `test_config` compiles `src/frontend/config.c` directly; `test_cli` compiles `src/frontend/cli.c` directly; `test_sprites` compiles `src/frontend/sprites.c` with `SDL3` and `m`; `test_motion` compiles `src/frontend/motion.c` with `SDL3` and `m`.
- `test_asm`, `test_utf8`, `test_parser`, `test_screen`, `test_reflow`, `test_bidi`, `test_graphics`, `test_url`, `bench_scan`, `bench_throughput`, and `fuzz_terminal` link `termcore`.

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

1. `main(argc, argv)` parses CLI arguments via `cli_parse()` before loading config/PTY/SDL; action flags (`--help`, `--version`, `--list-themes`, `--show-config`, `--validate-config`) exit immediately without initializing SDL.
2. Otherwise `main()` loads `TerminalAppConfig` (from `--config-file` or default XDG path), applies CLI overrides (`--theme`, `--font-size`, `--opacity`, `--title`), calls `setlocale(LC_CTYPE, "")`, ignores `SIGPIPE`, and spawns the initial PTY **before `SDL_Init`** so `fork()` happens while single-threaded.
3. Parent creates master via `posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)`, `grantpt`, `unlockpt`, `ptsname_r`, sets `O_NONBLOCK`, configures `TIOCSWINSZ` (including `ws_xpixel`/`ws_ypixel` via `pty_resize_px()`, clamped `0..65535`), opens a `pipe2(O_CLOEXEC)` error pipe, and resolves paths/argv/env strictly before `fork()` (setting `TERMINAL_CLI_TOOLKIT=1` when `opts->cli_toolkit` is true, stripping it when false):
   - **Direct `exec_argv` (`-e`/`--command`):** duplicates argv in parent, skips shell integration, and calls async-signal-safe `execvpe_safe()` (with `PATH` lookup when `argv[0]` has no `/`) preserving `merged_env` and `working_dir`.
   - **Shell mode:** `pty_spawn_ex()` resolves shell (`opts->shell_path` -> executable `$SHELL` -> `"/bin/bash"`). When `shell_integration` is enabled and `integration_dir` exists:
     - Bash: `bash --rcfile <abs>/bash-init.sh` (preserves `/etc/bash.bashrc` and `~/.bashrc`; sources `cli-tools.sh` when `TERMINAL_CLI_TOOLKIT=1` before wrapping `PROMPT_COMMAND`/`PS1`/`DEBUG` so Starship and `OSC 133`/`OSC 7` coexist).
     - Zsh: `ZDOTDIR=<abs>/zsh` + `TERMINAL_ORIG_ZDOTDIR` (restores and sources user `.zshrc`; sources `cli-tools.sh` before `precmd` hooks).
     - Fish: prepends `<abs>/fish` to `XDG_DATA_DIRS` (defaulting unset/empty to `/usr/local/share:/usr/share`) so Fish auto-loads `vendor_conf.d/terminal-shell-integration.fish` (and `cli-tools.fish` when `TERMINAL_CLI_TOOLKIT=1`).
4. Child calls only async-signal-safe functions: `setsid`, opens slave (`O_RDWR`), `TIOCSCTTY`, `dup2` to 0/1/2, `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)`, restores default signal handlers (`SIGPIPE` -> `SIG_DFL`) and clears the signal mask, `chdir` to `working_dir` (falling back to `HOME`, then current directory), injects `TERM_PROGRAM=terminal`, `TERM_PROGRAM_VERSION=0.8.0`, and integration env vars via a stack-allocated pointer array, and executes.
5. `pty_child_cwd()` reads `/proc/<fg_pgrp_or_child_pid>/cwd` via `readlink` as a fallback when `OSC 7` has not been emitted; new tabs, splits, and OS windows prefer `terminal_cwd()` and fall back to `pty_child_cwd()`.
6. Closing a pane or window stops/joins **all** I/O threads and reaps **all** child process groups with zero zombies or leaks.

## Terminal Engine Subsystems

- **UTF-8 decoder (`src/terminal/utf8.c`):** Incremental decoding with maximal-subpart `U+FFFD` replacement preserving the next valid start byte.
- **Parser (`src/terminal/parser.c`):** Paul Williams DEC ANSI state machine with all 8-bit C1 (`0x80..0x9F`) transitions disabled in every state. Uses `terminal_scan_ascii` on the `GROUND` hot path. Supports lazy heap buffers for large OSC 52 payloads (`TERM_PARSER_MAX_OSC52_LEN = 1,500,000`), APC payloads (`TERM_PARSER_MAX_APC_LEN = 16 MiB`), and DCS hooks (`XTGETTCAP`, 4096 B cap).
- **Screen model, grapheme store, reflow & search (`src/terminal/screen.c`):**
  - `TerminalCell` stores `codepoint`, `combining[2]`, `grapheme_id` (`0` = normal, `>0` = cluster store ID), packed fg/bg colors, attributes, `underline_color`, `underline_style` (`0..5`), `hyperlink_id`, and cell width (`0`/`1`/`2`).
  - Lazy bounded deduplicated grapheme hash table (`TERM_MAX_GRAPHEMES = 4096`, `TERM_MAX_GRAPHEME_CPS = 8`) with round-robin eviction and bucket rebuild, cleared on `RIS`. Supports ZWJ sequences, Regional Indicator pairs, Fitzpatrick skin tones, and VS16 width promotion (`?2027`).
  - `TerminalLine` tracks `wrapped`, `dirty`, and `prompt_mark` (`TERM_PROMPT_NONE/A/B/C/D`), preserved across reflow.
  - Per-screen 8-entry Kitty keyboard flag stack (`kbd_stack`), `grapheme_mode` (`?2027`), `declrm_mode` (`?69` left/right margins `[margin_left, margin_right]`), `progress_state`/`progress_pct` (`OSC 9;4`), and monotonic `sb_dropped` eviction counter.
  - `screen_resize_reflow()` handles primary screen resizes (safe at `1x1`, tracks cursor/`DECSC`/`CSI s`, resets horizontal margins, pulls from scrollback on grow); alternate screen (`?1049`) keeps `screen_resize()`.
- **Kitty graphics (`src/terminal/graphics.c`):** Parses APC `'G'` payloads across direct (`t=d`), file (`t=f`), temp-file (`t=t`), and POSIX shared-memory (`t=s`) mediums with `S`/`O` slicing, `f=24/32/100` (`libpng`), `o=z` (zlib), `m=1`/`m=0` chunking, `x`/`y`/`w`/`h` sub-rectangle cropping, `4096x4096` / `16 MiB` / `64 MiB` LRU / `1024` placement caps, and scrollback pruning.
- **URL & word detection (`src/terminal/url.c`):** `url_find_at_col()` detects plain-text `http://`/`https://`/`file://`/`mailto:` URLs with case-insensitive scheme, boundary checks, trailing punctuation trimming (ASCII + Persian), balanced `() [] {} <>`, wide-char continuation handling, control sanitization, and `TERM_MAX_URI_BYTES` cap. `url_word_bounds_at_col()` computes atomic double-click word bounds across ASCII identifiers, paths, Persian/ZWNJ/CJK, punctuation, and whitespace.
- **BiDi & programming ligatures (`src/terminal/bidi.c`):** Pure LTR/ASCII/CJK fast path; FriBidi (`FRIBIDI_PAR_LTR`) + HarfBuzz shaping with atomic wide-char pairs and bijective `v2l`/`l2v` maps for RTL/mixed lines; LTR operator ligature run detection (`2..8` contiguous operators with identical style/hyperlink/underline attrs).
- **Engine (`src/terminal/terminal.c`):** Wires `?2027` grapheme clusters, `terminal_cell_utf8()`, `terminal_extract_rect()`, `terminal_set_cell_size()` (default `8x16`, clamped `1..512`, feeds `CSI 14 t` and `CSI 16 t` pixel queries for Yazi Kitty Graphics previews), `XTGETTCAP` (`DCS + q`), `DECSLRM` (`?69` + `CSI Pl ; Pr s`), `OSC 9`/`777` notifications (`TerminalConfig.notify`), `OSC 9;4` progress bar (`terminal_progress()`), Kitty keyboard stack, `DECRQM`, `CSI 18 t`, `DECSCNM` (`?5`), monotonic `bell_count`, `OSC 7` CWD, `OSC 8` hyperlinks, `OSC 133` prompt marks, `OSC 52` clipboard write (1 MiB cap), `OSC 10/11/12` & `OSC 4` color queries, `terminal_clear_scrollback()`, `terminal_reset()`, undercurl/colored underline SGR, Kitty graphics APC dispatch, programmable tab stops, and sanitized titles.

## Frontend (`src/frontend/`)

- **CLI (`cli.c`):** Parses `-d`, `-t`, `-c`, `--theme`, `--font-size`, `--opacity`, `-h`, `-v`, `--list-themes`/`+list-themes`, `--show-config`/`+show-config`, `--validate-config`/`+validate-config`, `-e`/`--command`, and `--` with strict float validation.
- **Configuration (`config.c`):** Pure INI parser with 15 built-in themes, `config_list_themes()`, `config_print_effective()`, `config_next_theme_name()`, custom `keybind` rules (`TERM_CFG_MAX_KEYBINDS = 64`, incl. `zoom_pane`/`new_window`/`noop`), `integrated_titlebar` (default `true`), `smooth_cursor` (default `true`), `smooth_scroll` (default `true`), `inactive_pane_dim` (default `0.12f`, clamped `0.0..0.6`), `cli_toolkit` (default `true`), `desktop_notifications`, `detect_urls`, `color_emoji`, `bell_visual`, `tab_bar_style`, `window_width`/`window_height`, `opacity`, `ligatures`, `osc52_write`/`read`, `shell_integration`, `confirm_close_running`, `bold_is_bright`, safe clamping, and 1 MiB regular-file check.
- **Workspace layout (`layout.c`):** Up to 16 tabs, binary split tree per tab, split pane zoom (`TermTab.zoomed_pane`, `workspace_toggle_zoom()`, `workspace_is_zoomed()`), unified `38px * scale` integrated headerbar geometry with traffic-light group hit rects, rounded tab pills (`auto`/`always`/`never`) with `+`/`×`/drag-reorder, `layout_hit_divider()` drag resizing (`0.15..0.85`), directional focus, and hit testing.
- **Window (`window.c`):** Resizable HiDPI SDL3 window sized from `cfg.window_width`/`window_height` with `SDL_SetWindowOpacity`, optional `SDL_WINDOW_BORDERLESS` + `SDL_SetWindowHitTest` callback (`6px` logical resize edges disabled while maximized, `SDL_HITTEST_DRAGGABLE` titlebar except over traffic lights/tabs/`+`), `window_refresh_hz()` display refresh probing, rect-relative grid/pixel mapping, focus tracking, and cursor shape switching (`DEFAULT`, `POINTER`, `EW_RESIZE`, `NS_RESIZE`).
- **Motion & vector UI primitives (`motion.c`):** Frame-rate-independent exponential cursor glide (`TermSmoothCursor`, stiffness `28.0`), sub-pixel momentum scrollback + auto-fading overlay scrollbar (`TermSmoothScroll`, stiffness `20.0`, 750 ms hold, 350 ms fade), floating tactile toast controller (`TermToast`, 160 ms ease-out slide-in, 260 ms fade-out), and zero-allocation `SDL_RenderGeometry` anti-aliased drawing primitives (`ui_draw_rounded_rect`, `ui_draw_rounded_border`, `ui_draw_circle`, `ui_draw_soft_shadow`, `ui_draw_vertical_gradient`) with 1px alpha-0 outer AA feather skirts.
- **Fonts, GPU glyph atlas & color emoji cache (`font.c`):** Single `2048x2048` RGBA32 streaming shelf-packed glyph atlas, real bold/italic/bold-italic faces, auto-discovered Nerd Font Symbols fallback (`SymbolsNerdFontMono-Regular.ttf` / `SymbolsNerdFont-Regular.ttf`, attached first across all 4 faces), dedicated `NotoNaskhArabic` shaping faces + `TTF_AddFallbackFont` fallbacks, shaped-run LRU cache, `font_is_nerd_pua()` (`U+E000..U+F8FF`, `U+F0000..U+FFFFD`), narrowed `font_is_emoji_codepoint()`, and a 256-entry un-tinted full-color RGBA texture LRU cache backed by `NotoColorEmoji.ttf` (`SDL_SCALEMODE_LINEAR`).
- **Sprites (`sprites.c`):** Pixel-snapped geometric rendering for Box Drawing, Block Elements, Braille, Powerline, and Starship rounded pill caps (`U+E0B0..U+E0B7`) — zero 1px seams across DPI scales.
- **Renderer (`renderer.c`):** Batched `SDL_RenderFillRects` + single `SDL_RenderGeometry` per pane, sub-pixel vertical row/Kitty offset (`scroll_sub_y`) with extra top row clipped cleanly inside the pane, fading `6px` pill overlay scrollbar, rounded smooth-gliding cursor with 2-layer accent glow halo, unified macOS-style headerbar (traffic lights w/ hover glyphs, rounded tab pills, centered single-tab title, subtle hairline perimeter outline), top ambient depth gradient, inactive split-pane dim veil, floating glass toast pill, shadowed rounded Search Bar (top-right below headerbar), Context Menu (11 items), Zoom Badge, 12-row `Ctrl+Shift+I` Inspector HUD (incl. `GRAPHEME(?2027)`, `DECSLRM(?69)`, `Progress`), `sprite_draw()`, centered/aspect-scaled Nerd Font PUA glyphs via the GPU atlas, full-color emoji textures, Kitty Graphics texture cache (`z < 0` behind text, `z >= 0` over text, `src_x/y/w/h` crop, LRU 256), `SGR 4:1..5` underlines + `underline_color`, `?5` reverse video, 120 ms visual bell flash, 3 px `OSC 9;4` top-edge progress bar (accent/red/amber/animated indeterminate), rectangular block selection highlight, hover underline for OSC 8 & plain-text URLs, `bold_is_bright`, and `?2026` synchronized output hold (200 ms ceiling).
- **Input (`input.c`):** `config_match_keybind()` dispatch before built-in shortcuts, `SDL_StartTextInput` deduplication, Kitty Keyboard Protocol encoding, `DECCKM`, Left Alt `ESC` prefix, tab/split/zoom/new-window/search/prompt-jump/inspector/theme-cycle/reload shortcuts, double-click word bounds (`url_word_bounds_at_col`), triple-click wrapped logical lines, `Alt+Drag` rectangular selection (`terminal_extract_rect`), plain-text URL hover & `Ctrl+Click` (`xdg-open`), split-divider drag resize, tab drag-reorder/`+`/`×`/middle-click close, right-click context menu, mouse reporting (`Shift` bypass), `?1004` focus events, BiDi/ligature-aware selection, and paste safety.

## Security Model

1. Parser bounds CSI params (16 params, 8 sub-params, clamped `0..65535`), general strings (4096 B), DCS (`4096 B`), OSC 52 (`1,500,000` B raw / `1 MiB` decoded), and APC (`16 MiB` raw).
2. Replies (`DSR`, `DA`, `DA2`, `XTVERSION`, `XTGETTCAP`, `DECRQM`, `CSI 18 t`, Kitty keyboard `? u`, Kitty graphics `OK`/error, `OSC 4/10/11/12`) emit fixed/sanitized formats only, drop on full `outbound`, and are rate-limited.
3. OSC 52 read queries (`?`) are ignored by default (`osc52_read = false`).
4. OSC 8 hyperlinks and plain-text auto-detected URLs allow only `http://`, `https://`, `file://`, and `mailto:`, strip controls, cap at 2048 B / 2048 entries, and launch strictly via double-fork `execvp("xdg-open", ...)`.
5. `OSC 9`/`777` notifications strip C0/DEL/C1, cap title (256 B) and body (512 B), rate-limit to 1 per 1000 ms, and invoke double-fork `execvp("notify-send", {"notify-send", "-a", "Native Terminal", "--", title, body, NULL})` (`--` prevents option injection; never `system()`).
6. New OS window (`Ctrl+Shift+N`) spawns `/proc/self/exe` via double-fork `execv` (never `system()`, zero zombies). `-e`/`--command` spawns directly via `execvpe_safe()` (no shell injection).
7. Kitty Graphics enforces `O_NOFOLLOW` + `S_ISREG` + `<= 16 MiB` before `pread()` on `t=f`/`t=t`, unlinks `t=t` files only under `/tmp/` or `$TMPDIR/` containing `"tty-graphics-protocol"`, validates single-segment POSIX names before `shm_open`/`shm_unlink` on `t=s`, caps dimensions (`4096x4096`), bounds zlib inflation, uses `png_set_error_fn`/`setjmp`, and enforces a 64 MiB LRU budget.
8. Grapheme table is bounded at `4096` clusters × `8` codepoints with round-robin eviction; `OSC 7` CWD is sanitized and capped at 4096 B; titles are sanitized and capped at 512 B; `config_load_file()` enforces a regular-file check and 1 MiB cap.
9. `terminal` and `libterminal.so.0.8.0` build with `GNU_STACK RW` and zero `TEXTREL`s. Terminal contents and keystrokes are never logged.