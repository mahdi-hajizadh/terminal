# Architecture

`terminal` is a standalone native Linux x86-64 graphical terminal emulator written in C17 with two small NASM assembly modules, using SDL3 and SDL3_ttf for windowing, input, clipboard, and font rendering.

## Core Principles

1. **Engine isolation:** `termcore` (assembly + UTF-8 + parser + screen + terminal engine) never calls SDL or process/PTY APIs. Every parser and screen behavior is unit-testable and fuzzable headless.
2. **Thread separation:** Only the UI thread touches the terminal engine and screen model. A dedicated I/O thread owns `poll()`/`eventfd()` transfers on the PTY master fd.
3. **Non-blocking UI:** The UI thread never blocks on PTY reads or writes, sleeps cleanly via `SDL_WaitEvent` when idle (0% CPU), and paces rendering to ~16 ms (~60 Hz) during heavy output.
4. **Untrusted output:** All PTY bytes, parameters, strings, and titles are bounded and sanitized. Automatic replies (`DSR`/`DA`) use fixed formats and drop safely under backpressure.

## Layering & Libraries

```text
+-------------------------------------------------------------------+
| terminal executable (src/main.c, src/frontend/*.c)                |
|   SDL3 window, input, clipboard, paste safety, SDL3_ttf renderer  |
+------------------------------+------------------------------------+
                               |
          +--------------------+--------------------+
          v                                         v
+------------------------+             +----------------------------+
| termpty                |             | termcore                   |
|   src/process/pty.c    |             |   src/assembly/syscall.asm |
|   src/process/child.c  |             |   src/assembly/scan.asm    |
|   src/process/io_thread|             |   src/terminal/utf8.c      |
|   (POSIX PTY + poll +  |             |   src/terminal/parser.c    |
|    eventfd + rings)    |             |   src/terminal/screen.c    |
|                        |             |   src/terminal/terminal.c  |
+------------------------+             +----------------------------+
```

- `termcore` has zero dependency on SDL3, POSIX threads, or PTY APIs. It is linked directly by `test_asm`, `test_utf8`, `test_parser`, `test_screen`, `bench_scan`, and `fuzz_terminal`.
- `termpty` manages PTY allocation, child `fork`/`execve`, cleanup, and the background I/O thread. It is linked by `test_pty`, `pty_relay`, and `terminal`.
- `terminal` links `termpty`, `termcore`, `SDL3`, `SDL3_ttf`, `Threads::Threads`, and `m`.

## Threading & Data Flow

```text
UI thread                                   I/O thread
+---------------------------+              +------------------------+
| SDL events -> input.c ----|--> outbound -|-> write(master_fd)     |
| terminal_feed() <---------|--- inbound <-|-- read(master_fd)      |
|   -> TerminalScreen       |  (256 KiB)   | poll(master, eventfd)  |
| renderer (dirty, ~16 ms)  |<- SDL event -|                        |
+---------------------------+              +------------------------+
```

### Wakeup Coalescing & Backpressure

- `inbound` and `outbound` are bounded 256 KiB mutex-protected ring buffers (`TERMINAL_IO_INBOUND_CAP`, `TERMINAL_IO_OUTBOUND_CAP`).
- Master fd is `O_NONBLOCK`. The I/O thread polls `POLLIN` only while `inbound` has free space and `POLLOUT` only while `outbound` has queued bytes.
- When `eof_seen || (in_avail == 0 && !have_out)`, `pollfd.fd` for the master is set to `-1` so Linux `POLLHUP`/`POLLERR` (always reported even with `events == 0`) cannot spin the I/O thread while `inbound` is full.
- `event_pending` (guarded by the `inbound` mutex) coalesces wakeups: the I/O thread invokes `wake_ui_cb` (`SDL_PushEvent`) only on the `false -> true` transition.
- `io_thread_drain_inbound()` copies up to 64 KiB into a UI-local buffer, clears `event_pending` only if `inbound` is empty (otherwise signals `more_available = true`), wakes `eventfd` if `inbound` transitioned from full to non-full, and releases the mutex **before** calling `terminal_feed()`.
- `outbound` writes never block the UI: large pastes drain incrementally via `TermPasteQueue`, and automatic replies (`DSR`/`DA`) pass `drop_if_full = true` (all-or-nothing drop + rate limit).

## Process & PTY Lifecycle

1. `main()` calls `setlocale(LC_CTYPE, "")` (for `wcwidth()`), ignores `SIGPIPE`, and calls `pty_spawn(80, 24, NULL, &err)` **before `SDL_Init`** so `fork()` happens while single-threaded with no GUI/GPU/audio descriptors open.
2. Parent creates master via `posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)`, `grantpt`, `unlockpt`, `ptsname_r`, sets `O_NONBLOCK`, configures initial `TIOCSWINSZ`, prepares `argv = {"bash", NULL}` and `envp` preserving locale with `TERM=xterm-256color` and `COLORTERM=truecolor`, and opens a `pipe2(O_CLOEXEC)` error pipe.
3. Child calls only async-signal-safe functions: `setsid`, opens slave (`O_RDWR`), `TIOCSCTTY`, `dup2` to 0/1/2 (closes `slave_fd` only if `> 2`), `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)`, restores default signal handlers (explicitly resetting `SIGPIPE` to `SIG_DFL`) and clears the signal mask, `chdir(HOME)` when set (falling back to cwd on failure), and `execve("/bin/bash", ...)`. Failures write `errno` to the error pipe and `_exit(127)`.
4. Slave termios enables `IUTF8` so line erase removes whole UTF-8 characters.
5. On shutdown (window close or child EOF), `main()` calls `io_thread_stop_and_join()` first, then `pty_close_and_reap()`, which closes master, sends `SIGHUP` to `-child_pid`, polls `waitpid(WNOHANG)` up to timeout, escalates to `SIGKILL` on `-child_pid` if needed, and reaps cleanly (zero zombies or orphaned process groups).

## Terminal Engine & Screen Model

- **UTF-8 decoder (`src/terminal/utf8.c`):** incremental byte-by-byte decoding with maximal-subpart `U+FFFD` replacement that preserves the next valid start byte.
- **Parser (`src/terminal/parser.c`):** Paul Williams DEC ANSI state machine adapted for UTF-8. All 8-bit C1 (`0x80..0x9F`) transitions are disabled in every state so UTF-8 continuation bytes (including Persian/Arabic/Cyrillic/CJK) never abort `GROUND` or `OSC`. Uses `terminal_scan_ascii` on the `GROUND` hot path.
- **Screen model (`src/terminal/screen.c`):**
  - `TerminalCell` distinguishes empty/erased (`codepoint == 0`) from explicit spaces (`0x20`), holds up to 2 combining marks, packed colors (default / 256-index / 24-bit RGB), attribute flags (bold, underline, inverse), and cell width (`1`, `2`, or `0` for wide-char continuation).
  - `TerminalLine` tracks `wrapped` (soft-wrap for selection copy without bogus newlines) and `dirty`.
  - Primary screen has a bounded 10,000-line scrollback ring; alternate screen (`?1049`) has none.
  - Resize truncates/pads lines (reflow is deferred past v0.1).
- **Engine (`src/terminal/terminal.c`):** dispatches parsed events into screen operations, modes, charsets, fixed-format replies, and sanitized title updates (C0/DEL/C1 stripped, capped at 512 bytes).

## Frontend (`src/frontend/`)

- **Window (`window.c`):** resizable HiDPI SDL3 window (`SDL_WINDOW_HIGH_PIXEL_DENSITY`), logical-to-pixel cell coordinate mapping using `SDL_GetWindowDisplayScale` and pixel dimensions.
- **Fonts (`font.c`):** discovers an installed Linux monospace primary font, attaches installed fallback fonts via `TTF_AddFallbackFont` for Persian/Arabic, CJK, and symbols/box-drawing, and maintains a chained-hash + LRU `SDL_Texture*` glyph cache (2048 entries, invalidated on scale change).
- **Renderer (`renderer.c`):** dark charcoal (`#181A1F`) theme with coalesced background runs, full 16/256/RGB colors, bold/underline/inverse, wide chars, combining marks, uniform fit for oversized fallback glyphs, selection highlight, cursor (`DECTCEM`), and dirty/generation skipping.
- **Input (`input.c`):** `SDL_StartTextInput(window)` with strict `KEY_DOWN` vs `TEXT_INPUT` deduplication, `DECCKM` arrows/Home/End, Backspace `0x7F`, Left Alt `ESC` prefix without breaking `AltGr` (`SDL_KMOD_RALT`), safe `TEXT_EDITING` ignore, mouse drag selection, scrollback wheel / `Shift+PageUp`/`PageDown`, `Ctrl+Shift+C`/`V`, paste sanitization (`\r\n`/`\n` -> `\r`, strip C0 except `\t`, DEL, C1), bracketed paste wrapping, and `SDL_ShowMessageBox` confirmation for multi-line unbracketed pastes.

## Security Model

1. Parser bounds parameters (max 16 params, 8 sub-params, clamped to 65535) and string payloads (max 4096 bytes).
2. Replies (`DSR 5/6`, primary `DA`) emit fixed formats only and never echo PTY data; they drop on full `outbound` and are rate-limited.
3. OSC 52 clipboard access and title reporting are not implemented in v0.1.
4. Window titles strip C0, DEL, and C1 control bytes and cap length at 512 bytes before `SDL_SetWindowTitle`.
5. Terminal contents and keystrokes are never logged.
