#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/utf8.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "test_utf8 FAILED at line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

static size_t decode_all(const uint8_t *bytes, size_t len, bool flush,
                         uint32_t *cps, size_t cap)
{
    Utf8Decoder dec;
    utf8_decoder_reset(&dec);
    size_t count = 0u;
    for (size_t i = 0u; i < len; i++) {
        uint32_t out[2];
        size_t n = utf8_decoder_feed(&dec, bytes[i], out);
        CHECK(n <= 2u);
        for (size_t k = 0u; k < n; k++) {
            CHECK(count < cap);
            cps[count++] = out[k];
        }
    }
    if (flush) {
        uint32_t cp = 0u;
        if (utf8_decoder_flush(&dec, &cp) > 0u) {
            CHECK(count < cap);
            cps[count++] = cp;
        }
        CHECK(!utf8_decoder_is_pending(&dec));
    }
    return count;
}

static void check_seq(const uint8_t *bytes, size_t len, bool flush,
                      const uint32_t *expected, size_t expected_len)
{
    uint32_t got[64];
    size_t n = decode_all(bytes, len, flush, got, 64u);
    CHECK(n == expected_len);
    for (size_t i = 0u; i < n; i++) {
        CHECK(got[i] == expected[i]);
    }
}

static void test_valid_multibyte_and_persian(void)
{
    /* ASCII boundaries */
    const uint8_t ascii[] = {0x00, 'A', 'z', 0x7F};
    const uint32_t ascii_exp[] = {0x00, 'A', 'z', 0x7F};
    check_seq(ascii, sizeof(ascii), true, ascii_exp, 4u);

    /* Persian letters whose continuation bytes are in 0x80..0x9F:
     * م U+0645 (D9 85), ن U+0646 (D9 86), و U+0648 (D9 88), ی U+06CC (DB 8C) */
    const uint8_t persian[] = {0xD9, 0x85, 0xD9, 0x86, 0xD9, 0x88, 0xDB, 0x8C};
    const uint32_t persian_exp[] = {0x0645u, 0x0646u, 0x0648u, 0x06CCu};
    check_seq(persian, sizeof(persian), true, persian_exp, 4u);

    /* Cyrillic М U+041C (D0 9C) — continuation byte is 0x9C (8-bit ST) */
    const uint8_t cyr[] = {0xD0, 0x9C};
    const uint32_t cyr_exp[] = {0x041Cu};
    check_seq(cyr, sizeof(cyr), true, cyr_exp, 1u);

    /* CJK 中 U+4E2D (E4 B8 AD), Euro € U+20AC (E2 82 AC), Emoji 😀 U+1F600 */
    const uint8_t multi[] = {
        0xE4, 0xB8, 0xAD,
        0xE2, 0x82, 0xAC,
        0xF0, 0x9F, 0x98, 0x80
    };
    const uint32_t multi_exp[] = {0x4E2Du, 0x20ACu, 0x1F600u};
    check_seq(multi, sizeof(multi), true, multi_exp, 3u);
}

static void test_overlong_surrogate_and_range(void)
{
    /* Overlong 2-byte leads 0xC0, 0xC1 */
    const uint8_t ov2[] = {0xC0, 0xAF, 'X'};
    const uint32_t ov2_exp[] = {0xFFFDu, 0xFFFDu, 'X'};
    check_seq(ov2, sizeof(ov2), true, ov2_exp, 3u);

    const uint8_t ov2b[] = {0xC1, 0xBF, 'Y'};
    const uint32_t ov2b_exp[] = {0xFFFDu, 0xFFFDu, 'Y'};
    check_seq(ov2b, sizeof(ov2b), true, ov2b_exp, 3u);

    /* Overlong 3-byte (E0 80..9F xx) */
    const uint8_t ov3[] = {0xE0, 0x80, 0xAF, 'A'};
    const uint32_t ov3_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 'A'};
    check_seq(ov3, sizeof(ov3), true, ov3_exp, 4u);

    const uint8_t ov3b[] = {0xE0, 0x9F, 0xBF, 'B'};
    const uint32_t ov3b_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 'B'};
    check_seq(ov3b, sizeof(ov3b), true, ov3b_exp, 4u);

    /* Overlong 4-byte (F0 80..8F xx xx) */
    const uint8_t ov4[] = {0xF0, 0x80, 0x80, 0xAF, 'C'};
    const uint32_t ov4_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 0xFFFDu, 'C'};
    check_seq(ov4, sizeof(ov4), true, ov4_exp, 5u);

    /* UTF-16 surrogates U+D800, U+DBFF, U+DFFF */
    const uint8_t sur1[] = {0xED, 0xA0, 0x80, 'S'};
    const uint32_t sur1_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 'S'};
    check_seq(sur1, sizeof(sur1), true, sur1_exp, 4u);

    const uint8_t sur2[] = {0xED, 0xBF, 0xBF, 'T'};
    const uint32_t sur2_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 'T'};
    check_seq(sur2, sizeof(sur2), true, sur2_exp, 4u);

    /* > U+10FFFF */
    const uint8_t hi1[] = {0xF4, 0x90, 0x80, 0x80, 'H'};
    const uint32_t hi1_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 0xFFFDu, 'H'};
    check_seq(hi1, sizeof(hi1), true, hi1_exp, 5u);

    const uint8_t hi2[] = {0xF5, 0xF6, 0xFE, 0xFF, 'Z'};
    const uint32_t hi2_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 0xFFFDu, 'Z'};
    check_seq(hi2, sizeof(hi2), true, hi2_exp, 5u);

    /* Stray continuation bytes */
    const uint8_t stray[] = {0x80, 0x9F, 0xBF, 'K'};
    const uint32_t stray_exp[] = {0xFFFDu, 0xFFFDu, 0xFFFDu, 'K'};
    check_seq(stray, sizeof(stray), true, stray_exp, 4u);
}

static void test_truncated_recovery(void)
{
    /* Truncated 2-byte followed by ASCII */
    const uint8_t t1[] = {0xD9, 'A'};
    const uint32_t t1_exp[] = {0xFFFDu, 'A'};
    check_seq(t1, sizeof(t1), true, t1_exp, 2u);

    /* Truncated 3-byte (2 bytes seen) followed by valid 2-byte Persian م */
    const uint8_t t2[] = {0xE2, 0x82, 0xD9, 0x85};
    const uint32_t t2_exp[] = {0xFFFDu, 0x0645u};
    check_seq(t2, sizeof(t2), true, t2_exp, 2u);

    /* Truncated 4-byte (3 bytes seen) followed by valid 3-byte 中 */
    const uint8_t t3[] = {0xF0, 0x9F, 0x98, 0xE4, 0xB8, 0xAD};
    const uint32_t t3_exp[] = {0xFFFDu, 0x4E2Du};
    check_seq(t3, sizeof(t3), true, t3_exp, 2u);

    /* Truncated at EOF flushed as single U+FFFD */
    const uint8_t t4[] = {0xF0, 0x9F};
    const uint32_t t4_exp[] = {0xFFFDu};
    check_seq(t4, sizeof(t4), true, t4_exp, 1u);

    /* Without flush, pending stays true */
    Utf8Decoder dec;
    utf8_decoder_reset(&dec);
    uint32_t out[2];
    CHECK(utf8_decoder_feed(&dec, 0xD9, out) == 0u);
    CHECK(utf8_decoder_is_pending(&dec));
    CHECK(utf8_decoder_flush(&dec, &out[0]) == 1u);
    CHECK(out[0] == 0xFFFDu);
    CHECK(!utf8_decoder_is_pending(&dec));
    CHECK(utf8_decoder_flush(&dec, &out[0]) == 0u);
}

static void test_full_scalar_roundtrip(void)
{
    for (uint32_t cp = 0u; cp <= 0x10FFFFu; cp++) {
        char buf[4];
        size_t n = utf8_encode(cp, buf);
        CHECK(n >= 1u && n <= 4u);

        uint32_t decoded[4];
        size_t dn = decode_all((const uint8_t *)buf, n, true, decoded, 4u);
        CHECK(dn == 1u);
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            CHECK(decoded[0] == TERM_UTF8_REPLACEMENT);
        } else {
            CHECK(decoded[0] == cp);
        }
    }

    /* Above U+10FFFF encodes as U+FFFD */
    char buf[4];
    size_t n = utf8_encode(0x110000u, buf);
    const uint32_t exp[] = {TERM_UTF8_REPLACEMENT};
    check_seq((const uint8_t *)buf, n, true, exp, 1u);
}

int main(void)
{
    test_valid_multibyte_and_persian();
    test_overlong_surrogate_and_range();
    test_truncated_recovery();
    test_full_scalar_roundtrip();
    printf("test_utf8: all tests passed\n");
    return 0;
}
