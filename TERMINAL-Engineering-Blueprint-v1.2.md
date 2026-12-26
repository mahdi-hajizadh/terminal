# TERMINAL — Engineering & Development Blueprint

**Project:** `terminal`
**Version:** Architecture specification v1.2
**Target:** Ubuntu 26.04, Linux x86-64
**Implementation:** C (application and terminal engine) + NASM (two narrow, tested modules)
**v0.1 goal:** a standalone graphical terminal that runs Bash through a PTY

## 0. Changes from v1.1

- **Parser & protocol:** disabled 8-bit C1 (`0x80..0x9F`) transitions in *all* parser states (prevents Persian/UTF-8 continuation bytes from aborting `OSC` strings); added `REP`, `IRM`, `BCE`, `DECSC`/`DECRC` vs `CSI s`/`u`, `BEL`+`ST` OSC terminators, and `smcup`/`rmcup` no-ops (`ESC =`/`>`, `CSI 22/23 t`) required by modern `xterm-256color`.
- **Screen model:** added `TerminalLine` (`wrapped`, `dirty`), distinguished empty (`0`) vs space (`0x20`) cells, documented `setlocale(LC_CTYPE, "")`, `wcwidth < 0` handling, last-column wide wrap, and combining marks on wide cells.
- **Concurrency:** fixed `SDL_PushEvent` lost-wakeup race, added `eventfd` wakeup, added UI frame pacing under heavy output, and defined reply drop/rate-limit policy on full `outbound` to prevent PTY deadlocks.
- **PTY & lifecycle:** moved `fork` before `SDL_Init`, used `close_range(..., CLOSE_RANGE_CLOEXEC)` in the child, explicitly highlighted resetting `SIGPIPE` to `SIG_DFL`, guarded `slave_fd > 2`, handled missing `HOME`, and targeted `-child_pid` process group on shutdown.
- **Frontend:** added `SDL3_ttf` fallback fonts (`TTF_AddFallbackFont`) so Persian/CJK/box-drawing work alongside monospace Latin, fixed `SDL_StartTextInput(window)` signature, handled `AltGr` + IME pre-edit safely, and fixed `\r\n` paste normalization + `DEL`/C1 stripping + `SDL_ShowMessageBox` confirmation.
- **Assembly & build:** skipped vector loads for inputs `< 16` bytes in `scan.asm`, expanded `test_asm.c` with boundary/alignment/multi-hit/NULL tests and closed pipe fds, scoped `_GNU_SOURCE` to C, and added `-fno-omit-frame-pointer` under sanitizers.

---

## 1. Vision and principles

An independent native terminal emulator that owns its engine, screen model, input handling, PTY integration and rendering. It is not a custom shell and not a wrapper around another terminal.

It is also a learning project. Assembly is used to learn the ABI and SIMD, not because C is insufficient.

1. Correctness before features.
2. The engine never calls SDL or process APIs.
3. Every parser behaviour is testable without a window.
4. The UI thread never blocks on the PTY.
5. All PTY output is untrusted input.
6. No shell command built by string concatenation.

## 2. Scope

### 2.1 v0.1

- One window running one Bash session.
- UTF-8 text, wide characters, basic combining marks.
- 16, 256 and RGB colors; bold, underline, inverse.
- Line editing with readline, including editing in the middle of a line.
- Primary and alternate screen, scroll region (`less`, `man`, `git log` work).
- Scrollback, selection, copy and paste.
- Window resize, Ctrl+C, Ctrl+D, clean shutdown.

### 2.2 Not in v0.1

Tabs, splits, mouse reporting, ligatures, Arabic/Persian shaping and bidi, configuration UI, sessions, plugins, SSH client, guaranteed `vim`/`top` compatibility.

Persian text can be typed and is stored correctly, but is displayed unshaped and left to right. This is a documented limitation.

## 3. Technology

| Area | Choice |
|---|---|
| Language | C17, GCC, `_GNU_SOURCE` |
| Assembly | NASM, `elf64`, System V AMD64 |
| Build | CMake 3.25+, Ninja |
| Window, input, clipboard | SDL3 |
| Fonts | SDL3_ttf with glyph cache and `TTF_AddFallbackFont` |
| PTY | `posix_openpt` + `fork` (not `forkpty`, so no `libutil`) |
| Concurrency | UI thread + one PTY I/O thread using `poll()` + `eventfd()` |
| Tests | CTest, ASan, UBSan, libFuzzer (needs Clang) |

Check `apt-cache policy libsdl3-dev libsdl3-ttf-dev` before installing. Never substitute SDL2.

## 4. Architecture

```text
UI thread                                   I/O thread
+---------------------------+              +--------------------+
| SDL events -> input.c ----|--> outbound -|-> write(master)    |
| terminal engine <---------|--- inbound <-|-- read(master)     |
|   -> screen model         |   (bounded)  | poll(master, wake) |
| renderer (when dirty)     |<- SDL event -|                    |
+---------------------------+              +--------------------+
```

### 4.1 Threading rules

- Only the UI thread touches the engine and screen.
- `inbound` and `outbound` are bounded ring buffers protected by mutexes.
- The master fd is set non-blocking via `fcntl(F_SETFL, O_NONBLOCK)`. The I/O thread polls `POLLIN` only while `inbound` has space (backpressure) and `POLLOUT` only while `outbound` has data.
- The UI thread wakes the I/O thread through an `eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)` (or a non-blocking self-pipe, ignoring `EAGAIN` on write and draining fully on read) after adding to `outbound`, after freeing space in `inbound`, and for shutdown.
- **Wakeup coalescing (no lost wakeups):** protect an `event_pending` flag under the `inbound` mutex. The I/O thread sets `event_pending = true` and calls `SDL_PushEvent` only when transitioning `false -> true`. The UI thread locks `inbound`, copies up to 64 KiB into a local scratch buffer, clears `event_pending` only if `inbound` is now empty (otherwise keeps scheduling passes), unlocks, wakes the I/O thread if `inbound` transitioned from full to non-full, and **only then** runs `terminal_feed`. Never hold a lock while parsing.
- **Idle sleep and frame pacing:** the UI loop sleeps via `SDL_WaitEvent` / `SDL_WaitEventTimeout` when idle (0% CPU). Under heavy output (`yes`), parse in 64 KiB slices while processing SDL input events between slices, and coalesce rendering to at most once per display refresh (~16 ms / vsync) rather than redrawing after every slice.
- **Outbound safety:** a full `outbound` buffer must never block the UI. Large pastes are fed in pieces; automatic engine replies (`DSR`/`DA`) are bounded/rate-limited and dropped if `outbound` is full so a stalled or malicious child cannot deadlock or OOM the terminal.

### 4.2 Engine interface

```c
typedef struct Terminal Terminal;

typedef void (*TerminalReplyFn)(void *user, const uint8_t *data, size_t len);
typedef void (*TerminalTitleFn)(void *user, const char *utf8_title);

typedef struct {
    int columns, rows, scrollback_lines;
    TerminalReplyFn reply;   /* answers to DSR/DA, written back to the PTY */
    TerminalTitleFn title;
    void *user;
} TerminalConfig;

Terminal *terminal_create(const TerminalConfig *config);
void terminal_feed(Terminal *t, const uint8_t *data, size_t len);
bool terminal_resize(Terminal *t, int columns, int rows);
const TerminalScreen *terminal_screen(const Terminal *t);
void terminal_destroy(Terminal *t);
```

`terminal_screen` returns a read-only view that stays valid until the next `feed` or `resize`.

## 5. Assembly modules

| File | Purpose | Acceptance |
|---|---|---|
| `syscall.asm` | `read`/`write` wrappers, to learn the syscall ABI | Unit tests; returns `-errno` on failure |
| `scan.asm` | Find the run of printable ASCII bytes (SSE2) | Matches the C version on boundary, alignment, and random inputs; benchmark recorded |

`scan.asm` is on the parser's hot path. If it is not faster than the C version at `-O2`, record that result; it is still a valid lesson. No custom `memcpy`: use libc.

The raw wrappers are for the smoke test and learning. The PTY code uses libc, which sanitizers can inspect. Sanitizers do not check Assembly.

### 5.1 `include/terminal/asm.h`

```c
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Raw Linux x86-64 syscall wrappers: return bytes transferred or -errno.
 * They do not set errno and do not retry on EINTR. */
long terminal_write(int fd, const void *buffer, size_t length);
long terminal_read(int fd, void *buffer, size_t length);

/* Returns count of leading printable ASCII bytes in [0x20, 0x7E]. */
size_t terminal_scan_ascii(const uint8_t *data, size_t length);
```

### 5.2 `src/assembly/syscall.asm`

```nasm
bits 64
default rel

section .text
global terminal_write
global terminal_read

terminal_write:
    mov eax, 1          ; SYS_write
    syscall
    ret

terminal_read:
    xor eax, eax        ; SYS_read = 0
    syscall
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
```

### 5.3 `src/assembly/scan.asm`

```nasm
bits 64
default rel

section .rodata
align 16
low_limit: times 16 db 0x1F
del_byte:  times 16 db 0x7F

section .text
global terminal_scan_ascii

; rdi = data, rsi = length, returns count of leading bytes in 0x20..0x7E
terminal_scan_ascii:
    xor eax, eax
    cmp rsi, 16
    jb .tail
    movdqa xmm1, [low_limit]
    movdqa xmm2, [del_byte]
.vector:
    mov rdx, rsi
    sub rdx, rax
    cmp rdx, 16
    jb .tail
    movdqu xmm0, [rdi + rax]
    movdqa xmm3, xmm0
    pcmpgtb xmm0, xmm1      ; signed: bytes >= 0x80 fail automatically
    pcmpeqb xmm3, xmm2
    pandn xmm3, xmm0        ; printable and not DEL
    pmovmskb edx, xmm3
    xor edx, 0xFFFF
    jnz .found
    add rax, 16
    jmp .vector
.found:
    bsf edx, edx
    add rax, rdx
    ret
.tail:
    cmp rax, rsi
    jae .done
    movzx edx, byte [rdi + rax]
    sub edx, 0x20
    cmp edx, 0x5E
    ja .done
    inc rax
    jmp .tail
.done:
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
```

## 6. Repository structure

```text
terminal/
├── CMakeLists.txt  README.md  LICENSE  .gitignore
├── docs/            ARCHITECTURE.md, PROTOCOL.md, ABI.md
├── include/terminal/
├── src/
│   ├── main.c
│   ├── assembly/    syscall.asm, scan.asm
│   ├── terminal/    terminal.c, parser.c, screen.c, utf8.c
│   ├── process/     pty.c, child.c, io_thread.c
│   └── frontend/    window.c, renderer.c, font.c, input.c
└── tests/           test_asm.c, test_utf8.c, test_parser.c, test_pty.c
```

Create a file only when its phase starts.

## 7. PTY and process management

### 7.1 Parent, before `fork`

1. Fork **before `SDL_Init`** and before starting the I/O thread so the process is still single-threaded and has no leaked GUI/audio/GPU descriptors. Start with a sensible default size (e.g. `80x24`) and send `TIOCSWINSZ` as soon as the window and font metrics are known.
2. `posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC)`, `grantpt`, `unlockpt`, `ptsname_r`, then set `O_NONBLOCK` on the master fd via `fcntl(F_SETFL)`.
3. Set the initial size with `TIOCSWINSZ`.
4. Build `argv` and `envp` (non-login interactive Bash, `argv[0] = "bash"`, matching standard Linux desktop terminals).
5. Create an error pipe with `pipe2(O_CLOEXEC)`.
6. Call `fork`.

### 7.2 Child, between `fork` and `execve`

Use only async-signal-safe calls.

1. `setsid`.
2. Open the slave (`O_RDWR`), then `ioctl(slave_fd, TIOCSCTTY, 0)`.
3. `dup2` the slave onto 0, 1, 2; close `slave_fd` only if `slave_fd > 2`; call `close_range(3, ~0U, CLOSE_RANGE_CLOEXEC)` so all other descriptors close on `execve` while keeping the `O_CLOEXEC` error pipe usable until then.
4. Restore default signal handlers (explicitly resetting `SIGPIPE` to `SIG_DFL`, because `SIG_IGN` is inherited across `execve` and breaks shell pipelines) and clear the signal mask.
5. `chdir` to `HOME` if set; if `HOME` is unset or `chdir` fails, stay in the current working directory rather than aborting.
6. `execve("/bin/bash", argv, envp)`.
7. On any failure, write `errno` to the error pipe and `_exit(127)`.

The parent closes the write end and reads the error pipe: end of file means `execve` succeeded.

### 7.3 Environment and line discipline

- `TERM=xterm-256color`, `COLORTERM=truecolor`. Implement what section 8 lists and document the gaps.
- Keep the user's locale. Enable `IUTF8` on the slave so erase removes a whole character.

### 7.4 Lifecycle

- **Ctrl+C / Ctrl+D:** write byte `0x03` / `0x04`. The line discipline does the rest; do not send signals yourself.
- **Resize:** `TIOCSWINSZ` on the master; the kernel sends `SIGWINCH`.
- **Child exit:** on Linux, reading the master after the slave closes usually fails with `EIO`. Treat it as end of file. Drain remaining output, then `waitpid`.
- **Window close:** stop and join the I/O thread, close the master (the shell receives `SIGHUP`), send `SIGHUP` to process group `-child_pid` if needed, wait with a timeout, then `kill(-child_pid, SIGKILL)` and reap with `waitpid`.
- Handle partial I/O, `EINTR` and `EAGAIN`. Ignore `SIGPIPE` in the parent (restored in the child).

## 8. Terminal engine

### 8.1 Parser

Follow Paul Williams' DEC ANSI parser state machine: <https://vt100.net/emu/dec_ansi_parser>, adapted for UTF-8. State persists across `feed` calls.

- **Disable 8-bit C1 (`0x80..0x9F`) transitions in every parser state**, not just `GROUND`. UTF-8 continuation bytes (including Persian letters such as `م` `0xD9 0x85`, `ن` `0xD9 0x86`, `و` `0xD9 0x88`, `ی` `0xDB 0x8C`) fall inside `0x80..0x9F` and would otherwise abort `OSC` titles and other strings.
- Decode UTF-8 incrementally for printable text and `OSC` payloads. Invalid sequences become `U+FFFD`.
- C0 controls inside a CSI sequence still execute. `CAN`/`SUB` abort the sequence.
- At most 16 parameters; clamp each to 65535. Accept or safely skip colon sub-parameters (e.g. `38:2::R:G:B`, `38:5:idx`) without desynchronizing subsequent parameters.
- Consume unsupported `OSC`, `DCS`, `APC` and `PM` strings up to their terminator (`ST` = `ESC \`, and `BEL` = `0x07` for `OSC`), with a strict length limit.

### 8.2 Required for v0.1

| Group | Items |
|---|---|
| Controls | BEL, BS, HT, LF, VT, FF, CR, SO, SI |
| Cursor | CUU, CUD, CUF, CUB, CNL, CPL, CHA, VPA, CUP, HVP, `DECSC`/`DECRC` (`ESC 7`/`8`), `CSI s`/`u` |
| Erase and edit | ED (0–3), EL, ECH, ICH, DCH, IL, DL, **`REP` (`CSI Ps b`)**, **`IRM` (`CSI 4 h/l`)**, **BCE** (erased cells use current SGR background) |
| Scrolling | DECSTBM, SU, SD, IND, RI, NEL |
| Attributes | SGR, including 256 and RGB colors |
| Modes | DECCKM (?1), DECOM (?6), DECAWM (?7) with deferred wrap, DECTCEM (?25), ?1049 (with implicit save/restore cursor), ?2004 |
| Character sets | `ESC ( B`, `ESC ( 0` (line drawing) |
| Keypad & window ops | Accept `ESC =`/`ESC >` (`DECKPAM`/`DECKPNM`) and ignore `CSI 22/23 t` (title stack in `smcup`/`rmcup`) cleanly |
| Replies | DSR 5 and 6, primary DA |
| OSC | Window title (`OSC 0` and `OSC 2`, terminated by `BEL` or `ST`; ignore `OSC 1`) |

Later: mouse reporting, focus events, OSC 52, hyperlinks.

### 8.3 Cell and line model

```c
/* color: top byte = 0 default, 1 palette index, 2 RGB */
typedef struct {
    uint32_t codepoint;    /* 0 = empty/erased cell, 0x20 = explicit space */
    uint32_t combining[2];
    uint32_t foreground;
    uint32_t background;
    uint16_t attributes;
    uint8_t  width;        /* 1, 2, or 0 for the second half of a wide cell */
} TerminalCell;

typedef struct {
    TerminalCell *cells;
    bool wrapped;          /* true if line soft-wrapped onto the next line */
    bool dirty;            /* set on mutation, cleared by renderer */
} TerminalLine;
```

- Call `setlocale(LC_CTYPE, "")` at process startup so `wcwidth()` uses the UTF-8 locale rather than `"C"`.
- Width comes from one wrapper around `wcwidth`, tested with CJK and combining input. Handle `wcwidth() < 0` explicitly (never store `-1` into `uint8_t`).
- Distinguish empty/erased cells (`codepoint == 0`) from explicit spaces (`0x20`) and preserve `wrapped` so copy/paste trims trailing empty cells without inserting bogus newlines into soft-wrapped lines.
- Wide character rules:
  - Overwriting either half of a wide character clears both halves.
  - A wide character at the last column with `DECAWM` enabled pads the last column and wraps onto the next line at column 0.
  - Combining marks attach to the preceding base cell (the first cell `x` of a wide character, never its continuation cell `x+1`); stray combining marks with no base cell are ignored, and marks beyond two are dropped.
- Scrollback is a ring of lines, default 10,000. The alternate screen has none.
- v0.1 resize truncates or pads lines. Reflow is later.

## 9. Frontend

### 9.1 Input

- Call `SDL_StartTextInput(window)` (SDL3 requires the `SDL_Window *`). Printable text comes from `SDL_EVENT_TEXT_INPUT`; special keys and modified chords from `SDL_EVENT_KEY_DOWN`. Never send both for one key press.
- Arrows and Home/End depend on DECCKM. Backspace sends `0x7F`.
- Left `Alt` prefixes `ESC`; do not treat `AltGr` (`SDL_KMOD_RALT` when producing printable text) as Meta.
- Ignore `SDL_EVENT_TEXT_EDITING` safely so IME pre-edit (e.g. Persian/CJK input methods) does not garble keystrokes.
- Ctrl+Shift+C copies, Ctrl+Shift+V pastes.

### 9.2 Paste safety

- Normalize `\r\n` and `\n` to a single `\r` (do not turn `\r\n` into `\r\r`).
- Strip other C0 control characters (including `ESC`; `\t` may be kept), `DEL` (`0x7F`), and 8-bit C1 controls (`U+0080..U+009F`).
- With bracketed paste on, wrap the text in `ESC[200~` and `ESC[201~`.
- With bracketed paste off, confirm multi-line pastes via `SDL_ShowMessageBox` before writing to the PTY.

### 9.3 Rendering

- Draw only when the screen, cursor or selection changes (using `dirty` flags / generation counter), paced to display refresh.
- Cache glyphs; do not create a texture per cell per frame.
- Handle display scaling via `SDL_GetWindowDisplayScale` / pixel density; scale font sizes to physical pixels and map mouse selection coordinates cleanly between logical and pixel space.
- Choose one installed primary monospace font (fail with a clear message if missing) and attach installed fallback fonts via `TTF_AddFallbackFont` for Persian, CJK, and box-drawing coverage.
- Dark charcoal background, one restrained accent, minimal chrome.

## 10. Build

This CMake file builds Phase 1 only. Add targets (including a Clang `TERMINAL_FUZZ` target in Phase 3) as phases start.

```cmake
cmake_minimum_required(VERSION 3.25)
project(terminal VERSION 0.1.0 LANGUAGES C ASM_NASM)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(TERMINAL_SANITIZE "Enable ASan and UBSan" OFF)

add_library(termcore STATIC
    src/assembly/syscall.asm
    src/assembly/scan.asm
)
target_include_directories(termcore PUBLIC include)
target_compile_definitions(termcore PUBLIC
    $<$<COMPILE_LANGUAGE:C>:_GNU_SOURCE>)
target_compile_options(termcore PUBLIC
    $<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wpedantic>)

if(TERMINAL_SANITIZE)
    target_compile_options(termcore PUBLIC
        $<$<COMPILE_LANGUAGE:C>:-fsanitize=address,undefined;-fno-omit-frame-pointer>)
    target_link_options(termcore PUBLIC -fsanitize=address,undefined)
endif()

enable_testing()
add_executable(test_asm tests/test_asm.c)
target_link_libraries(test_asm PRIVATE termcore)
add_test(NAME asm COMMAND test_asm)
```

### 10.1 `tests/test_asm.c`

```c
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "terminal/asm.h"

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "failed at line %d\n", __LINE__); exit(1); } } while (0)

static size_t scan_reference(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n && p[i] >= 0x20 && p[i] <= 0x7E)
        i++;
    return i;
}

int main(void)
{
    int fd[2];
    char out[4] = {0};

    CHECK(pipe(fd) == 0);
    CHECK(terminal_write(fd[1], "abc", 3) == 3);
    CHECK(terminal_read(fd[0], out, 3) == 3);
    CHECK(memcmp(out, "abc", 3) == 0);
    CHECK(terminal_write(-1, "x", 1) == -EBADF);
    CHECK(close(fd[0]) == 0);
    CHECK(close(fd[1]) == 0);

    /* Edge cases: NULL/empty, boundaries, multi-hit in one vector, unaligned */
    CHECK(terminal_scan_ascii(NULL, 0) == 0);

    const uint8_t edges[] = {0x00, 0x1F, 0x20, 0x7E, 0x7F, 0x80, 0xFF};
    uint8_t buf[96];
    for (size_t align = 0; align < 16; align++) {
        uint8_t *p = buf + align;
        for (size_t len = 0; len <= 64; len++) {
            memset(p, 'A', len);
            CHECK(terminal_scan_ascii(p, len) == len);
            for (size_t e = 0; e < sizeof(edges); e++) {
                for (size_t pos = 0; pos < len; pos++) {
                    p[pos] = edges[e];
                    CHECK(terminal_scan_ascii(p, len) == scan_reference(p, len));
                    p[pos] = 'A';
                }
            }
        }
    }

    /* Multiple non-printable bytes inside one 16-byte chunk (first wins) */
    memset(buf, 'a', 32);
    buf[3] = 0x7F;
    buf[7] = 0x00;
    buf[12] = 0x80;
    CHECK(terminal_scan_ascii(buf, 32) == 3);

    srand(1);
    for (int round = 0; round < 20000; round++) {
        size_t n = (size_t)(rand() % 200);
        uint8_t *data = malloc(n ? n : 1);
        CHECK(data != NULL);
        memset(data, 'a', n);
        if (n) {
            int hits = 1 + (rand() % 4);
            for (int h = 0; h < hits; h++)
                data[(size_t)rand() % n] = (uint8_t)(rand() % 256);
        }
        CHECK(terminal_scan_ascii(data, n) == scan_reference(data, n));
        free(data);
    }
    return 0;
}
```

### 10.2 `.gitignore` (write it before the first `git add`)

```gitignore
build*/
*.o
.cache/
compile_commands.json
```

### 10.3 Commands

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_SANITIZE=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

## 11. Roadmap

A phase ends only when its acceptance criteria pass.

| Phase | Work | Acceptance | Hours |
|---|---|---|---|
| 0 | Tools, repository, `.gitignore` | Minimal C and NASM build | 4–6 |
| 1 | Assembly modules, tests, benchmark, `ABI.md` | `ctest` passes; `GNU_STACK` is `RW` | 8–15 |
| 2 | Headless PTY: run Bash, relay to the host terminal in raw mode | Ctrl+C, Ctrl+D, resize, `yes \| head -n 1` work; no zombie; host terminal restored | 25–40 |
| 3 | UTF-8, parser, screen, scrollback | Unit and fuzz tests pass; input split at any byte gives the same screen | 75–115 |
| 4 | SDL window, I/O thread, renderer, input | Interactive Bash; UI responsive during `yes`; 0% idle CPU | 40–60 |
| 5 | Selection, clipboard, scrolling, fallback fonts, fixes | `less`, `man`, `git log` work; Persian/CJK render without tofu; paste rules pass | 40–60 |
| 6 | Testing, documentation, release | Definition of Done; tag `v0.1.0` | 15–25 |

**Total: about 205–320 hours**, roughly 4–6 months at 14 hours per week. This is an estimate; revise it after Phase 2 using real numbers.

## 12. Testing

- **Unit:** syscall contract, scanner (boundaries, alignment, multi-hit, random), UTF-8, parser (including Persian bytes in `OSC`), screen editing (`REP`, `IRM`, `BCE`, wide chars), resize.
- **Split input:** feed each test stream one byte at a time and at every split point.
- **Fuzz:** `terminal_feed` with libFuzzer, ASan and UBSan.
- **Integration:** PTY launch, exec failure, `SIGPIPE` pipeline (`yes | head -n 1`), output capture, exit status, resize, process-group cleanup.
- **Manual:** long lines (soft-wrap copy), Persian and CJK filenames, `ls --color`, `less`, `man`, `git log`, `yes` then Ctrl+C, window close during a running job.
- **Binary:** `readelf -lW` to confirm `GNU_STACK` is `RW`, not `RWE`.

## 13. Security

1. Bound parameters, string lengths, scrollback and buffers.
2. Replies to the PTY have fixed formats, never echo text supplied by output (no title reporting), and are rate-limited/dropped if `outbound` is full.
3. Output cannot read or write the clipboard in v0.1.
4. Strip C0, `DEL`, and C1 control characters from titles and bound title length (e.g. 512 bytes) before calling `SDL_SetWindowTitle`.
5. Never log keystrokes or terminal contents by default.
6. Document unsupported features; do not claim full xterm compatibility.

## 14. Definition of Done for v0.1

- [ ] Native x86-64 ELF64 window running Bash
- [ ] Assembly tests pass; stack is not executable
- [ ] Every item in section 8.2 has a test
- [ ] UTF-8, Persian, CJK and wide characters display in correct cells without missing-glyph boxes
- [ ] Line editing (including middle of line), colors, clear-screen work
- [ ] `less`, `man`, `git log` work and restore the screen
- [ ] Scrollback, selection (including soft-wrapped lines), copy and paste work
- [ ] Paste safety rules pass (`\r\n`, control stripping, multi-line confirmation)
- [ ] Resize, Ctrl+C, Ctrl+D, `yes | head -n 1` work
- [ ] UI stays responsive under heavy output; 0% idle CPU; memory stays bounded
- [ ] Closing the window leaves no zombie or orphaned child group
- [ ] Clean run under ASan and UBSan
- [ ] Build steps and limitations documented; license chosen

## 15. After v0.1

- **v0.2:** `vim`/`top` compatibility (run `vttest`), mouse, reflow, configuration.
- **v0.3:** Persian: HarfBuzz shaping and FriBidi ordering in the renderer, with separate rules for cursor and selection.
- **Later:** tabs and splits.

## 16. First actions

1. Verify tools: `uname -m`, `gcc --version`, `nasm -v`, `cmake --version`, `ninja --version`, `apt-cache policy libsdl3-dev libsdl3-ttf-dev`.
2. Create the repository and `.gitignore`.
3. Add the files from sections 5 and 10.
4. Run the commands in 10.3 and verify `readelf -lW build/test_asm | grep GNU_STACK`.
5. Commit: `feat: add x86-64 assembly core with tests`.

## 17. References

- NASM: <https://www.nasm.us/doc/>
- System V ABI: <https://gitlab.com/x86-psABIs/x86-64-ABI>
- `pty(7)`: <https://man7.org/linux/man-pages/man7/pty.7.html>
- XTerm control sequences: <https://invisible-island.net/xterm/ctlseqs/ctlseqs.html>
- SDL3: <https://wiki.libsdl.org/SDL3/>
- libvterm (behaviour reference): <https://github.com/neovim/libvterm>
