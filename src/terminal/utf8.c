#include "terminal/utf8.h"

void utf8_decoder_reset(Utf8Decoder *dec)
{
    if (dec == NULL) {
        return;
    }
    dec->codepoint = 0u;
    dec->expected = 0u;
    dec->seen = 0u;
    dec->min_b2 = 0u;
    dec->max_b2 = 0u;
}

static size_t feed_idle(Utf8Decoder *dec, uint8_t byte, uint32_t *out)
{
    if (byte <= 0x7Fu) {
        *out = (uint32_t)byte;
        return 1u;
    }

    if (byte >= 0xC2u && byte <= 0xDFu) {
        dec->codepoint = (uint32_t)(byte & 0x1Fu);
        dec->expected = 2u;
        dec->seen = 1u;
        dec->min_b2 = 0x80u;
        dec->max_b2 = 0xBFu;
        return 0u;
    }

    if (byte >= 0xE0u && byte <= 0xEFu) {
        dec->codepoint = (uint32_t)(byte & 0x0Fu);
        dec->expected = 3u;
        dec->seen = 1u;
        dec->min_b2 = (byte == 0xE0u) ? 0xA0u : 0x80u;
        dec->max_b2 = (byte == 0xEDu) ? 0x9Fu : 0xBFu;
        return 0u;
    }

    if (byte >= 0xF0u && byte <= 0xF4u) {
        dec->codepoint = (uint32_t)(byte & 0x07u);
        dec->expected = 4u;
        dec->seen = 1u;
        dec->min_b2 = (byte == 0xF0u) ? 0x90u : 0x80u;
        dec->max_b2 = (byte == 0xF4u) ? 0x8Fu : 0xBFu;
        return 0u;
    }

    /* Stray continuation (0x80..0xBF), overlong 2-byte lead (0xC0..0xC1),
     * or byte above U+10FFFF lead range (0xF5..0xFF). */
    *out = TERM_UTF8_REPLACEMENT;
    return 1u;
}

size_t utf8_decoder_feed(Utf8Decoder *dec, uint8_t byte, uint32_t out[2])
{
    if (dec == NULL || out == NULL) {
        return 0u;
    }

    if (dec->expected == 0u) {
        return feed_idle(dec, byte, &out[0]);
    }

    uint8_t lo = (dec->seen == 1u) ? dec->min_b2 : 0x80u;
    uint8_t hi = (dec->seen == 1u) ? dec->max_b2 : 0xBFu;

    if (byte < lo || byte > hi) {
        /* Invalid/truncated continuation: emit U+FFFD for the bad prefix
         * and reprocess this byte in the idle state (maximal subpart). */
        out[0] = TERM_UTF8_REPLACEMENT;
        utf8_decoder_reset(dec);
        return 1u + feed_idle(dec, byte, &out[1]);
    }

    dec->codepoint = (dec->codepoint << 6) | (uint32_t)(byte & 0x3Fu);
    dec->seen++;

    if (dec->seen == dec->expected) {
        uint32_t cp = dec->codepoint;
        utf8_decoder_reset(dec);
        out[0] = cp;
        return 1u;
    }

    return 0u;
}

size_t utf8_decoder_flush(Utf8Decoder *dec, uint32_t *out)
{
    if (dec == NULL || dec->expected == 0u) {
        return 0u;
    }
    utf8_decoder_reset(dec);
    if (out != NULL) {
        *out = TERM_UTF8_REPLACEMENT;
    }
    return 1u;
}

size_t utf8_encode(uint32_t codepoint, char out[4])
{
    if ((codepoint >= 0xD800u && codepoint <= 0xDFFFu) || codepoint > 0x10FFFFu) {
        codepoint = TERM_UTF8_REPLACEMENT;
    }

    if (codepoint <= 0x7Fu) {
        out[0] = (char)codepoint;
        return 1u;
    }
    if (codepoint <= 0x7FFu) {
        out[0] = (char)(0xC0u | (codepoint >> 6));
        out[1] = (char)(0x80u | (codepoint & 0x3Fu));
        return 2u;
    }
    if (codepoint <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (codepoint >> 12));
        out[1] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (codepoint & 0x3Fu));
        return 3u;
    }
    out[0] = (char)(0xF0u | (codepoint >> 18));
    out[1] = (char)(0x80u | ((codepoint >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((codepoint >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (codepoint & 0x3Fu));
    return 4u;
}
