# Terminal Protocol Support (v0.3.0)

`terminal` advertises `TERM=xterm-256color` and `COLORTERM=truecolor`. This document lists the DEC ANSI / XTerm sequences implemented as of v0.3.0 (incorporating the v0.2 engine upgrade and v0.3 BiDi/reflow frontend) and remaining gaps.

## Parser Rules

- State machine follows Paul Williams' DEC ANSI parser, adapted for UTF-8. State persists across `terminal_feed()` calls (splitting input at any byte boundary yields identical results).
- **8-bit C1 controls (`0x80..0x9F`) are disabled in every parser state** so UTF-8 continuation bytes (e.g., Persian `م` `0xD9 0x85`, `ن` `0xD9 0x86`, `و` `0xD9 0x88`, `ی` `0xDB 0x8C`, Cyrillic `М` `0xD0 0x9C`) pass intact through `GROUND` and `OSC`.
- Invalid UTF-8 sequences decode to `U+FFFD` using maximal-subpart recovery without discarding the next valid start byte.
- C0 controls inside `CSI` execute immediately; `CAN` (`0x18`) and `SUB` (`0x1A`) abort the sequence.
- Hard limits:
  - Max CSI parameters: `16` (each clamped to `0..65535`).
  - Max colon sub-parameters per parameter: `8` (each clamped to `0..65535`); extra sub-parameters are skipped without desynchronizing later `;` parameters.
  - Max intermediates: `4`.
  - Max string payload (`OSC`, `DCS`, `APC`, `PM`, `SOS`): `4096` bytes.
- Unsupported `DCS`, `APC`, `PM`, and `SOS` strings are safely consumed until `ST` (`ESC \`).

## Supported Sequences

### C0 Controls

| Byte | Name | Behavior |
|---|---|---|
| `0x07` | BEL | Terminates `OSC` strings; otherwise ignored (no audible bell) |
| `0x08` | BS | Move cursor left 1 column (stops at column 0; clears pending wrap) |
| `0x09` | HT | Advance cursor to next programmable tab stop (default 8-column stops, clamped to right margin) |
| `0x0A` | LF | Line feed (scrolls active region if at bottom margin) |
| `0x0B` | VT | Same as LF |
| `0x0C` | FF | Same as LF |
| `0x0D` | CR | Move cursor to column 0 (clears pending wrap) |
| `0x0E` | SO | Select G1 charset |
| `0x0F` | SI | Select G0 charset |

### Tab Stops

| Sequence | Name | Behavior |
|---|---|---|
| `ESC H` | HTS | Set a horizontal tab stop at the current cursor column |
| `CSI 0 g` / `CSI g` | TBC | Clear tab stop at the current cursor column |
| `CSI 3 g` | TBC | Clear all tab stops |
| `CSI Pn I` | CHT | Cursor horizontal forward tabulation (`n` stops) |
| `CSI Pn Z` | CBT | Cursor horizontal backward tabulation (`n` stops) |

Resizing preserves existing user-defined tab stops and populates newly added columns with default 8-column stops.

### Cursor Movement, Style & Save/Restore

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Pn A` | CUU | Cursor up (respects scroll margins when inside region) |
| `CSI Pn B` | CUD | Cursor down (respects scroll margins when inside region) |
| `CSI Pn e` | VPR | Vertical position relative (same as CUD) |
| `CSI Pn C` | CUF | Cursor forward |
| `CSI Pn a` | HPR | Horizontal position relative (same as CUF) |
| `CSI Pn D` | CUB | Cursor backward |
| `CSI Pn E` | CNL | Cursor next line, column 0 |
| `CSI Pn F` | CPL | Cursor previous line, column 0 |
| `CSI Pn G` | CHA | Cursor horizontal absolute (1-based column) |
| `CSI Pn \`` | HPA | Horizontal position absolute (same as CHA) |
| `CSI Pn d` | VPA | Cursor vertical absolute (1-based row; origin-relative under `DECOM`) |
| `CSI Pr ; Pc H` | CUP | Cursor position (1-based row, col; origin-relative under `DECOM`) |
| `CSI Pr ; Pc f` | HVP | Same as CUP |
| `CSI Ps SP q` | DECSCUSR | Cursor style: `0`/`1` blinking block, `2` steady block (default), `3` blinking underline, `4` steady underline, `5` blinking bar, `6` steady bar |
| `ESC 7` / `ESC 8` | DECSC / DECRC | Save/restore cursor, pending wrap, SGR attrs, charsets, and origin mode (`DECOM`) |
| `CSI s` / `CSI u` | SCOSC / SCORC | Save/restore cursor position and pending wrap (separate from `DECSC`/`DECRC` slot) |

### Erase, Edit, Reset & Modes

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Ps J` | ED | Erase in display: `0` cursor→end, `1` start→cursor, `2` entire screen, `3` clear scrollback only |
| `CSI Ps K` | EL | Erase in line: `0` cursor→end, `1` start→cursor, `2` entire line |
| `CSI Pn X` | ECH | Erase `n` characters from cursor (cursor does not move) |
| `CSI Pn @` | ICH | Insert `n` blank characters at cursor |
| `CSI Pn P` | DCH | Delete `n` characters at cursor |
| `CSI Pn L` | IL | Insert `n` blank lines inside scroll region |
| `CSI Pn M` | DL | Delete `n` lines inside scroll region |
| `CSI Pn b` | REP | Repeat preceding graphic character `n` times |
| `CSI 4 h` / `CSI 4 l` | IRM | Insert / Replace mode |
| `ESC c` | RIS | Full reset (screen, scrollback, modes, tab stops, SGR, charsets, cursor style) |
| `CSI ! p` | DECSTR | Soft terminal reset (modes, scroll region, SGR, charsets, saved cursor) |
| `ESC # 8` | DECALN | Fill screen with `'E'` (DEC screen alignment test) |

All erase, insert, delete, and scroll fills follow **BCE** (Background Color Erase): newly cleared cells inherit the current SGR background color and empty `codepoint = 0`.

### Scrolling

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Pt ; Pb r` | DECSTBM | Set top/bottom scrolling region (1-based; homes cursor) |
| `CSI Pn S` | SU | Scroll region up `n` lines |
| `CSI Pn T` | SD | Scroll region down `n` lines |
| `ESC D` | IND | Index (down 1 line, scroll region if at bottom) |
| `ESC M` | RI | Reverse index (up 1 line, scroll region if at top) |
| `ESC E` | NEL | Next line (CR + IND) |

### SGR Attributes & Colors (`CSI ... m`)

- Reset (`0`), bold (`1`), dim/faint (`2`), italic (`3`), underline (`4`), blink (`5`), inverse (`7`), hidden/invisible (`8`), strikethrough (`9`).
- Corresponding resets: `22` (clears bold **and** dim), `23` (italic), `24` (underline), `25` (blink), `27` (inverse), `28` (hidden), `29` (strikethrough).
- 16-color foreground (`30–37`, `90–97`) and background (`40–47`, `100–107`), default (`39`, `49`).
- 256-color palette (`38;5;n`, `48;5;n` and colon form `38:5:n`, `48:5:n`).
- 24-bit RGB truecolor (`38;2;r;g;b`, `48;2;r;g;b` and colon form `38:2::r:g:b`, `48:2::r:g:b`).

### DEC Private Modes (`CSI ? Ps h/l`)

| Mode | Name | Behavior |
|---|---|---|
| `?1` | DECCKM | Application cursor keys (affects arrows and Home/End emitted by input layer) |
| `?6` | DECOM | Origin mode (addresses relative to scroll region) |
| `?7` | DECAWM | Auto-wrap mode with deferred pending wrap |
| `?9` | X10 mouse | Report button press only (disabling a non-matching mouse mode preserves the active mode) |
| `?25` | DECTCEM | Cursor visibility |
| `?1000` | Normal mouse | Report button press, release, and scroll wheel |
| `?1002` | Button-event mouse | Report press, release, wheel, and drag motion while a button is held |
| `?1003` | Any-event mouse | Report all mouse motion (including hover) |
| `?1004` | Focus events | Emit `ESC[I` on focus gain and `ESC[O` on focus loss (window and split-pane switches) |
| `?1006` | SGR mouse | Encode mouse reports as `CSI < Pb ; Px ; Py M/m` (otherwise legacy X10 `CSI M Cb Cx Cy` clamped to 223) |
| `?1049` | Alt screen | Switches primary ↔ alternate screen (no scrollback, no reflow on alt) with implicit cursor save/restore |
| `?2004` | Bracketed paste | Wraps pasted text in `ESC[200~` .. `ESC[201~` |
| `?2026` | Synchronized output | Holds pane redraws during atomic frame updates; `l` (ESU) bumps generation and flushes; 200 ms safety ceiling prevents stalls |

Holding `Shift` bypasses active mouse tracking (`?9`/`?1000`/`?1002`/`?1003`) for local text selection and scrollback scrolling.

### Character Sets, Keypad & Window Ops

| Sequence | Behavior |
|---|---|
| `ESC ( B` / `ESC ) B` | Designate US ASCII to G0 / G1 |
| `ESC ( 0` / `ESC ) 0` | Designate DEC Special Graphics (line-drawing box glyphs mapped to Unicode) to G0 / G1 |
| `ESC =` / `ESC >` | Accepted cleanly as `DECKPAM` / `DECKPNM` no-ops |
| `CSI 22 t` / `CSI 23 t` | Accepted cleanly and ignored (title push/pop in `smcup`/`rmcup`) |

### Device Queries (Fixed-Format Replies)

| Sequence | Name | Reply |
|---|---|---|
| `CSI 5 n` | DSR | `ESC[0n` (status OK) |
| `CSI 6 n` | DSR | `ESC[row;colR` (cursor position, 1-based; origin-relative under `DECOM`) |
| `CSI c` / `CSI 0 c` | DA1 | `ESC[?62;c` (primary VT220-style response) |
| `CSI > c` / `CSI > 0 c` | DA2 | `ESC[>0;10;1c` (secondary DA response) |
| `CSI > 0 q` / `CSI > q` | XTVERSION | `ESC P >\|terminal 0.3.0 ESC \` |

Replies are dropped (never block the UI) if the `outbound` ring buffer is full, and are rate-limited against malicious flood loops.

### Operating System Commands (`OSC`)

Terminated by `BEL` (`0x07`) or `ST` (`ESC \`).

| Sequence | Behavior |
|---|---|
| `OSC 0 ; title` | Set window/tab title (UTF-8 decoded, C0/DEL/C1 stripped, capped at 512 bytes) |
| `OSC 1 ; text` | Ignored |
| `OSC 2 ; title` | Set window/tab title (same sanitization as `OSC 0`) |

## Resize & Reflow Behavior

- **Primary screen:** Logical lines joined by `wrapped` flags are unwrapped and re-wrapped to the new width without introducing phantom spaces from wide-char wrap padding. Explicit spaces up to the last non-empty cell or cursor column are kept. `width == 2` characters are never split (safe down to `1x1`). Cursor, `DECSC`, and `CSI s` positions are tracked across resizes. Excess top lines are trimmed of trailing blanks and pushed into scrollback (bounded by `scrollback_lines`); growing height pulls lines back out of scrollback.
- **Alternate screen (`?1049`):** Truncates/pads lines directly via `screen_resize()` (matches TUI full-screen application expectations).

## BiDi & Complex Script Rendering

- Logical storage remains strictly standard UTF-8 codepoint order (so shell editing, copy/paste, and program output are unaltered).
- When `bidi_enabled = true`, lines containing RTL codepoints are analyzed with FriBidi (`FRIBIDI_PAR_LTR` base direction) producing bijective `v2l`/`l2v` maps while keeping wide-char pairs atomic.
- Arabic/Persian runs (including adjacent mirrored punctuation, combining marks, and ZWNJ `U+200C`) are shaped in logical order via HarfBuzz / SDL3_ttf `TTF_SetFontDirection`.
- Pure LTR/ASCII/CJK lines bypass FriBidi and shaping completely.

## Known Gaps (Not in v0.3.0)

- OSC 52 clipboard access and OSC 8 hyperlinks.
- Curly/colored underlines and underline styles (`4:x`).
- Kitty keyboard protocol and Sixel/Kitty graphics protocols.
- Audible bell and visual bell flash.
