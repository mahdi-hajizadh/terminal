# Terminal Protocol Support (v0.5.0)

`terminal` advertises `TERM=xterm-256color`, `COLORTERM=truecolor`, `TERM_PROGRAM=terminal`, and `TERM_PROGRAM_VERSION=0.5.0`. This document lists the DEC ANSI, XTerm, OSC, and Kitty sequences implemented as of v0.5.0 and remaining gaps.

## Parser Rules

- Paul Williams DEC ANSI state machine adapted for UTF-8. State persists across `terminal_feed()` calls.
- **8-bit C1 controls (`0x80..0x9F`) are disabled in every parser state** so UTF-8 continuation bytes stay intact in `GROUND` and `OSC`.
- Invalid UTF-8 sequences decode to `U+FFFD` using maximal-subpart recovery without discarding the next valid start byte.
- C0 controls inside `CSI` execute immediately; `CAN` (`0x18`) and `SUB` (`0x1A`) abort the sequence.
- Hard limits:
  - Max CSI parameters: `16` (each clamped to `0..65535`).
  - Max colon sub-parameters per parameter: `8` (each clamped to `0..65535`).
  - Max intermediates: `4`.
  - General string payloads (`OSC`, `DCS`, `APC`, `PM`, `SOS`): `4096` bytes.
  - Dynamic OSC 52 payload buffer: up to `1,500,000` bytes (`1 MiB` decoded cap).
  - Dynamic APC payload buffer (Kitty Graphics): up to `16 MiB`.

## Supported Sequences

### C0 Controls

| Byte | Name | Behavior |
|---|---|---|
| `0x07` | BEL | Terminates `OSC` strings; otherwise increments monotonic `bell_count` (triggers optional 120 ms visual bell flash when `bell_visual = true`; no audible bell) |
| `0x08` | BS | Move cursor left 1 column (stops at col 0; clears pending wrap) |
| `0x09` | HT | Advance to next programmable tab stop (default 8-col stops) |
| `0x0A` / `0x0B` / `0x0C` | LF / VT / FF | Line feed (scrolls active region if at bottom margin) |
| `0x0D` | CR | Move cursor to column 0 (clears pending wrap) |
| `0x0E` / `0x0F` | SO / SI | Select G1 / G0 charset |

### Tab Stops

| Sequence | Name | Behavior |
|---|---|---|
| `ESC H` | HTS | Set tab stop at current column |
| `CSI 0 g` / `CSI g` | TBC | Clear tab stop at current column |
| `CSI 3 g` | TBC | Clear all tab stops |
| `CSI Pn I` / `CSI Pn Z` | CHT / CBT | Forward / backward `n` tab stops |

### Cursor Movement, Style & Save/Restore

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Pn A/B/C/D` | CUU/CUD/CUF/CUB | Cursor up/down/forward/backward |
| `CSI Pn e` / `CSI Pn a` | VPR / HPR | Relative vertical / horizontal movement |
| `CSI Pn E/F` | CNL / CPL | Next / previous line, column 0 |
| `CSI Pn G` / `CSI Pn \`` | CHA / HPA | Horizontal absolute (1-based) |
| `CSI Pn d` | VPA | Vertical absolute (1-based; origin-relative under `DECOM`) |
| `CSI Pr ; Pc H/f` | CUP / HVP | Cursor position (1-based; origin-relative under `DECOM`) |
| `CSI Ps SP q` | DECSCUSR | `0`/`1` blinking block, `2` steady block (default), `3` blinking underline, `4` steady underline, `5` blinking bar, `6` steady bar |
| `ESC 7` / `ESC 8` | DECSC / DECRC | Save/restore cursor, pending wrap, SGR attrs, underline style/color, hyperlink, charsets, `DECOM` |
| `CSI s` / `CSI u` | SCOSC / SCORC | Save/restore cursor position and pending wrap (separate slot) |

### Erase, Edit, Reset & Modes

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Ps J` | ED | `0` cursor→end, `1` start→cursor, `2` entire screen, `3` clear scrollback (+ prune graphics) |
| `CSI Ps K` | EL | `0` cursor→end, `1` start→cursor, `2` entire line |
| `CSI Pn X/ @/P/L/M` | ECH/ICH/DCH/IL/DL | Erase/insert/delete chars or lines (follows **BCE**) |
| `CSI Pn b` | REP | Repeat preceding graphic character `n` times |
| `CSI 4 h` / `CSI 4 l` | IRM | Insert / Replace mode |
| `ESC c` | RIS | Full reset (screen, scrollback, graphics, hyperlinks, kbd stack, modes, tab stops, SGR, cursor style) |
| `CSI ! p` | DECSTR | Soft reset (modes, scroll region, kbd stack, SGR, charsets, saved cursor) |
| `ESC # 8` | DECALN | Fill screen with `'E'` |

### Scrolling

`CSI Pt ; Pb r` (`DECSTBM`), `CSI Pn S` (`SU`), `CSI Pn T` (`SD`), `ESC D` (`IND`), `ESC M` (`RI`), `ESC E` (`NEL`).

### SGR Attributes & Colors (`CSI ... m`)

- Reset (`0`), bold (`1`), dim (`2`), italic (`3`), underline (`4`), blink (`5`), inverse (`7`), hidden (`8`), strikethrough (`9`).
- Underline styles (`4:0..5`): `4:0` none, `4:1` single, `4:2` double, `4:3` curly (undercurl), `4:4` dotted, `4:5` dashed.
- Resets: `22` (bold + dim), `23` (italic), `24` (underline + style), `25` (blink), `27` (inverse), `28` (hidden), `29` (strikethrough).
- 16-color fg/bg (`30–37`, `90–97`, `40–47`, `100–107`, defaults `39`/`49`).
- 256-color (`38;5;n`, `48;5;n`, colon form `38:5:n`, `48:5:n`).
- 24-bit RGB (`38;2;r;g;b`, `48;2;r;g;b`, colon form `38:2::r:g:b`, `48:2::r:g:b`).
- Underline color: `58;2;r;g;b` / `58:2::r:g:b` / `58;5;n` / `58:5:n`, reset `59`.

### DEC Private Modes (`CSI ? Ps h/l`)

| Mode | Name | Behavior |
|---|---|---|
| `?1` | DECCKM | Application cursor keys |
| `?5` | DECSCNM | Reverse video (swaps default fg/bg; reset on `RIS`/`DECSTR`) |
| `?6` | DECOM | Origin mode |
| `?7` | DECAWM | Auto-wrap with deferred pending wrap |
| `?9` | X10 mouse | Button press only |
| `?25` | DECTCEM | Cursor visibility |
| `?1000` | Normal mouse | Press, release, wheel |
| `?1002` | Button-event mouse | Press, release, wheel, drag motion |
| `?1003` | Any-event mouse | All mouse motion |
| `?1004` | Focus events | `ESC[I` / `ESC[O` on window, mouse-click, and keyboard tab/pane switches |
| `?1006` | SGR mouse | `CSI < Pb ; Px ; Py M/m` (else X10 clamped to 223) |
| `?1049` | Alt screen | Primary ↔ alternate screen (separate kbd stack, no scrollback/reflow) |
| `?2004` | Bracketed paste | `ESC[200~` .. `ESC[201~` |
| `?2026` | Synchronized output | Holds redraws until `l` (ESU); 200 ms safety ceiling |

Holding `Shift` bypasses active mouse tracking for local selection and scrollback scrolling.

### Mode & Window Queries (`DECRQM`, `CSI 18 t`)

- `CSI ? Ps $ p` (DEC private `DECRQM`) → `ESC[?Ps;Pm$y` where `Pm` = `1` (set), `2` (reset), `0` (unrecognized). Reports `?1`, `?5`, `?6`, `?7`, `?9`, `?25`, `?1000`, `?1002`, `?1003`, `?1004`, `?1006`, `?1049`, `?2004`, `?2026`.
- `CSI Ps $ p` (ANSI `DECRQM`) → `ESC[Ps;Pm$y`. Reports ANSI mode `4` (`IRM`).
- `CSI 18 t` (window text area size query) → `ESC[8;<rows>;<cols>t`.

### Kitty Keyboard Protocol

Per-screen 8-entry stack of `uint32_t` flags (cleared on `RIS` / `DECSTR`):

| Sequence | Behavior |
|---|---|
| `CSI > flags u` | Push `flags` onto stack |
| `CSI < n u` | Pop `n` entries from stack (default 1) |
| `CSI ? u` | Query current flags → reply `CSI ? flags u` |
| `CSI = flags ; mode u` | Set (`1`), OR (`2`), or clear/AND-NOT (`3`) current flags |

When active (`flags != 0`), `input.c` encodes disambiguated keys (`CSI codepoint ; mods u`, arrows/tilde keys, `REPORT_ALL_KEYS` deduplication).

### Kitty Graphics Protocol (`APC G ... ESC \`)

Supports direct (`t=d`), file (`t=f`), temp-file (`t=t`), and POSIX shared-memory (`t=s`) transmission mediums:

- Payload format: `ESC _ G key=val,...;base64 ESC \`
- Mediums:
  - `t=d` (default): inline base64 data.
  - `t=f`: base64 file path (`O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK`, `S_ISREG`, `<= 16 MiB` before `pread()`); supports `S` (size) and `O` (offset).
  - `t=t`: same checks as `t=f`, plus unlinks after closing only if regular, no `/../` traversal, under `/tmp/` or `$TMPDIR/`, and containing `"tty-graphics-protocol"`.
  - `t=s`: single-segment POSIX shm name starting with `/`, `shm_open(O_RDONLY | O_CLOEXEC)` + `S_ISREG`/`<= 16 MiB` + `pread()` (supports `S`/`O`) + `shm_unlink()`.
- Actions: `a=t` (transmit), `a=T` (transmit + display; `C=1` keeps cursor in place), `a=p` (put placement), `a=d` (`a`/`A` all, `i`/`I` id, `c`/`C` cursor, `y`/`Y` row, `x`/`X` col, `z`/`Z` z-index), `a=q` (query → `ESC_Gi=<id>;OKESC\` unless `q=1`/`q=2`).
- Source sub-rectangle cropping: `x`/`y`/`w`/`h` on `a=T`/`a=p` (clamped against image dimensions; `0` means full image).
- Formats: `f=24` (RGB→RGBA), `f=32` (RGBA), `f=100` (PNG via `libpng`), compression `o=z` (zlib inflate).
- Chunking: `m=1` accumulates chunks up to `16 MiB`; `m=0` finalizes.
- Limits: max `4096x4096`, max `64 MiB` RGBA store (LRU eviction), max `1024` placements.

### Character Sets, Keypad & Device Queries

- `ESC ( B` / `ESC ) B` (ASCII), `ESC ( 0` / `ESC ) 0` (DEC Special Graphics).
- `ESC =` / `ESC >` (`DECKPAM`/`DECKPNM` no-ops), `CSI 22 t` / `CSI 23 t` (ignored title stack).
- `CSI 5 n` → `ESC[0n`; `CSI 6 n` → `ESC[row;colR`; `CSI c` / `0 c` → `ESC[?62;c`; `CSI > c` / `> 0 c` → `ESC[>0;10;1c`; `CSI > 0 q` / `> q` → `ESC P >|terminal 0.5.0 ESC \`.

### Operating System Commands (`OSC`)

Terminated by `BEL` (`0x07`) or `ST` (`ESC \`).

| Sequence | Behavior |
|---|---|
| `OSC 0 ; title` / `OSC 2 ; title` | Set window/tab title (UTF-8, C0/DEL/C1 stripped, capped at 512 bytes) |
| `OSC 1 ; text` | Ignored |
| `OSC 4 ; idx ; ?` | Query palette color (`0..15` synced via `terminal_set_palette_color`, `16..255` standard xterm cube/grayscale) → `ESC ] 4;idx;rgb:RRRR/GGGG/BBBB ESC \` |
| `OSC 7 ; file://host/path` | Track active pane CWD (validates `file://`, URL-decodes `%XX`, strips C0/DEL/C1 without splitting UTF-8, capped at 4096 bytes; inherited by new tabs/splits) |
| `OSC 8 ; params ; uri` | Hyperlink (allowlist `http://`, `https://`, `file://`, `mailto:`, control-stripped, 2048 B / 2048 entries; empty URI closes link) |
| `OSC 10 ; ?` / `11 ; ?` / `12 ; ?` | Query default fg / bg / cursor color → `ESC ] N;rgb:RRRR/GGGG/BBBB ESC \` |
| `OSC 52 ; sel ; base64` | Clipboard write (strict Base64, max 1 MiB decoded, gated by `osc52_write`; `?` read query ignored by default) |
| `OSC 133 ; A / B / C / D[;exit]` | Shell integration prompt/command/output/exit marks (preserved across reflow; enables `Ctrl+Shift+Up`/`Down` and `confirm_close_running`) |

## Resize, BiDi & Ligatures

- **Reflow:** Primary screen unwraps/re-wraps soft-wrapped lines without phantom spaces, keeps `width == 2` intact (safe down to `1x1`), preserves `prompt_mark`/styles/hyperlinks, tracks cursor/`DECSC`/`CSI s`, and prunes scrolled-off Kitty placements. Alternate screen (`?1049`) truncates/pads.
- **BiDi:** FriBidi (`FRIBIDI_PAR_LTR`) + HarfBuzz/SDL3_ttf shaping in logical order preserving combining marks and ZWNJ (`U+200C`); pure LTR/ASCII/CJK lines bypass FriBidi.
- **Ligatures:** When `ligatures = true`, contiguous LTR operator runs of length `2..8` with identical style/hyperlink/underline attributes are shaped via HarfBuzz (`TTF_DIRECTION_LTR`); normal ASCII cells remain on the batched GPU glyph atlas.

## Known Gaps (Not in v0.5.0)

- Sixel graphics protocol.
- Audible bell.
