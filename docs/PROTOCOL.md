# Terminal Protocol Support (v0.1)

`terminal` advertises `TERM=xterm-256color` and `COLORTERM=truecolor`. This document lists the exact DEC ANSI / XTerm sequences implemented in v0.1 and known gaps.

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
| `0x07` | BEL | Terminates `OSC` strings; otherwise ignored (no audible bell in v0.1) |
| `0x08` | BS | Move cursor left 1 column (stops at column 0; clears pending wrap) |
| `0x09` | HT | Advance cursor to next 8-column tab stop (clamped to right margin) |
| `0x0A` | LF | Line feed (scrolls active region if at bottom margin) |
| `0x0B` | VT | Same as LF |
| `0x0C` | FF | Same as LF |
| `0x0D` | CR | Move cursor to column 0 (clears pending wrap) |
| `0x0E` | SO | Select G1 charset |
| `0x0F` | SI | Select G0 charset |

### Cursor Movement & Save/Restore

| Sequence | Name | Behavior |
|---|---|---|
| `CSI Pn A` | CUU | Cursor up (respects scroll margins when inside region) |
| `CSI Pn B` | CUD | Cursor down (respects scroll margins when inside region) |
| `CSI Pn C` | CUF | Cursor forward |
| `CSI Pn D` | CUB | Cursor backward |
| `CSI Pn E` | CNL | Cursor next line, column 0 |
| `CSI Pn F` | CPL | Cursor previous line, column 0 |
| `CSI Pn G` | CHA | Cursor horizontal absolute (1-based column) |
| `CSI Pn d` | VPA | Cursor vertical absolute (1-based row; origin-relative under `DECOM`) |
| `CSI Pr ; Pc H` | CUP | Cursor position (1-based row, col; origin-relative under `DECOM`) |
| `CSI Pr ; Pc f` | HVP | Same as CUP |
| `ESC 7` / `ESC 8` | DECSC / DECRC | Save/restore cursor, pending wrap, SGR attrs, charsets, and origin mode (`DECOM`) |
| `CSI s` / `CSI u` | SCOSC / SCORC | Save/restore cursor position (separate from `DECSC`/`DECRC` slot) |

### Erase, Edit & Modes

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

- Reset (`0`), bold (`1`), underline (`4`), inverse (`7`), and corresponding resets (`22`, `24`, `27`).
- 16-color foreground (`30–37`, `90–97`) and background (`40–47`, `100–107`), default (`39`, `49`).
- 256-color palette (`38;5;n`, `48;5;n` and colon form `38:5:n`, `48:5:n`).
- 24-bit RGB truecolor (`38;2;r;g;b`, `48;2;r;g;b` and colon form `38:2::r:g:b`, `48:2::r:g:b`).

### DEC Private Modes (`CSI ? Ps h/l`)

| Mode | Name | Behavior |
|---|---|---|
| `?1` | DECCKM | Application cursor keys (affects arrows and Home/End emitted by input layer) |
| `?6` | DECOM | Origin mode (addresses relative to scroll region) |
| `?7` | DECAWM | Auto-wrap mode with deferred pending wrap |
| `?25` | DECTCEM | Cursor visibility |
| `?1049` | Alt screen | Switches primary ↔ alternate screen (no scrollback on alt) with implicit cursor save/restore |
| `?2004` | Bracketed paste | Wraps pasted text in `ESC[200~` .. `ESC[201~` |

### Character Sets, Keypad & Window Ops

| Sequence | Behavior |
|---|---|
| `ESC ( B` / `ESC ) B` | Designate US ASCII to G0 / G1 |
| `ESC ( 0` / `ESC ) 0` | Designate DEC Special Graphics (line-drawing box glyphs mapped to Unicode) to G0 / G1 |
| `ESC =` / `ESC >` | Accepted cleanly as `DECKPAM` / `DECKPNM` no-ops |
| `CSI 22 t` / `CSI 23 t` | Accepted cleanly and ignored (title push/pop in `smcup`/`rmcup`) |

### Device Queries (Fixed-Format Replies)

| Sequence | Reply |
|---|---|
| `CSI 5 n` | `ESC[0n` (DSR status OK) |
| `CSI 6 n` | `ESC[row;colR` (DSR cursor position, 1-based) |
| `CSI c` / `CSI 0 c` | `ESC[?62;c` (primary DA, fixed VT220-style response) |

Replies are dropped (never block the UI) if the `outbound` ring buffer is full, and are rate-limited against malicious flood loops.

### Operating System Commands (`OSC`)

Terminated by `BEL` (`0x07`) or `ST` (`ESC \`).

| Sequence | Behavior |
|---|---|
| `OSC 0 ; title` | Set window title (UTF-8 decoded, C0/DEL/C1 stripped, capped at 512 bytes) |
| `OSC 1 ; text` | Ignored |
| `OSC 2 ; title` | Set window title (same sanitization as `OSC 0`) |

## Known Gaps (Not in v0.1)

- Mouse reporting (`?1000`/`?1002`/`?1006`), focus reporting (`?1004`), OSC 52 clipboard, OSC 8 hyperlinks.
- Italic, strikethrough, dim, blink, curly/colored underlines.
- Reflow on window resize (lines truncate/pad in v0.1).
- Complex text shaping / BiDi reordering (Persian/Arabic text is decoded, stored, and selectable correctly, but rendered unshaped left-to-right; HarfBuzz/FriBidi are planned for v0.3).
- Guaranteed `vim`/`top` compatibility (`vttest` planned for v0.2).
