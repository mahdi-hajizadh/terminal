# Terminal Protocol Support (v0.7.0)

`terminal` advertises `TERM=xterm-256color`, `COLORTERM=truecolor`, `TERM_PROGRAM=terminal`, and `TERM_PROGRAM_VERSION=0.7.0` (plus `TERMINAL_CLI_TOOLKIT=1` when `cli_toolkit = true`). This document lists the DEC ANSI, XTerm, DCS, OSC, and Kitty sequences implemented as of v0.7.0 and remaining gaps.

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
| `0x08` | BS | Move cursor left 1 column (stops at active left margin; clears pending wrap) |
| `0x09` | HT | Advance to next programmable tab stop (default 8-col stops) |
| `0x0A` / `0x0B` / `0x0C` | LF / VT / FF | Line feed (scrolls active region if at bottom margin) |
| `0x0D` | CR | Move cursor to active left margin (clears pending wrap) |
| `0x0E` / `0x0F` | SO / SI | Select G1 / G0 charset |

### Tab Stops

| Sequence | Name | Behavior |
|---|---|---|
| `ESC H` | HTS | Set tab stop at current column |
| `CSI 0 g` / `CSI g` | TBC | Clear tab stop at current column |
| `CSI 3 g` | TBC | Clear all tab stops |
| `CSI Pn I` / `CSI Pn Z` | CHT / CBT | Forward / backward `n` tab stops |

### Cursor Movement, Style, Margins & Save/Restore

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Pn A/B/C/D` | CUU/CUD/CUF/CUB | Cursor up/down/forward/backward (clamped to active margins) |
| `CSI Pn e` / `CSI Pn a` | VPR / HPR | Relative vertical / horizontal movement |
| `CSI Pn E/F` | CNL / CPL | Next / previous line, active left margin |
| `CSI Pn G` / `CSI Pn \`` | CHA / HPA | Horizontal absolute (1-based; origin-relative under `DECOM` + `?69`) |
| `CSI Pn d` | VPA | Vertical absolute (1-based; origin-relative under `DECOM`) |
| `CSI Pr ; Pc H/f` | CUP / HVP | Cursor position (1-based; origin-relative under `DECOM`) |
| `CSI Ps SP q` | DECSCUSR | `0`/`1` blinking block, `2` steady block (default), `3` blinking underline, `4` steady underline, `5` blinking bar, `6` steady bar |
| `ESC 7` / `ESC 8` | DECSC / DECRC | Save/restore cursor, pending wrap, SGR attrs, underline style/color, hyperlink, charsets, `DECOM` |
| `CSI s` / `CSI u` | SCOSC / SCORC | Save/restore cursor position and pending wrap (when `?69` is **off**) |
| `CSI Pl ; Pr s` | DECSLRM | Set left/right margins `[Pl, Pr]` (1-based, requires `left < right`) and home cursor (when `?69` is **on**) |

### Erase, Edit, Reset & Modes

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Ps J` | ED | `0` cursor→end, `1` start→cursor, `2` entire screen, `3` clear scrollback (+ prune graphics) |
| `CSI Ps K` | EL | `0` cursor→end, `1` start→cursor, `2` entire line |
| `CSI Pn X/@/P/L/M` | ECH/ICH/DCH/IL/DL | Erase/insert/delete chars or lines (follows **BCE** and respects `DECSLRM` margins) |
| `CSI Pn b` | REP | Repeat preceding graphic character `n` times |
| `CSI 4 h` / `CSI 4 l` | IRM | Insert / Replace mode |
| `ESC c` | RIS | Full reset (screen, scrollback, grapheme store, graphics, hyperlinks, kbd stack, margins, modes, tab stops, SGR, cursor style) |
| `CSI ! p` | DECSTR | Soft reset (modes, scroll & horizontal margins, kbd stack, SGR, charsets, saved cursor) |
| `ESC # 8` | DECALN | Fill screen with `'E'` (resets horizontal margins) |

### Scrolling

`CSI Pt ; Pb r` (`DECSTBM`), `CSI Pn S` (`SU`), `CSI Pn T` (`SD`), `ESC D` (`IND`), `ESC M` (`RI`), `ESC E` (`NEL`) — all respect active `DECSLRM` horizontal margins when `?69` is set.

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
| `?69` | DECLRMM | Left/right margin mode (`CSI Pl ; Pr s` sets horizontal margins; disabled resets margins to `[0, cols-1]`) |
| `?1000` | Normal mouse | Press, release, wheel |
| `?1002` | Button-event mouse | Press, release, wheel, drag motion |
| `?1003` | Any-event mouse | All mouse motion |
| `?1004` | Focus events | `ESC[I` / `ESC[O` on window, mouse-click, and keyboard tab/pane switches |
| `?1006` | SGR mouse | `CSI < Pb ; Px ; Py M/m` (else X10 clamped to 223) |
| `?1049` | Alt screen | Primary ↔ alternate screen (separate kbd stack, no scrollback/reflow; resets horizontal margins on enter) |
| `?2004` | Bracketed paste | `ESC[200~` .. `ESC[201~` |
| `?2026` | Synchronized output | Holds redraws until `l` (ESU); 200 ms safety ceiling |
| `?2027` | Grapheme clusters | Mode 2027 grapheme cluster reporting/grouping (ZWJ, RI flags, skin tones, VS16 width promotion) |

Holding `Shift` bypasses active mouse tracking for local selection and scrollback scrolling.

### Mode & Window Queries (`DECRQM`, `CSI 14 t`, `CSI 16 t`, `CSI 18 t`)

- `CSI ? Ps $ p` (DEC private `DECRQM`) → `ESC[?Ps;Pm$y` where `Pm` = `1` (set), `2` (reset), `0` (unrecognized). Reports `?1`, `?5`, `?6`, `?7`, `?9`, `?25`, `?69`, `?1000`, `?1002`, `?1003`, `?1004`, `?1006`, `?1049`, `?2004`, `?2026`, `?2027`.
- `CSI Ps $ p` (ANSI `DECRQM`) → `ESC[Ps;Pm$y`. Reports ANSI mode `4` (`IRM`).
- `CSI 14 t` (window text area size in pixels) → `ESC[4;<rows*cell_h>;<cols*cell_w>t` (uses `terminal_set_cell_size()`, defaulting to `8x16`, clamped `1..512`).
- `CSI 16 t` (cell size in pixels — used by **Yazi** for Kitty Graphics preview sizing) → `ESC[6;<cell_h>;<cell_w>t`.
- `CSI 18 t` (window text area size in cells) → `ESC[8;<rows>;<cols>t`.
- The PTY also reports exact pixel geometry via `TIOCSWINSZ` (`ws_xpixel`/`ws_ypixel`, clamped `0..65535`) via `pty_resize_px()`.

### Device Control Strings (`DCS`)

- **`XTGETTCAP` (`DCS + q <hex>;... ST`, 4096 B cap):** Decodes hex-encoded terminfo capability names and replies:
  - Found: `ESC P 1 + r <hex>=<hex-val> ESC \` for `TN` (`xterm-256color`), `RGB` (`1`), `Tc` (`1`), `colors` (`256`), `Smulx` (`\E[4:%p1%dm`), `Setulc` (`\E[58:2::%p1%{65536}%/%d:%p1%{256}%/%{255}%&%d:%p1%{255}%&%d%;m`), `Sync` (`\E[?2026h`), `Su` (`1`).
  - Unknown: `ESC P 0 + r <hex> ESC \`.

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
- Mediums: `t=d` (inline), `t=f` (`O_NOFOLLOW`, `S_ISREG`, `<= 16 MiB`, `S`/`O`), `t=t` (same + safe unlink under `/tmp/` or `$TMPDIR/` containing `"tty-graphics-protocol"`), `t=s` (`shm_open` + `S`/`O` + `shm_unlink`).
- Actions: `a=t`, `a=T` (`C=1` keeps cursor), `a=p`, `a=d` (`a`/`A`, `i`/`I`, `c`/`C`, `y`/`Y`, `x`/`X`, `z`/`Z`), `a=q`.
- Source sub-rectangle cropping: `x`/`y`/`w`/`h` on `a=T`/`a=p` (clamped against image dimensions; `0` means full image).
- Formats: `f=24`, `f=32`, `f=100` (`libpng`), compression `o=z` (zlib), chunking `m=1`/`m=0`.
- Limits: max `4096x4096`, max `64 MiB` RGBA store (LRU eviction), max `1024` placements.

### Character Sets, Keypad & Device Queries

- `ESC ( B` / `ESC ) B` (ASCII), `ESC ( 0` / `ESC ) 0` (DEC Special Graphics).
- `ESC =` / `ESC >` (`DECKPAM`/`DECKPNM` no-ops), `CSI 22 t` / `CSI 23 t` (ignored title stack).
- `CSI 5 n` → `ESC[0n`; `CSI 6 n` → `ESC[row;colR` (origin-relative under `DECOM` + `?69`); `CSI c` / `0 c` → `ESC[?62;c`; `CSI > c` / `> 0 c` → `ESC[>0;10;1c`; `CSI > 0 q` / `> q` → `ESC P >|terminal 0.7.0 ESC \`.

### Operating System Commands (`OSC`)

Terminated by `BEL` (`0x07`) or `ST` (`ESC \`).

| Sequence | Behavior |
|---|---|
| `OSC 0 ; title` / `OSC 2 ; title` | Set window/tab title (UTF-8, C0/DEL/C1 stripped, capped at 512 bytes) |
| `OSC 1 ; text` | Ignored |
| `OSC 4 ; idx ; ?` | Query palette color (`0..15` synced via `terminal_set_palette_color`, `16..255` standard xterm cube/grayscale) → `ESC ] 4;idx;rgb:RRRR/GGGG/BBBB ESC \` |
| `OSC 7 ; file://host/path` | Track active pane CWD (validates `file://`, URL-decodes `%XX`, strips C0/DEL/C1 without splitting UTF-8, capped at 4096 bytes; inherited by new tabs/splits/windows) |
| `OSC 8 ; params ; uri` | Hyperlink (allowlist `http://`, `https://`, `file://`, `mailto:`, control-stripped, 2048 B / 2048 entries; empty URI closes link) |
| `OSC 9 ; 4 ; state [; pct]` | Progress bar: `state` clamped `0..4` (`0` none, `1` normal, `2` error, `3` indeterminate, `4` paused), `pct` clamped `0..100` (`state=0` clears pct) |
| `OSC 9 ; body` | Desktop notification (sanitized, body ≤ 512 B; gated by `desktop_notifications`, rate-limited 1000 ms, `notify-send --`) |
| `OSC 10 ; ?` / `11 ; ?` / `12 ; ?` | Query default fg / bg / cursor color → `ESC ] N;rgb:RRRR/GGGG/BBBB ESC \` |
| `OSC 52 ; sel ; base64` | Clipboard write (strict Base64, max 1 MiB decoded, gated by `osc52_write`; `?` read query ignored by default) |
| `OSC 133 ; A / B / C / D[;exit]` | Shell integration prompt/command/output/exit marks (preserved across reflow; enables `Ctrl+Shift+Up`/`Down` and `confirm_close_running`) |
| `OSC 777 ; notify ; title ; body` | Desktop notification (sanitized, title ≤ 256 B, body ≤ 512 B; gated by `desktop_notifications`, rate-limited 1000 ms, `notify-send --`) |

## Resize, Grapheme Clusters, BiDi & Ligatures

- **Grapheme clusters:** Up to `4096` unique clusters × `8` codepoints per terminal (`TERM_MAX_GRAPHEMES`, `TERM_MAX_GRAPHEME_CPS`). Handles ZWJ emoji (`👨‍👩‍👧‍👦`, `👩‍💻`), Regional Indicator pairs (`🇮🇷`), skin tone modifiers (`👍🏽`), and VS16 width promotion (`❤️`). Full UTF-8 extracted on both stream and rectangular copy (`terminal_extract_text` / `terminal_extract_rect`).
- **Reflow:** Primary screen unwraps/re-wraps soft-wrapped lines without phantom spaces, keeps `width == 2` intact (safe down to `1x1`), preserves `prompt_mark`/styles/hyperlinks/`grapheme_id`, tracks cursor/`DECSC`/`CSI s`, resets `DECSLRM` margins, and prunes scrolled-off Kitty placements. Alternate screen (`?1049`) truncates/pads.
- **BiDi:** FriBidi (`FRIBIDI_PAR_LTR`) + HarfBuzz/SDL3_ttf shaping in logical order preserving combining marks and ZWNJ (`U+200C`); pure LTR/ASCII/CJK lines bypass FriBidi.
- **Ligatures:** When `ligatures = true`, contiguous LTR operator runs of length `2..8` with identical style/hyperlink/underline attributes are shaped via HarfBuzz (`TTF_DIRECTION_LTR`); normal ASCII cells remain on the batched GPU glyph atlas.

## Known Gaps (Not in v0.7.0)

- Sixel graphics protocol.
- Audible bell.