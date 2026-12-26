# terminal

A standalone native Linux x86-64 graphical terminal emulator written in C17 with two narrow NASM assembly modules (`syscall.asm` and `scan.asm`), using SDL3 and SDL3_ttf.

## Features (v0.1)

- Native single-window Bash session over POSIX PTY (`posix_openpt` + `fork`, no `libutil`)
- Non-blocking `poll()` + `eventfd()` I/O thread with bounded 256 KiB ring buffers, wakeup coalescing, and 0% idle CPU
- SSE2 printable-ASCII scanner (`terminal_scan_ascii`) on the parser hot path — 3.5x–8.0x faster than scalar C at `-O2` for runs >= 16 bytes (see [docs/ABI.md](docs/ABI.md))
- Incremental UTF-8 decoder and Paul Williams DEC ANSI parser with all 8-bit C1 (`0x80..0x9F`) transitions disabled in every state so UTF-8 continuation bytes stay intact in text and `OSC` titles
- Primary & alternate screens (`?1049`), scroll regions (`DECSTBM`), 10,000-line scrollback ring, `REP`, `IRM`, `BCE`, `DECSC`/`DECRC`, `CSI s`/`u`, DEC Special Graphics (`ESC ( 0`), 16/256/24-bit RGB colors, bold/underline/inverse
- Wide characters (`wcwidth()`) and up to 2 combining marks per base cell
- HiDPI scaling, glyph texture cache (2048-entry hash + LRU), and `TTF_AddFallbackFont` support for Arabic/Persian, CJK, and box-drawing glyphs
- Mouse drag selection (soft-wrap-aware copy), scrollback wheel / `Shift+PageUp`/`PageDown`, `Ctrl+Shift+C` / `Ctrl+Shift+V`
- Paste safety: `\r\n`/`\n` normalized to `\r`, strips C0 (keeps `\t`), `DEL`, and C1 controls, wraps bracketed paste (`?2004`), and confirms multi-line unbracketed pastes via `SDL_ShowMessageBox`

## Dependencies (Ubuntu 26.04 x86-64)

- GCC 15+ (or Clang 18+ for fuzzing)
- NASM (`elf64`)
- CMake 3.25+ and Ninja
- `libsdl3-dev` (3.x — never SDL2) and `libsdl3-ttf-dev`
- Installed monospace font (e.g. DejaVu Sans Mono, Noto Sans Mono, Ubuntu Mono, or Liberation Mono); optional fallback fonts for Arabic/Persian and CJK

## Build & Test

### Debug with ASan + UBSan

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_SANITIZE=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Verify the stack is non-executable (`RW`, not `RWE`):

```bash
readelf -lW build/terminal | grep GNU_STACK
```

### Release (`-O2`) & Scanner Benchmark

```bash
cmake -S . -B build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG"
cmake --build build-bench
./build-bench/bench_scan
```

### Fuzzing (`terminal_feed` with Clang libFuzzer)

```bash
cmake -S . -B build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Debug -DTERMINAL_FUZZ=ON
cmake --build build-fuzz
./build-fuzz/fuzz_terminal -max_total_time=30
```

### Run & Install as Desktop App

```bash
./build/terminal
```

Install the Release binary, SVG icon, and desktop launcher (`Native Terminal`) for the current user:

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build-release
cmake --install build-release
update-desktop-database "$HOME/.local/share/applications"
```

Shortcuts: `Ctrl+Shift+C` (copy), `Ctrl+Shift+V` (paste), `Shift+PageUp`/`Shift+PageDown` or mouse wheel (scrollback), `Ctrl+C`/`Ctrl+D` (passed directly to the PTY line discipline).

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — layering, threading, wakeup coalescing, PTY lifecycle, security model
- [docs/PROTOCOL.md](docs/PROTOCOL.md) — supported DEC ANSI / XTerm sequences and gaps
- [docs/ABI.md](docs/ABI.md) — System V AMD64 & syscall ABI notes, SSE2 algorithm, `-O2` benchmark results

## Limitations (v0.1)

- Persian/Arabic text is decoded, stored, and copied accurately, but displayed unshaped and left-to-right (HarfBuzz/FriBidi planned for v0.3).
- No tabs, splits, mouse reporting, OSC 52 clipboard, hyperlinks, ligatures, or config UI.
- Resize truncates/pads lines without reflow.
- `vim`/`top` full compatibility (`vttest`) is planned for v0.2.

## License

[MIT](LICENSE)
