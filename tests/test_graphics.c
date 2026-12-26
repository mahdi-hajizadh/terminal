#include "terminal/graphics.h"

#include <errno.h>
#include <fcntl.h>
#include <png.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define CHECK(expr) do {                                                \
    if (!(expr)) {                                                      \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1);                                                        \
    }                                                                   \
} while (0)

/* ---------- test helpers ---------- */

static char *b64_encode(const uint8_t *in, size_t len, size_t *out_len)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t cap = ((len + 2u) / 3u) * 4u + 1u;
    char *out = malloc(cap);
    CHECK(out != NULL);

    size_t o = 0;
    for (size_t i = 0; i < len; i += 3u) {
        uint32_t a = in[i];
        uint32_t b = (i + 1u < len) ? in[i + 1u] : 0u;
        uint32_t c = (i + 2u < len) ? in[i + 2u] : 0u;
        uint32_t v = (a << 16) | (b << 8) | c;
        out[o++] = tbl[(v >> 18) & 63u];
        out[o++] = tbl[(v >> 12) & 63u];
        out[o++] = (i + 1u < len) ? tbl[(v >> 6) & 63u] : '=';
        out[o++] = (i + 2u < len) ? tbl[v & 63u] : '=';
    }
    out[o] = '\0';
    if (out_len) {
        *out_len = o;
    }
    return out;
}

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} MemBuf;

static void png_mem_write(png_structp png_ptr, png_bytep data, size_t length)
{
    MemBuf *mb = (MemBuf *)png_get_io_ptr(png_ptr);
    if (mb->len + length > mb->cap) {
        size_t ncap = mb->cap ? mb->cap * 2u : 1024u;
        while (ncap < mb->len + length) ncap *= 2u;
        uint8_t *tmp = realloc(mb->data, ncap);
        CHECK(tmp != NULL);
        mb->data = tmp;
        mb->cap = ncap;
    }
    memcpy(mb->data + mb->len, data, length);
    mb->len += length;
}

static void png_mem_flush(png_structp png_ptr)
{
    (void)png_ptr;
}

static MemBuf make_png_rgba(uint32_t w, uint32_t h, const uint8_t *rgba)
{
    MemBuf mb = {0};
    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    CHECK(png_ptr != NULL);
    png_infop info_ptr = png_create_info_struct(png_ptr);
    CHECK(info_ptr != NULL);
    CHECK(setjmp(png_jmpbuf(png_ptr)) == 0);

    png_set_write_fn(png_ptr, &mb, png_mem_write, png_mem_flush);
    png_set_IHDR(png_ptr, info_ptr, w, h, 8, PNG_COLOR_TYPE_RGBA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png_ptr, info_ptr);

    png_bytep *rows = malloc((size_t)h * sizeof(png_bytep));
    CHECK(rows != NULL);
    for (uint32_t y = 0; y < h; y++) {
        rows[y] = (png_bytep)(uintptr_t)(rgba + (size_t)y * (size_t)w * 4u);
    }
    png_write_image(png_ptr, rows);
    png_write_end(png_ptr, NULL);
    free(rows);
    png_destroy_write_struct(&png_ptr, &info_ptr);
    return mb;
}

static MemBuf zlib_compress_bytes(const uint8_t *in, size_t len)
{
    MemBuf mb = {0};
    uLongf bound = compressBound((uLong)len);
    mb.data = malloc((size_t)bound);
    CHECK(mb.data != NULL);
    uLongf out_len = bound;
    int rc = compress(mb.data, &out_len, in, (uLong)len);
    CHECK(rc == Z_OK);
    mb.len = (size_t)out_len;
    mb.cap = (size_t)bound;
    return mb;
}

static bool send_apc(TerminalGraphics *g, const char *hdr,
                     const uint8_t *b64, size_t b64_len,
                     int cur_row, int cur_col, int term_cols, int term_rows,
                     int *adv_rows, int *adv_col,
                     char *reply, size_t reply_cap, size_t *reply_len)
{
    size_t hlen = strlen(hdr);
    size_t total = hlen + (b64_len ? (1u + b64_len) : 0u);
    uint8_t *buf = malloc(total ? total : 1u);
    CHECK(buf != NULL);
    memcpy(buf, hdr, hlen);
    if (b64_len) {
        buf[hlen] = ';';
        memcpy(buf + hlen + 1u, b64, b64_len);
    }
    bool changed = gfx_handle_apc(g, buf, total,
                                  cur_row, cur_col, term_cols, term_rows,
                                  adv_rows, adv_col,
                                  reply, reply_cap, reply_len);
    free(buf);
    return changed;
}

/* ---------- tests ---------- */

static void test_rgb_and_rgba(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);
    CHECK(gfx_placement_count(g) == 0);

    /* f=24 RGB 2x1 */
    const uint8_t rgb[6] = { 255, 0, 0, 0, 255, 128 };
    size_t b64_len = 0;
    char *b64 = b64_encode(rgb, sizeof(rgb), &b64_len);

    char reply[128];
    size_t rlen = 0;
    int adv_r = 0, adv_c = 0;
    bool changed = send_apc(g, "Ga=T,f=24,s=2,v=1,i=10",
                            (const uint8_t *)b64, b64_len,
                            3, 4, 80, 24, &adv_r, &adv_c,
                            reply, sizeof(reply), &rlen);
    free(b64);
    CHECK(changed);
    CHECK(strcmp(reply, "\x1b_Gi=10;OK\x1b\\") == 0);
    CHECK(rlen == strlen(reply));
    CHECK(adv_r == 0); /* 1 row image -> stays on same row */
    CHECK(adv_c == 1); /* 2px / 8px = ceil 1 col */

    const TerminalGfxImage *img = gfx_find_image(g, 10);
    CHECK(img != NULL);
    CHECK(img->id == 10 && img->width == 2 && img->height == 1);
    CHECK(img->rgba[0] == 255 && img->rgba[1] == 0 && img->rgba[2] == 0 && img->rgba[3] == 255);
    CHECK(img->rgba[4] == 0 && img->rgba[5] == 255 && img->rgba[6] == 128 && img->rgba[7] == 255);
    CHECK(gfx_placement_count(g) == 1);
    const TerminalGfxPlacement *p = gfx_placement_at(g, 0);
    CHECK(p && p->image_id == 10 && p->abs_row == 3 && p->col == 4);

    /* f=32 RGBA 2x2 with whitespace in base64 and C=1 (no cursor move), c=5,r=3 */
    const uint8_t rgba[16] = {
        1, 2, 3, 4,     5, 6, 7, 8,
        9, 10, 11, 12,  13, 14, 15, 16
    };
    b64 = b64_encode(rgba, sizeof(rgba), &b64_len);
    size_t ws_cap = b64_len + 8u;
    char *b64_ws = malloc(ws_cap);
    CHECK(b64_ws != NULL);
    size_t pos = 0;
    b64_ws[pos++] = '\n';
    memcpy(b64_ws + pos, b64, b64_len / 2u);
    pos += b64_len / 2u;
    b64_ws[pos++] = '\r';
    b64_ws[pos++] = ' ';
    memcpy(b64_ws + pos, b64 + b64_len / 2u, b64_len - b64_len / 2u);
    pos += b64_len - b64_len / 2u;
    b64_ws[pos++] = '\t';
    free(b64);

    changed = send_apc(g, "Ga=T,f=32,s=2,v=2,i=11,p=7,c=5,r=3,z=-2,C=1,q=1",
                       (const uint8_t *)b64_ws, pos,
                       1, 2, 80, 24, &adv_r, &adv_c,
                       reply, sizeof(reply), &rlen);
    free(b64_ws);
    CHECK(changed);
    CHECK(rlen == 0 && reply[0] == '\0'); /* q=1 suppresses OK */
    CHECK(adv_r == 0 && adv_c == 0);      /* C=1 no cursor move */

    img = gfx_find_image(g, 11);
    CHECK(img != NULL && img->width == 2 && img->height == 2);
    CHECK(memcmp(img->rgba, rgba, sizeof(rgba)) == 0);

    CHECK(gfx_placement_count(g) == 2);
    p = gfx_placement_at(g, 1);
    CHECK(p && p->image_id == 11 && p->placement_id == 7);
    CHECK(p->cols == 5 && p->rows == 3 && p->z_index == -2);

    /* Non-'G' APC ignored */
    CHECK(!gfx_handle_apc(g, (const uint8_t *)"Xfoo", 4, 0, 0, 80, 24,
                          NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(rlen == 0);

    /* Right-margin wrap cursor advance returns delta -col and adv_rows == rows */
    const uint8_t rgba1[4] = { 10, 20, 30, 255 };
    b64 = b64_encode(rgba1, sizeof(rgba1), &b64_len);
    changed = send_apc(g, "Ga=T,f=32,s=1,v=1,i=12,c=5,r=2,q=2",
                       (const uint8_t *)b64, b64_len,
                       0, 76, 80, 24, &adv_r, &adv_c,
                       reply, sizeof(reply), &rlen);
    free(b64);
    CHECK(changed);
    CHECK(adv_r == 2 && adv_c == -76);

    gfx_destroy(g);
}

static void test_png_and_zlib(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    /* Real 4x4 in-memory PNG */
    uint8_t src[4u * 4u * 4u];
    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (uint8_t)((i * 7u + 13u) & 0xFFu);
    }
    MemBuf png = make_png_rgba(4, 4, src);
    size_t b64_len = 0;
    char *b64 = b64_encode(png.data, png.len, &b64_len);

    char reply[128];
    size_t rlen = 0;
    bool changed = send_apc(g, "Ga=t,f=100,i=20",
                            (const uint8_t *)b64, b64_len,
                            0, 0, 80, 24, NULL, NULL,
                            reply, sizeof(reply), &rlen);
    free(b64);
    CHECK(changed);
    CHECK(strcmp(reply, "\x1b_Gi=20;OK\x1b\\") == 0);
    CHECK(gfx_placement_count(g) == 0); /* a=t only transmits */

    const TerminalGfxImage *img = gfx_find_image(g, 20);
    CHECK(img != NULL && img->width == 4 && img->height == 4);
    CHECK(memcmp(img->rgba, src, sizeof(src)) == 0);

    /* Zlib-compressed PNG (f=100, o=z) */
    MemBuf zpng = zlib_compress_bytes(png.data, png.len);
    b64 = b64_encode(zpng.data, zpng.len, &b64_len);
    changed = send_apc(g, "Ga=T,f=100,o=z,i=21",
                       (const uint8_t *)b64, b64_len,
                       2, 3, 80, 24, NULL, NULL,
                       reply, sizeof(reply), &rlen);
    free(b64);
    free(zpng.data);
    free(png.data);
    CHECK(changed);
    CHECK(strcmp(reply, "\x1b_Gi=21;OK\x1b\\") == 0);
    img = gfx_find_image(g, 21);
    CHECK(img != NULL && img->width == 4 && img->height == 4);
    CHECK(memcmp(img->rgba, src, sizeof(src)) == 0);

    /* Zlib-compressed raw RGB (f=24, o=z) */
    uint8_t rgb[16u * 32u * 3u];
    for (size_t i = 0; i < sizeof(rgb); i++) {
        rgb[i] = (uint8_t)(i & 0xFFu);
    }
    MemBuf zrgb = zlib_compress_bytes(rgb, sizeof(rgb));
    b64 = b64_encode(zrgb.data, zrgb.len, &b64_len);
    changed = send_apc(g, "Ga=T,f=24,o=z,s=16,v=32,i=22",
                       (const uint8_t *)b64, b64_len,
                       0, 0, 80, 24, NULL, NULL,
                       reply, sizeof(reply), &rlen);
    free(b64);
    free(zrgb.data);
    CHECK(changed);
    img = gfx_find_image(g, 22);
    CHECK(img != NULL && img->width == 16 && img->height == 32);
    CHECK(img->rgba[0] == rgb[0] && img->rgba[1] == rgb[1] &&
          img->rgba[2] == rgb[2] && img->rgba[3] == 255);
    /* Auto aspect-preserving span for 16x32 with 8x16 cell -> 2x2 */
    const TerminalGfxPlacement *p = gfx_placement_at(g, 1);
    CHECK(p && p->image_id == 22 && p->cols == 2 && p->rows == 2);

    gfx_destroy(g);
}

static void test_chunked_and_aspect(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    /* 32x16 RGBA split across 3 non-multiple-of-4 base64 chunks */
    size_t raw_len = 32u * 16u * 4u;
    uint8_t *raw = malloc(raw_len);
    CHECK(raw != NULL);
    for (size_t i = 0; i < raw_len; i++) {
        raw[i] = (uint8_t)((i * 3u) & 0xFFu);
    }
    size_t b64_len = 0;
    char *b64 = b64_encode(raw, raw_len, &b64_len);

    size_t c1 = b64_len / 3u + 1u; /* intentionally odd */
    size_t c2 = b64_len / 3u + 2u;
    size_t c3 = b64_len - c1 - c2;

    char reply[128];
    size_t rlen = 0;
    int adv_r = 0, adv_c = 0;
    CHECK(!send_apc(g, "Ga=T,f=32,s=32,v=16,i=30,c=8,m=1",
                    (const uint8_t *)b64, c1, 0, 0, 80, 24,
                    &adv_r, &adv_c, reply, sizeof(reply), &rlen));
    CHECK(gfx_find_image(g, 30) == NULL);

    CHECK(!send_apc(g, "Gm=1",
                    (const uint8_t *)b64 + c1, c2, 0, 0, 80, 24,
                    &adv_r, &adv_c, reply, sizeof(reply), &rlen));
    CHECK(gfx_find_image(g, 30) == NULL);

    CHECK(send_apc(g, "Gm=0",
                   (const uint8_t *)b64 + c1 + c2, c3, 0, 0, 80, 24,
                   &adv_r, &adv_c, reply, sizeof(reply), &rlen));
    free(b64);

    CHECK(strcmp(reply, "\x1b_Gi=30;OK\x1b\\") == 0);
    const TerminalGfxImage *img = gfx_find_image(g, 30);
    CHECK(img && img->width == 32 && img->height == 16);
    CHECK(memcmp(img->rgba, raw, raw_len) == 0);
    free(raw);

    /* c=8 on 32x16 image with 8x16 cell: rows = ceil(8*8*16 / (32*16)) = 2 */
    const TerminalGfxPlacement *p = gfx_placement_at(g, 0);
    CHECK(p && p->cols == 8 && p->rows == 2);
    CHECK(adv_r == 1 && adv_c == 8);

    gfx_destroy(g);
}

static void test_query_put_delete_prune(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    char reply[128];
    size_t rlen = 0;

    /* a=q normal */
    bool changed = send_apc(g, "Ga=q,i=31,s=1,v=1,t=d,f=24",
                            (const uint8_t *)"AAAA", 4,
                            0, 0, 80, 24, NULL, NULL,
                            reply, sizeof(reply), &rlen);
    CHECK(!changed);
    CHECK(strcmp(reply, "\x1b_Gi=31;OK\x1b\\") == 0);
    CHECK(gfx_find_image(g, 31) == NULL);

    /* a=q suppressed q=1 and q=2 */
    CHECK(!send_apc(g, "Ga=q,i=31,s=1,v=1,t=d,f=24,q=1",
                    (const uint8_t *)"AAAA", 4,
                    0, 0, 80, 24, NULL, NULL,
                    reply, sizeof(reply), &rlen));
    CHECK(rlen == 0);

    CHECK(!send_apc(g, "Ga=q,i=31,s=1,v=1,t=d,f=24,q=2",
                    (const uint8_t *)"!!!", 3,
                    0, 0, 80, 24, NULL, NULL,
                    reply, sizeof(reply), &rlen));
    CHECK(rlen == 0);

    /* Transmit image 40 (no placement) */
    uint8_t px[16 * 16 * 4];
    memset(px, 0xAA, sizeof(px));
    size_t b64_len = 0;
    char *b64 = b64_encode(px, sizeof(px), &b64_len);
    CHECK(send_apc(g, "Ga=t,f=32,s=16,v=16,i=40",
                   (const uint8_t *)b64, b64_len,
                   0, 0, 80, 24, NULL, NULL,
                   reply, sizeof(reply), &rlen));
    free(b64);

    /* Place image 40 at multiple spots using a=p */
    CHECK(send_apc(g, "Ga=p,i=40,p=1,c=2,r=2,z=0", NULL, 0, 0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(send_apc(g, "Ga=p,i=40,p=2,c=2,r=2,z=5", NULL, 0, 4, 10, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(send_apc(g, "Ga=p,i=40,p=3,c=2,r=2,z=-1", NULL, 0, 8, 20, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(send_apc(g, "Ga=p,i=40,p=4,c=2,r=2,z=10", NULL, 0, 12, 30, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(send_apc(g, "Ga=p,i=40,p=5,c=2,r=2,z=20", NULL, 0, 16, 40, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(gfx_placement_count(g) == 5);

    /* d=c: delete at cursor (0, 1) -> hits p=1 */
    CHECK(send_apc(g, "Ga=d,d=c", NULL, 0, 0, 1, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 4);

    /* d=y: delete row y=5 (0-based 4) -> hits p=2 */
    CHECK(send_apc(g, "Ga=d,d=y,y=5", NULL, 0, 0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 3);

    /* d=x: delete col x=21 (0-based 20) -> hits p=3 */
    CHECK(send_apc(g, "Ga=d,d=x,x=21", NULL, 0, 0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 2);

    /* d=z: delete z=10 -> hits p=4 */
    CHECK(send_apc(g, "Ga=d,d=z,z=10", NULL, 0, 0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 1);

    /* d=i keeps image data alive */
    CHECK(send_apc(g, "Ga=d,d=i,i=40", NULL, 0, 0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 0);
    CHECK(gfx_find_image(g, 40) != NULL);

    /* Re-place and test d=I frees image */
    CHECK(send_apc(g, "Ga=p,i=40,p=1,c=2,r=2", NULL, 0, 2, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(send_apc(g, "Ga=p,i=40,p=2,c=2,r=2", NULL, 0, 6, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 2);

    /* Scrollback prune: min_abs_row=4 drops placement at row 2..3, shifts row 6 to row 2 */
    gfx_on_scrollback_prune(g, 4);
    CHECK(gfx_placement_count(g) == 1);
    const TerminalGfxPlacement *rem = gfx_placement_at(g, 0);
    CHECK(rem && rem->placement_id == 2 && rem->abs_row == 2);

    CHECK(send_apc(g, "Ga=d,d=I,i=40", NULL, 0, 0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    CHECK(gfx_placement_count(g) == 0);
    CHECK(gfx_find_image(g, 40) == NULL);

    /* Missing image on a=p returns error */
    CHECK(!send_apc(g, "Ga=p,i=999", NULL, 0, 0, 0, 80, 24, NULL, NULL,
                    reply, sizeof(reply), &rlen));
    CHECK(strstr(reply, "ENOENT") != NULL);

    gfx_destroy(g);
}

static void test_corrupt_inputs_rejected(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    char reply[128];
    size_t rlen = 0;

    /* Invalid base64 chars and bad padding */
    CHECK(!send_apc(g, "Ga=T,f=24,s=1,v=1,i=1", (const uint8_t *)"AA!A", 4,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(rlen > 0 && strstr(reply, "EINVAL") != NULL);

    CHECK(!send_apc(g, "Ga=T,f=24,s=1,v=1,i=1", (const uint8_t *)"A===", 4,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(rlen > 0 && strstr(reply, "EINVAL") != NULL);

    CHECK(!send_apc(g, "Ga=T,f=24,s=1,v=1,i=1", (const uint8_t *)"AAA", 3,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(rlen > 0 && strstr(reply, "EINVAL") != NULL);

    /* Corrupted PNG (valid sig, garbage body) must not abort/crash */
    const uint8_t bad_png[16] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n',
                                  0, 0, 0, 1, 'I', 'H', 'D', 'R' };
    size_t b64_len = 0;
    char *b64 = b64_encode(bad_png, sizeof(bad_png), &b64_len);
    CHECK(!send_apc(g, "Ga=T,f=100,i=2", (const uint8_t *)b64, b64_len,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(rlen > 0 && strstr(reply, "EBADDATA") != NULL);

    /* Truncated real PNG */
    uint8_t px[16] = {0};
    MemBuf good = make_png_rgba(2, 2, px);
    b64 = b64_encode(good.data, good.len / 2u, &b64_len);
    free(good.data);
    CHECK(!send_apc(g, "Ga=T,f=100,i=3", (const uint8_t *)b64, b64_len,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(rlen > 0 && strstr(reply, "EBADDATA") != NULL);

    /* Corrupted zlib stream */
    const uint8_t bad_z[8] = { 0x78, 0x9c, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00 };
    b64 = b64_encode(bad_z, sizeof(bad_z), &b64_len);
    CHECK(!send_apc(g, "Ga=T,f=24,o=z,s=2,v=2,i=4", (const uint8_t *)b64, b64_len,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(rlen > 0 && strstr(reply, "EBADDATA") != NULL);

    /* Zlib bomb: claims 2x2 (16 bytes), inflates to 4096 bytes */
    uint8_t big[4096];
    memset(big, 0x41, sizeof(big));
    MemBuf zbig = zlib_compress_bytes(big, sizeof(big));
    b64 = b64_encode(zbig.data, zbig.len, &b64_len);
    free(zbig.data);
    CHECK(!send_apc(g, "Ga=T,f=32,o=z,s=2,v=2,i=5", (const uint8_t *)b64, b64_len,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(rlen > 0 && strstr(reply, "EBADDATA") != NULL);

    /* Oversized dimensions (> 4096) and integer overflow dimensions */
    CHECK(!send_apc(g, "Ga=T,f=32,s=4097,v=1,i=6", (const uint8_t *)"AAAA", 4,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(strstr(reply, "EINVAL") != NULL);

    CHECK(!send_apc(g, "Ga=T,f=32,s=4294967295,v=4294967295,i=7", (const uint8_t *)"AAAA", 4,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(strstr(reply, "EINVAL") != NULL);

    /* Unknown transmission medium (t=X) rejected */
    CHECK(!send_apc(g, "Ga=T,t=X,f=100,i=8", (const uint8_t *)"L2V0Yy9wYXNzd2Q=", 16,
                    0, 0, 80, 24, NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(strstr(reply, "ENOTSUP") != NULL);

    CHECK(gfx_placement_count(g) == 0);
    gfx_destroy(g);
}

static void write_all_file(const char *path, const uint8_t *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        CHECK(n > 0);
        off += (size_t)n;
    }
    CHECK(close(fd) == 0);
}

static void test_file_and_temp_mediums(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    pid_t pid = getpid();
    char path_rgb[256];
    char path_png[256];
    char path_slice[256];
    char path_tmp_del[256];
    char path_tmp_keep[256];
    char path_dir[256];
    char path_fifo[256];
    char path_sym[256];
    char path_big[256];
    char path_custom_dir[256];
    char path_custom_tmp[512];
    char path_dotdot[256];

    snprintf(path_rgb, sizeof(path_rgb), "/tmp/term_gfx_test_rgb_%ld.bin", (long)pid);
    snprintf(path_png, sizeof(path_png), "/tmp/term_gfx_test_png_%ld.png", (long)pid);
    snprintf(path_slice, sizeof(path_slice), "/tmp/term_gfx_test_slice_%ld.bin", (long)pid);
    snprintf(path_tmp_del, sizeof(path_tmp_del), "/tmp/tty-graphics-protocol-test-%ld.bin", (long)pid);
    snprintf(path_tmp_keep, sizeof(path_tmp_keep), "/tmp/term_gfx_keep_%ld.bin", (long)pid);
    snprintf(path_dir, sizeof(path_dir), "/tmp/term_gfx_dir_%ld", (long)pid);
    snprintf(path_fifo, sizeof(path_fifo), "/tmp/term_gfx_fifo_%ld", (long)pid);
    snprintf(path_sym, sizeof(path_sym), "/tmp/term_gfx_sym_%ld", (long)pid);
    snprintf(path_big, sizeof(path_big), "/tmp/term_gfx_big_%ld.bin", (long)pid);
    snprintf(path_custom_dir, sizeof(path_custom_dir), "/tmp/term_gfx_custom_%ld", (long)pid);
    snprintf(path_custom_tmp, sizeof(path_custom_tmp), "%s/tty-graphics-protocol-env-%ld.bin",
             path_custom_dir, (long)pid);
    snprintf(path_dotdot, sizeof(path_dotdot), "/tmp/../tmp/tty-graphics-protocol-dd-%ld.bin", (long)pid);

    /* Ensure clean starting state */
    unlink(path_rgb); unlink(path_png); unlink(path_slice);
    unlink(path_tmp_del); unlink(path_tmp_keep); unlink(path_fifo);
    unlink(path_sym); unlink(path_big); unlink(path_custom_tmp);
    rmdir(path_custom_dir); rmdir(path_dir);

    /* 1. t=f with raw RGB 2x1 */
    const uint8_t rgb[6] = { 10, 20, 30, 40, 50, 60 };
    write_all_file(path_rgb, rgb, sizeof(rgb));
    size_t b64_len = 0;
    char *b64 = b64_encode((const uint8_t *)path_rgb, strlen(path_rgb), &b64_len);
    char reply[128];
    size_t rlen = 0;
    CHECK(send_apc(g, "Ga=T,t=f,f=24,s=2,v=1,i=100",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strcmp(reply, "\x1b_Gi=100;OK\x1b\\") == 0);
    const TerminalGfxImage *img = gfx_find_image(g, 100);
    CHECK(img && img->width == 2 && img->height == 1);
    CHECK(img->rgba[0] == 10 && img->rgba[1] == 20 && img->rgba[2] == 30 && img->rgba[3] == 255);
    CHECK(img->rgba[4] == 40 && img->rgba[5] == 50 && img->rgba[6] == 60 && img->rgba[7] == 255);
    /* t=f must NOT unlink the source file */
    struct stat st;
    CHECK(stat(path_rgb, &st) == 0);

    /* 2. t=f with PNG */
    uint8_t png_px[2u * 2u * 4u];
    for (size_t i = 0; i < sizeof(png_px); i++) png_px[i] = (uint8_t)(i * 11u);
    MemBuf png = make_png_rgba(2, 2, png_px);
    write_all_file(path_png, png.data, png.len);
    free(png.data);
    b64 = b64_encode((const uint8_t *)path_png, strlen(path_png), &b64_len);
    CHECK(send_apc(g, "Ga=t,t=f,f=100,i=101",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strcmp(reply, "\x1b_Gi=101;OK\x1b\\") == 0);
    img = gfx_find_image(g, 101);
    CHECK(img && img->width == 2 && img->height == 2);
    CHECK(memcmp(img->rgba, png_px, sizeof(png_px)) == 0);
    CHECK(stat(path_png, &st) == 0);

    /* 3. t=f with S/O slice offset */
    const uint8_t padded[16] = {
        0xAA, 0xBB, 0xCC,
        101, 102, 103, 104, 105, 106, 107, 108, /* 8 bytes at offset 3 */
        0xDD, 0xEE, 0xFF, 0x00, 0x11
    };
    write_all_file(path_slice, padded, sizeof(padded));
    b64 = b64_encode((const uint8_t *)path_slice, strlen(path_slice), &b64_len);
    CHECK(send_apc(g, "Ga=t,t=f,f=32,s=2,v=1,O=3,S=8,i=102",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(strcmp(reply, "\x1b_Gi=102;OK\x1b\\") == 0);
    img = gfx_find_image(g, 102);
    CHECK(img && memcmp(img->rgba, padded + 3, 8) == 0);

    /* Out-of-bounds offset and size must fail */
    CHECK(!send_apc(g, "Ga=t,t=f,f=32,s=2,v=1,O=99,S=8,i=103",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(strstr(reply, "EINVAL") != NULL);
    CHECK(!send_apc(g, "Ga=t,t=f,f=32,s=2,v=1,O=12,S=8,i=103",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    CHECK(strstr(reply, "EINVAL") != NULL);
    free(b64);

    /* 4. t=t with tty-graphics-protocol in /tmp/ MUST be unlinked */
    const uint8_t rgba1[4] = { 1, 2, 3, 4 };
    write_all_file(path_tmp_del, rgba1, sizeof(rgba1));
    b64 = b64_encode((const uint8_t *)path_tmp_del, strlen(path_tmp_del), &b64_len);
    CHECK(send_apc(g, "Ga=t,t=t,f=32,s=1,v=1,i=104",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(stat(path_tmp_del, &st) != 0 && errno == ENOENT);

    /* 5. t=t WITHOUT tty-graphics-protocol MUST NOT be unlinked */
    write_all_file(path_tmp_keep, rgba1, sizeof(rgba1));
    b64 = b64_encode((const uint8_t *)path_tmp_keep, strlen(path_tmp_keep), &b64_len);
    CHECK(send_apc(g, "Ga=t,t=t,f=32,s=1,v=1,i=105",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(stat(path_tmp_keep, &st) == 0);

    /* 6. t=t under $TMPDIR with tty-graphics-protocol IS unlinked */
    CHECK(mkdir(path_custom_dir, 0700) == 0);
    write_all_file(path_custom_tmp, rgba1, sizeof(rgba1));
    const char *old_tmpdir = getenv("TMPDIR");
    char *saved_tmpdir = old_tmpdir ? strdup(old_tmpdir) : NULL;
    CHECK(setenv("TMPDIR", path_custom_dir, 1) == 0);
    b64 = b64_encode((const uint8_t *)path_custom_tmp, strlen(path_custom_tmp), &b64_len);
    CHECK(send_apc(g, "Ga=t,t=t,f=32,s=1,v=1,i=106",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    if (saved_tmpdir) {
        setenv("TMPDIR", saved_tmpdir, 1);
        free(saved_tmpdir);
    } else {
        unsetenv("TMPDIR");
    }
    CHECK(stat(path_custom_tmp, &st) != 0 && errno == ENOENT);

    /* 7. t=t with /../ traversal MUST NOT unlink */
    char path_dd_real[256];
    snprintf(path_dd_real, sizeof(path_dd_real), "/tmp/tty-graphics-protocol-dd-%ld.bin", (long)pid);
    write_all_file(path_dd_real, rgba1, sizeof(rgba1));
    b64 = b64_encode((const uint8_t *)path_dotdot, strlen(path_dotdot), &b64_len);
    CHECK(send_apc(g, "Ga=t,t=t,f=32,s=1,v=1,i=107",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(stat(path_dd_real, &st) == 0);
    unlink(path_dd_real);

    /* 8. Security rejections: directory, FIFO (must not block), symlink, >16MiB, NUL */
    CHECK(mkdir(path_dir, 0700) == 0);
    b64 = b64_encode((const uint8_t *)path_dir, strlen(path_dir), &b64_len);
    CHECK(!send_apc(g, "Ga=t,t=f,f=32,s=1,v=1,i=110",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strstr(reply, "EINVAL") != NULL);

    CHECK(mkfifo(path_fifo, 0600) == 0);
    b64 = b64_encode((const uint8_t *)path_fifo, strlen(path_fifo), &b64_len);
    CHECK(!send_apc(g, "Ga=t,t=f,f=32,s=1,v=1,i=111",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strstr(reply, "EINVAL") != NULL);

    CHECK(symlink(path_rgb, path_sym) == 0);
    b64 = b64_encode((const uint8_t *)path_sym, strlen(path_sym), &b64_len);
    CHECK(!send_apc(g, "Ga=t,t=f,f=24,s=2,v=1,i=112",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strstr(reply, "ENOENT") != NULL);

    int big_fd = open(path_big, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(big_fd >= 0);
    CHECK(ftruncate(big_fd, (off_t)(TERM_GFX_MAX_PAYLOAD + 1u)) == 0);
    CHECK(close(big_fd) == 0);
    b64 = b64_encode((const uint8_t *)path_big, strlen(path_big), &b64_len);
    CHECK(!send_apc(g, "Ga=t,t=f,f=100,i=113",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strstr(reply, "ENOMEM") != NULL);

    /* Embedded NUL byte in decoded path */
    const uint8_t nul_path[12] = { '/', 't', 'm', 'p', '/', 'a', '\0', 'b', 'c', 'd', 'e', 'f' };
    b64 = b64_encode(nul_path, sizeof(nul_path), &b64_len);
    CHECK(!send_apc(g, "Ga=t,t=f,f=32,s=1,v=1,i=114",
                    (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                    NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strstr(reply, "EINVAL") != NULL);

    /* Cleanup temp artifacts */
    unlink(path_rgb); unlink(path_png); unlink(path_slice);
    unlink(path_tmp_keep); unlink(path_fifo); unlink(path_sym);
    unlink(path_big); rmdir(path_custom_dir); rmdir(path_dir);

    gfx_destroy(g);
}

static void test_shm_medium(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    char shm_name[64];
    snprintf(shm_name, sizeof(shm_name), "/term_gfx_shm_%ld", (long)getpid());
    shm_unlink(shm_name);

    /* Write a 2x2 RGBA payload into POSIX shm with 4-byte prefix to test O=4,S=16 */
    uint8_t buf[20];
    memset(buf, 0xEE, 4);
    for (int i = 0; i < 16; i++) buf[4 + i] = (uint8_t)(i + 1);

    int fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
    CHECK(fd >= 0);
    CHECK(write(fd, buf, sizeof(buf)) == (ssize_t)sizeof(buf));
    CHECK(close(fd) == 0);

    size_t b64_len = 0;
    char *b64 = b64_encode((const uint8_t *)shm_name, strlen(shm_name), &b64_len);
    char reply[128];
    size_t rlen = 0;
    CHECK(send_apc(g, "Ga=T,t=s,f=32,s=2,v=2,O=4,S=16,i=200",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(strcmp(reply, "\x1b_Gi=200;OK\x1b\\") == 0);

    const TerminalGfxImage *img = gfx_find_image(g, 200);
    CHECK(img && img->width == 2 && img->height == 2);
    CHECK(memcmp(img->rgba, buf + 4, 16) == 0);

    /* Verify shm object was unlinked after read */
    CHECK(shm_open(shm_name, O_RDONLY, 0) < 0 && errno == ENOENT);

    /* Reject invalid shm names */
    const char *bad_names[] = { "no_leading_slash", "/a/b", "/.", "/..", "/" };
    for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        b64 = b64_encode((const uint8_t *)bad_names[i], strlen(bad_names[i]), &b64_len);
        CHECK(!send_apc(g, "Ga=t,t=s,f=32,s=1,v=1,i=201",
                        (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                        NULL, NULL, reply, sizeof(reply), &rlen));
        free(b64);
        CHECK(strstr(reply, "EINVAL") != NULL);
    }

    gfx_destroy(g);
}

static void test_source_rect_and_stats(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);
    CHECK(gfx_image_count(g) == 0);
    CHECK(gfx_memory_bytes(g) == 0);

    /* Upload 100x80 RGBA image -> 32000 bytes */
    size_t raw_len = 100u * 80u * 4u;
    uint8_t *raw = calloc(1, raw_len);
    CHECK(raw != NULL);
    MemBuf z = zlib_compress_bytes(raw, raw_len);
    free(raw);
    size_t b64_len = 0;
    char *b64 = b64_encode(z.data, z.len, &b64_len);
    free(z.data);

    char reply[128];
    size_t rlen = 0;
    CHECK(send_apc(g, "Ga=T,f=32,o=z,s=100,v=80,i=300,p=1,x=10,y=20,w=40,h=32",
                   (const uint8_t *)b64, b64_len, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    free(b64);
    CHECK(gfx_image_count(g) == 1);
    CHECK(gfx_memory_bytes(g) == raw_len);

    const TerminalGfxPlacement *p = gfx_placement_at(g, 0);
    CHECK(p && p->src_x == 10 && p->src_y == 20 && p->src_w == 40 && p->src_h == 32);
    /* Auto cell span uses cropped 40x32 -> ceil(40/8)=5, ceil(32/16)=2 */
    CHECK(p->cols == 5 && p->rows == 2);

    /* a=p with full image (no x/y/w/h) keeps src_* == 0 */
    CHECK(send_apc(g, "Ga=p,i=300,p=2", NULL, 0, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    p = gfx_placement_at(g, 1);
    CHECK(p && p->src_x == 0 && p->src_y == 0 && p->src_w == 0 && p->src_h == 0);

    /* a=p with out-of-bounds x/y/w/h gets clamped safely */
    CHECK(send_apc(g, "Ga=p,i=300,p=3,x=150,y=200,w=999,h=999", NULL, 0, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    p = gfx_placement_at(g, 2);
    CHECK(p && p->src_x == 99 && p->src_y == 79 && p->src_w == 1 && p->src_h == 1);

    /* Partial x/y without w/h clamps w/h to remaining image */
    CHECK(send_apc(g, "Ga=p,i=300,p=4,x=25,y=30", NULL, 0, 0, 0, 80, 24,
                   NULL, NULL, reply, sizeof(reply), &rlen));
    p = gfx_placement_at(g, 3);
    CHECK(p && p->src_x == 25 && p->src_y == 30 && p->src_w == 75 && p->src_h == 50);

    /* Stats reflect delete/reset */
    gfx_delete_all(g);
    CHECK(gfx_placement_count(g) == 0);
    CHECK(gfx_image_count(g) == 1);
    CHECK(gfx_memory_bytes(g) == raw_len);

    gfx_reset(g);
    CHECK(gfx_image_count(g) == 0);
    CHECK(gfx_memory_bytes(g) == 0);

    gfx_destroy(g);
}

static void test_lru_64mib_eviction(void)
{
    TerminalGraphics *g = gfx_create();
    CHECK(g != NULL);

    /* Each 1024x1024 RGBA image is exactly 4 MiB.
     * Compress zeros with zlib so APC payloads are tiny (~4 KiB) even under ASan. */
    size_t raw_bytes = 1024u * 1024u * 4u;
    uint8_t *zeros = calloc(1, raw_bytes);
    CHECK(zeros != NULL);
    MemBuf z = zlib_compress_bytes(zeros, raw_bytes);
    free(zeros);

    size_t b64_len = 0;
    char *b64 = b64_encode(z.data, z.len, &b64_len);
    free(z.data);

    /* Upload 16 images (64 MiB exact -> all fit) */
    for (uint32_t i = 1; i <= 16; i++) {
        char hdr[64];
        snprintf(hdr, sizeof(hdr), "Ga=T,f=32,o=z,s=1024,v=1024,i=%u,q=2", i);
        CHECK(send_apc(g, hdr, (const uint8_t *)b64, b64_len,
                       0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    }
    CHECK(gfx_find_image(g, 1) != NULL);
    CHECK(gfx_find_image(g, 16) != NULL);
    CHECK(gfx_placement_count(g) == 16);
    CHECK(gfx_image_count(g) == 16);
    CHECK(gfx_memory_bytes(g) == TERM_GFX_MAX_MEMORY);

    /* Touch image 1 via a=p so image 2 becomes the oldest LRU victim */
    CHECK(send_apc(g, "Ga=p,i=1,p=99,q=2", NULL, 0, 1, 0, 80, 24, NULL, NULL, NULL, 0, NULL));

    /* Upload image 17 (4 MiB) -> must evict image 2 (and its placement!), keeping image 1 */
    CHECK(send_apc(g, "Ga=T,f=32,o=z,s=1024,v=1024,i=17,q=2",
                   (const uint8_t *)b64, b64_len,
                   0, 0, 80, 24, NULL, NULL, NULL, 0, NULL));
    free(b64);

    CHECK(gfx_find_image(g, 2) == NULL);
    CHECK(gfx_find_image(g, 1) != NULL);
    CHECK(gfx_find_image(g, 17) != NULL);
    CHECK(gfx_image_count(g) == 16);
    CHECK(gfx_memory_bytes(g) == TERM_GFX_MAX_MEMORY);

    /* Verify no placement still references evicted image 2 */
    for (size_t i = 0; i < gfx_placement_count(g); i++) {
        const TerminalGfxPlacement *p = gfx_placement_at(g, i);
        CHECK(p && p->image_id != 2);
    }

    gfx_delete_all(g);
    CHECK(gfx_placement_count(g) == 0);
    CHECK(gfx_find_image(g, 17) != NULL);

    gfx_reset(g);
    CHECK(gfx_find_image(g, 17) == NULL);

    gfx_destroy(g);
}

int main(void)
{
    test_rgb_and_rgba();
    test_png_and_zlib();
    test_chunked_and_aspect();
    test_query_put_delete_prune();
    test_corrupt_inputs_rejected();
    test_file_and_temp_mediums();
    test_shm_medium();
    test_source_rect_and_stats();
    test_lru_64mib_eviction();
    printf("test_graphics: all tests passed\n");
    return 0;
}
