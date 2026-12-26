# Architecture

`terminal` (v0.3.0) is a standalone native Linux x86-64 graphical terminal emulator written in C17 with two small NASM assembly modules, using SDL3, SDL3_ttf, FriBidi, and HarfBuzz.

## Core Principles

1. **Engine isolation:** `termcore` (assembly + UTF-8 + parser + screen + reflow + BiDi/shaping + terminal engine) never calls SDL or process/PTY APIs. Every parser, screen, reflow, and BiDi behavior is unit-testable and fuzzable headless.
2. **Thread separation:** Only the UI thread touches terminal engines, screen models, workspace trees, and SDL state. Each pane owns a dedicated I/O thread for `poll()`/`eventfd()` transfers on its PTY master fd.
3. **Non-blocking UI:** The UI thread never blocks on PTY reads or writes, sleeps cleanly via `SDL_WaitEvent` when idle (0% CPU when cursor blink is off), and uses bounded timeouts only for cursor blink or active `?2026` synchronized-output holds.
4. **Untrusted output:** All PTY bytes, parameters, strings, and titles are bounded and sanitized. Automatic replies (`DSR`, `DA`, `DA2`, `XTVERSION`) use fixed formats and drop safely under backpressure.

## Layering & Libraries

```text
+-------------------------------------------------------------------+
| terminal executable (src/main.c, src/frontend/*.c)                |
|   config.c, layout.c, window.c, font.c, renderer.c, input.c       |
|   SDL3 window, multi-tab/split workspace, clipboard, SDL3_ttf     |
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
|                        |             |   src/terminal/terminal.c  |
|                        |             |   + FriBidi + HarfBuzz     |
+------------------------+             +----------------------------+
```

- `termasm` is a separate `OBJECT` library so NASM never receives C/pkg-config compiler flags (such as `-pthread` from HarfBuzz's `.pc` file or `-fsanitize=...`).
- `termcore` links `PkgConfig::BIDI_PKG` (`harfbuzz`, `fribidi`) publicly and has zero dependency on SDL3, POSIX threads, or PTY APIs. It is linked directly by `test_asm`, `test_utf8`, `test_parser`, `test_screen`, `test_reflow`, `test_bidi`, `bench_scan`, and `fuzz_terminal`.
- `termpty` manages PTY allocation, child `fork`/`execve`, cleanup, and the per-pane background I/O thread. It is linked by `test_pty`, `pty_relay`, and `terminal`.
- `test_config` compiles `src/frontend/config.c` directly with zero extra libraries.
- `terminal` links `termpty`, `termcore`, `SDL3`, `SDL3_ttf`, `Threads::Threads`, and `m`.

## Threading & Data Flow

```text
UI thread (per pane)                        I/O thread (1 per pane)
+---------------------------+              +------------------------+
| SDL events -> input.c ----|--> outbound -|-> write(master_fd)     |
| terminal_feed() <---------|--- inbound <-|-- read(master_fd)      |
|   -> TerminalScreen       |  (256 KiB)   | poll(master, eventfd)  |
| renderer (dirty, ?2026)   |<- SDL event -|                        |
+---------------------------+              +------------------------+
```

### Wakeup Coalescing & Backpressure

- `inbound` and `outbound` are bounded 256 KiB mutex-protected ring buffers (`TERMINAL_IO_INBOUND_CAP`, `TERMINAL_IO_OUTBOUND_CAP`).
- Master fd is `O_NONBLOCK`. Each I/O thread polls `POLLIN` only while `inbound` has free space and `POLLOUT` only while `outbound` has queued bytes.
- When `eof_seen || (in_avail == 0 && !have_out)`, `pollfd.fd` for the master is set to `-1` so Linux `POLLHUP`/`POLLERR` (always reported even with `events == 0`) cannot spin the I/O thread while `inbound` is full.
- `event_pending` (guarded by the `inbound` mutex) coalesces wakeups: the I/O thread invokes `wake_ui_cb` (`SDL_PushEvent`) only on the `false -> true` transition.
- `io_thread_drain_inbound()` copies up to 64 KiB into a UI-local buffer, clears `event_pending` only if `inbound` is empty (otherwise signals `more_available = true`), wakes `eventfd` if `inbound` transitioned from full to non-full, and releases the mutex **before** calling `terminal_feed()`.
- `outbound` writes never block the UI: large pastes drain incrementally via per-pane `TermPasteQueue`, and automatic replies pass `drop_if_full = true` (all-or-nothing drop + rate limit).

## Process & PTY Lifecycle

1. `main()` loads `TerminalAppConfig` via `config_load_default()`, calls `setlocale(LC_CTYPE, "")` (for `wcwidth()`), ignores `SIGPIPE`, and spawns the initial PTY **before `SDL_Init`** so `fork()` happens while single-threaded with no GUI/GPU/audio descriptors open.
2. Parent creates master via `posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)`, `grantpt`, `unlockpt`, `ptsname_r`, sets `O_NONBLOCK`, configures initial `TIOCSWINSZ`, prepares `argv` (configured `shell` or `/bin/bash`) and `envp` preserving locale with `TERM=xterm-256color` and `COLORTERM=truecolor`, and opens a `pipe2(O_CLOEXEC)` error pipe.
3. Child calls only async-signal-safe functions: `setsid`, opens slave (`O_RDWR`), `TIOCSCTTY`, `dup2` to 0/1/2 (closes `slave_fd` only if `> 2`), `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)`, restores default signal handlers (explicitly resetting `SIGPIPE` to `SIG_DFL`) and clears the signal mask, `chdir(HOME)` when set (falling back to cwd on failure), and `execve(...)`. Failures write `errno` to the error pipe and `_exit(127)`.
4. Slave termios enables `IUTF8` so line erase removes whole UTF-8 characters.
5. Closing a pane (or receiving EOF on its PTY) destroys that pane by calling `io_thread_stop_and_join()` first, then `pty_close_and_reap()` (closes master, sends `SIGHUP` to `-child_pid`, polls `waitpid(WNOHANG)` up to timeout, escalates to `SIGKILL` on `-child_pid` if needed, and reaps cleanly). Closing the last pane or the window iterates every pane across all tabs via `workspace_destroy()`, stopping/joining **all** I/O threads and reaping **all** child process groups with zero zombies or leaks.

## Terminal Engine, Reflow & BiDi Pipeline

- **UTF-8 decoder (`src/terminal/utf8.c`):** incremental byte-by-byte decoding with maximal-subpart `U+FFFD` replacement that preserves the next valid start byte.
- **Parser (`src/terminal/parser.c`):** Paul Williams DEC ANSI state machine adapted for UTF-8. All 8-bit C1 (`0x80..0x9F`) transitions are disabled in every state so UTF-8 continuation bytes stay intact in `GROUND` and `OSC`. Uses `terminal_scan_ascii` on the `GROUND` hot path.
- **Screen model & reflow (`src/terminal/screen.c`):**
  - `TerminalCell` distinguishes empty/erased (`codepoint == 0`) from explicit spaces (`0x20`), holds up to 2 combining marks, packed colors (default / 256-index / 24-bit RGB), v0.2 attribute flags (`BOLD`, `UNDERLINE`, `INVERSE`, `DIM`, `ITALIC`, `STRIKETHROUGH`, `BLINK`, `HIDDEN`), and cell width (`1`, `2`, or `0` for wide-char continuation).
  - `TerminalLine` tracks `wrapped` (soft-wrap) and `dirty`.
  - Primary screen has a configurable scrollback ring (default 10,000, clamped `0..100,000`); alternate screen (`?1049`) has none.
  - `screen_resize_reflow()` handles primary screen resizes: unwraps/re-wraps logical lines across `wrapped` flags, skips wide-char wrap padding cells so round-trips add zero phantom spaces, preserves explicit spaces up to last non-empty cell or cursor column, never splits `width == 2` cells (safe down to `1x1`), tracks `cursor`, `saved` (`DECSC`), and `csi_saved` (`CSI s`) positions (including `pending_wrap` widening and continuation-cell snapping), trims trailing blank lines before pushing to scrollback, pulls from scrollback on height grow, and enforces `scrollback_cap`. Alternate screen (`?1049`) keeps `screen_resize()` (truncate/pad).
- **BiDi & HarfBuzz shaping (`src/terminal/bidi.c`):**
  - `bidi_analyze_line()` takes a zero-cost fast path when `enabled == false` or a line has only LTR/ASCII/CJK codepoints (`has_bidi = false`, identity `v2l`/`l2v`, no FriBidi call).
  - For mixed/RTL lines, runs FriBidi with `FRIBIDI_PAR_LTR` base direction, preserves atomic wide-char pairs (`width == 2` + `width == 0`) so wide CJK/emoji are never split or reversed, uses stack scratch buffers for `cols <= 256` with heap fallback, and splits `BidiRun`s on style, `is_rtl`, or `needs_shaping` changes (grouping RTL punctuation with adjacent Arabic runs so HarfBuzz mirrors and shapes in one pass).
  - `bidi_shape_run_utf8()` extracts logical-order UTF-8 preserving combining marks and ZWNJ (`U+200C`), skipping `width == 0` continuation cells, and converting empty cells to `0x20`.
  - `bidi_hb_shape_utf8()` provides direct HarfBuzz shaping (`hb_buffer_guess_segment_properties` + `hb_shape`); in the SDL3_ttf frontend, shaped runs are rendered with `TTF_SetFontDirection(face, TTF_DIRECTION_RTL/LTR)`.
  - `bidi_visual_to_logical()` maps mouse clicks/drags onto logical screen columns; `bidi_logical_to_visual()` maps the active cursor to its visual position.
- **Engine (`src/terminal/terminal.c`):** dispatches parsed events into screen operations, programmable tab stops (resized preserving user stops and defaulting new columns to 8-col stops), modes, charsets, fixed-format replies, and sanitized title updates (C0/DEL/C1 stripped, capped at 512 bytes). Exposes `terminal_sync_output()`, `terminal_mouse_mode()`, `terminal_mouse_sgr()`, `terminal_focus_events()`, and `terminal_cursor_style()`.

## Frontend (`src/frontend/`)

- **Configuration (`config.c`):** Pure slice-based INI parser supporting `charcoal`, `dracula`, `gruvbox`, `tokyo-night`, and `light` themes, `#RRGGBB` overrides, safe numeric/range clamping (`ERANGE`/`nan`/`inf`), regular-file check with 1 MiB cap, `$XDG_CONFIG_HOME/terminal/config.ini` or `$HOME/.config/terminal/config.ini`, and `config_write_example()`.
- **Workspace layout (`layout.c`):** Up to 16 tabs (`TERM_MAX_TABS`), each with a binary split tree (`ratio = 0.5f`), compact scaled tab bar (hidden when `tab_count == 1`), non-overlapping split border gap (`gap_px = 2 * roundf(scale)`), directional focus (`Alt+Arrows`), hit testing, and safe collection/destruction helpers.
- **Window (`window.c`):** Resizable HiDPI SDL3 window (`SDL_WINDOW_HIGH_PIXEL_DENSITY`), rect-relative cell geometry (`window_compute_grid_in_rect`, `window_pixel_to_cell_in_rect`, `window_log_to_px`), and window focus tracking.
- **Fonts (`font.c`):** Optional `font_path` override with auto-discovery fallback; loads real regular/bold/italic/bold-italic faces (synthetic fallback when missing) plus dedicated `NotoNaskhArabic` shaping faces and `TTF_AddFallbackFont` fallbacks (Arabic/Persian, DejaVu Sans, CJK, symbols). Maintains a 2048-entry per-cell glyph LRU cache keyed by `(codepoint, combining[2], style, width)` and a 256-entry shaped-run LRU texture cache (`TERM_RUN_CACHE_CAP`). Supports live zoom (`font_set_base_size`) and hot reload (`font_reload`).
- **Renderer (`renderer.c`):** Clipped multi-pane rendering, compact tab bar (supports shaped Persian tab titles), active/inactive split borders, full `TerminalAppConfig` theme/palette, coalesced background runs, `BOLD`/`DIM`/`ITALIC`/`UNDERLINE`/`INVERSE`/`STRIKETHROUGH`/`HIDDEN`, `DECSCUSR` block/underline/bar cursor with optional blink, `?2026` synchronized output hold (200 ms safety ceiling; active-tab scoped timeouts only when `dirty && sync_holding`), and BiDi + HarfBuzz run rendering.
- **Input (`input.c`):** `SDL_StartTextInput(window)` with `KEY_DOWN` vs `TEXT_INPUT` deduplication, `DECCKM` arrows/Home/End, Left Alt `ESC` prefix without breaking `AltGr` (`SDL_KMOD_RALT`), tab/split/zoom/reload shortcuts, mouse reporting (`?9`/`?1000`/`?1002`/`?1003`/`?1006` SGR & X10; `Shift` bypasses for local selection/scroll), focus events (`?1004` `ESC[I`/`ESC[O` on window and pane focus changes), BiDi visual-to-logical selection mapping, paste sanitization, bracketed paste wrapping, and configurable multi-line unbracketed paste confirmation.

## Security Model

1. Parser bounds parameters (max 16 params, 8 sub-params, clamped to 65535) and string payloads (max 4096 bytes).
2. Replies (`DSR 5/6`, primary `DA`, secondary `DA2`, `XTVERSION`) emit fixed formats only and never echo PTY data; they drop on full `outbound` and are rate-limited.
3. OSC 52 clipboard access and title reporting are not implemented.
4. Window/tab titles strip C0, DEL, and C1 control bytes and cap length at 512 bytes before display.
5. `config_load_file()` enforces a regular-file check and 1 MiB size limit, rejecting malformed values cleanly.
6. Terminal contents and keystrokes are never logged.
