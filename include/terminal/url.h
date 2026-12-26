#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "terminal/terminal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Detect a plain-text URL ("https://", "http://", "file://", or "mailto:")
 * spanning `col` on a terminal line of `cols` cells.
 *
 * On success:
 * - Writes inclusive logical column bounds to `out_start_col` and `out_end_col`
 *   (if non-NULL). When the URL ends on a wide character (width == 2),
 *   `out_end_col` includes its trailing continuation cell (width == 0).
 * - Writes a sanitized, NUL-terminated UTF-8 URI (capped at TERM_MAX_URI_BYTES)
 *   to `out_uri` if `out_uri != NULL && out_cap > 0`.
 * - Returns true.
 *
 * Trims trailing sentence punctuation ('.', ',', ';', ':', '!', '?', '\'', '"')
 * and balances unmatched closing delimiters (')', ']', '}', '>') against
 * opening delimiters inside the URL so e.g. "(https://example.com/foo_(bar))"
 * yields "https://example.com/foo_(bar)".
 *
 * Stops at whitespace, empty cells (codepoint == 0), control characters, or
 * invalid URL characters; skips width == 0 continuation cells; rejects bare
 * schemes with empty body (e.g. "https://", "http://", "mailto:").
 * Returns false if no valid URL covers `col` or if the URI exceeds limits /
 * `out_cap` cannot hold the NUL-terminated URI. */
bool url_find_at_col(const TerminalCell *cells,
                     int cols,
                     int col,
                     int *out_start_col,
                     int *out_end_col,
                     char *out_uri,
                     size_t out_cap);

/* Find smart double-click word boundaries containing `col` on a terminal line
 * of `cols` cells.
 *
 * Classifies cells into three groups:
 * - Whitespace: codepoint == 0, ' ', or '\t'
 * - Word chars: ASCII alphanumeric, '_', '-', '.', '/', '~', and non-ASCII
 *               Unicode letters/marks/numbers (including Persian/Arabic/CJK)
 * - Punctuation: all other codepoints
 *
 * Expands left and right through cells of the same class as `col`.
 * Wide character pairs (width == 2 followed by width == 0) are treated as an
 * atomic unit so the returned inclusive [out_start_col, out_end_col] range
 * never splits a wide character.
 *
 * Returns true on success, or false on invalid arguments (NULL cells,
 * cols <= 0, or col out of [0, cols)). */
bool url_word_bounds_at_col(const TerminalCell *cells,
                            int cols,
                            int col,
                            int *out_start_col,
                            int *out_end_col);

#ifdef __cplusplus
}
#endif
