#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Unicode replacement character emitted for invalid/truncated UTF-8. */
#define TERM_UTF8_REPLACEMENT 0xFFFDu

/* Incremental byte-by-byte UTF-8 decoder.
 * Implements Unicode maximal-subpart error recovery: overlong encodings,
 * UTF-16 surrogates (U+D800..U+DFFF), codepoints > U+10FFFF, truncated
 * sequences, and stray continuation bytes emit U+FFFD without consuming
 * the following valid start byte. */
typedef struct {
    uint32_t codepoint; /* accumulated codepoint bits */
    uint8_t  expected;  /* total bytes expected (0 = idle, else 2..4) */
    uint8_t  seen;      /* bytes consumed so far (1..expected) */
    uint8_t  min_b2;    /* minimum valid second byte */
    uint8_t  max_b2;    /* maximum valid second byte */
} Utf8Decoder;

/* Reset decoder to the idle state. */
void utf8_decoder_reset(Utf8Decoder *dec);

/* Returns true if the decoder is partway through a multi-byte sequence. */
static inline bool utf8_decoder_is_pending(const Utf8Decoder *dec)
{
    return dec->expected != 0;
}

/* Feed one byte into the decoder.
 * Writes 0, 1, or 2 decoded codepoints to out[0..1] and returns the count.
 * A return value of 2 occurs when an incomplete or invalid multi-byte prefix
 * is terminated by a byte that itself completes immediately (an ASCII byte
 * or an invalid lead byte), yielding out[0] = U+FFFD and out[1] = that byte's
 * result. */
size_t utf8_decoder_feed(Utf8Decoder *dec, uint8_t byte, uint32_t out[2]);

/* Flush a pending incomplete sequence (e.g. on control interrupt or EOF).
 * If a sequence was in progress, resets the decoder, writes U+FFFD to *out,
 * and returns 1. Otherwise returns 0. */
size_t utf8_decoder_flush(Utf8Decoder *dec, uint32_t *out);

/* Encode a Unicode scalar value to UTF-8 in out (must hold at least 4 bytes).
 * Surrogates and values > U+10FFFF are encoded as U+FFFD.
 * Returns the number of bytes written (1..4). */
size_t utf8_encode(uint32_t codepoint, char out[4]);
