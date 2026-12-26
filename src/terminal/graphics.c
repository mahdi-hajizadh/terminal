#include "terminal/graphics.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <png.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define GFX_DEFAULT_CELL_W 8u
#define GFX_DEFAULT_CELL_H 16u
#define GFX_MAX_CELL_SPAN  4096
#define GFX_MAX_PATH_LEN   4096u
#define GFX_MAX_SHM_NAME   255u

typedef struct {
    char     action;     /* 't', 'T', 'p', 'd', 'q' */
    bool     has_action;
    char     medium;     /* 'd' direct, 'f' file, 't' temp file, 's' shm */
    char     compress;   /* 0 or 'z' */
    char     del_mode;   /* 'a','A','i','I','c','C','y','Y','x','X','z','Z' */
    uint32_t format;     /* 24 (RGB), 32 (RGBA), 100 (PNG) */
    uint32_t width;      /* s */
    uint32_t height;     /* v */
    uint32_t image_id;   /* i */
    uint32_t place_id;   /* p */
    uint32_t cols;       /* c */
    uint32_t rows;       /* r */
    uint32_t x;          /* x (1-based for delete; 0-based pixel src_x for T/p) */
    uint32_t y;          /* y (1-based for delete; 0-based pixel src_y for T/p) */
    uint32_t src_w;      /* w (source rect width in pixels for T/p) */
    uint32_t src_h;      /* h (source rect height in pixels for T/p) */
    uint64_t data_size;  /* S (bytes to read from file/shm) */
    uint64_t data_offset;/* O (byte offset in file/shm) */
    int32_t  z_index;    /* z */
    uint32_t more;       /* m (0 or 1) */
    uint32_t quiet;      /* q (0, 1, 2) */
    uint32_t no_move;    /* C (0 or 1) */
} GfxOptions;

typedef struct {
    TerminalGfxImage pub;
    uint8_t         *pixels;
    size_t           byte_size;
    uint64_t         last_used;
} GfxImageEntry;

struct TerminalGraphics {
    GfxImageEntry        *images;
    size_t                image_count;
    size_t                image_cap;
    size_t                total_memory;

    TerminalGfxPlacement *placements;
    size_t                placement_count;
    size_t                placement_cap;

    uint64_t              generation;
    uint64_t              access_clock;
    uint32_t              next_auto_id;

    bool                  pending_active;
    GfxOptions            pending_opts;
    uint8_t              *pending_b64;
    size_t                pending_len;
    size_t                pending_cap;
};

/* ---------- helpers ---------- */

static void gfx_options_init(GfxOptions *opt)
{
    memset(opt, 0, sizeof(*opt));
    opt->action   = 'T';
    opt->medium   = 'd';
    opt->del_mode = 'a';
    opt->format   = 32u;
}

static void gfx_write_reply(char *buf, size_t cap, size_t *out_len,
                            uint32_t id, uint32_t pid,
                            uint32_t quiet, bool is_error,
                            const char *msg)
{
    if (out_len) {
        *out_len = 0;
    }
    if (buf && cap > 0) {
        buf[0] = '\0';
    }
    if (quiet == 2u || (!is_error && quiet == 1u)) {
        return;
    }
    if (!buf || cap == 0) {
        return;
    }

    int n;
    if (pid != 0u) {
        n = snprintf(buf, cap, "\x1b_Gi=%u,p=%u;%s\x1b\\", id, pid, msg);
    } else if (id != 0u) {
        n = snprintf(buf, cap, "\x1b_Gi=%u;%s\x1b\\", id, msg);
    } else {
        n = snprintf(buf, cap, "\x1b_G;%s\x1b\\", msg);
    }
    if (n < 0) {
        buf[0] = '\0';
        return;
    }
    if ((size_t)n >= cap) {
        /* Avoid writing a truncated escape sequence. */
        buf[0] = '\0';
        return;
    }
    if (out_len) {
        *out_len = (size_t)n;
    }
}

static bool parse_u32(const uint8_t *s, size_t len, uint32_t *out)
{
    if (len == 0) {
        return false;
    }
    uint64_t val = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t ch = s[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        val = val * 10u + (uint64_t)(ch - '0');
        if (val > UINT32_MAX) {
            return false;
        }
    }
    *out = (uint32_t)val;
    return true;
}

static bool parse_u64(const uint8_t *s, size_t len, uint64_t *out)
{
    if (len == 0) {
        return false;
    }
    uint64_t val = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t ch = s[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(ch - '0');
        if (val > (UINT64_MAX - d) / 10u) {
            return false;
        }
        val = val * 10u + d;
    }
    *out = val;
    return true;
}

static bool parse_i32(const uint8_t *s, size_t len, int32_t *out)
{
    if (len == 0) {
        return false;
    }
    size_t i = 0;
    bool neg = false;
    if (s[0] == '-') {
        neg = true;
        i = 1;
    } else if (s[0] == '+') {
        i = 1;
    }
    if (i >= len) {
        return false;
    }
    uint64_t limit = neg ? ((uint64_t)INT32_MAX + 1u) : (uint64_t)INT32_MAX;
    uint64_t val = 0;
    for (; i < len; i++) {
        uint8_t ch = s[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        val = val * 10u + (uint64_t)(ch - '0');
        if (val > limit) {
            return false;
        }
    }
    if (neg) {
        if (val == (uint64_t)INT32_MAX + 1u) {
            *out = INT32_MIN;
        } else {
            *out = -(int32_t)val;
        }
    } else {
        *out = (int32_t)val;
    }
    return true;
}

static bool gfx_parse_controls(const uint8_t *ctrl, size_t len,
                               GfxOptions *opt, const char **err_msg)
{
    size_t i = 0;
    while (i < len) {
        size_t comma = i;
        while (comma < len && ctrl[comma] != ',') {
            comma++;
        }
        size_t seg_len = comma - i;
        if (seg_len > 0) {
            const uint8_t *seg = ctrl + i;
            if (seg_len < 3 || seg[1] != '=') {
                *err_msg = "EINVAL:malformed control key";
                return false;
            }
            char key = (char)seg[0];
            const uint8_t *val = seg + 2;
            size_t vlen = seg_len - 2;

            switch (key) {
            case 'a':
                if (vlen != 1) {
                    *err_msg = "EINVAL:invalid action";
                    return false;
                }
                opt->action = (char)val[0];
                opt->has_action = true;
                break;
            case 't':
                if (vlen != 1) {
                    *err_msg = "EINVAL:invalid transmission medium";
                    return false;
                }
                opt->medium = (char)val[0];
                break;
            case 'o':
                if (vlen != 1) {
                    *err_msg = "EINVAL:invalid compression";
                    return false;
                }
                opt->compress = (char)val[0];
                break;
            case 'd':
                if (vlen != 1) {
                    *err_msg = "EINVAL:invalid delete selector";
                    return false;
                }
                opt->del_mode = (char)val[0];
                break;
            case 'f':
                if (!parse_u32(val, vlen, &opt->format)) {
                    *err_msg = "EINVAL:invalid format";
                    return false;
                }
                break;
            case 's':
                if (!parse_u32(val, vlen, &opt->width)) {
                    *err_msg = "EINVAL:invalid width";
                    return false;
                }
                break;
            case 'v':
                if (!parse_u32(val, vlen, &opt->height)) {
                    *err_msg = "EINVAL:invalid height";
                    return false;
                }
                break;
            case 'i':
                if (!parse_u32(val, vlen, &opt->image_id)) {
                    *err_msg = "EINVAL:invalid image id";
                    return false;
                }
                break;
            case 'p':
                if (!parse_u32(val, vlen, &opt->place_id)) {
                    *err_msg = "EINVAL:invalid placement id";
                    return false;
                }
                break;
            case 'c':
                if (!parse_u32(val, vlen, &opt->cols)) {
                    *err_msg = "EINVAL:invalid columns";
                    return false;
                }
                break;
            case 'r':
                if (!parse_u32(val, vlen, &opt->rows)) {
                    *err_msg = "EINVAL:invalid rows";
                    return false;
                }
                break;
            case 'x':
                if (!parse_u32(val, vlen, &opt->x)) {
                    *err_msg = "EINVAL:invalid x";
                    return false;
                }
                break;
            case 'y':
                if (!parse_u32(val, vlen, &opt->y)) {
                    *err_msg = "EINVAL:invalid y";
                    return false;
                }
                break;
            case 'w':
                if (!parse_u32(val, vlen, &opt->src_w)) {
                    *err_msg = "EINVAL:invalid w";
                    return false;
                }
                break;
            case 'h':
                if (!parse_u32(val, vlen, &opt->src_h)) {
                    *err_msg = "EINVAL:invalid h";
                    return false;
                }
                break;
            case 'S':
                if (!parse_u64(val, vlen, &opt->data_size)) {
                    *err_msg = "EINVAL:invalid size";
                    return false;
                }
                break;
            case 'O':
                if (!parse_u64(val, vlen, &opt->data_offset)) {
                    *err_msg = "EINVAL:invalid offset";
                    return false;
                }
                break;
            case 'z':
                if (!parse_i32(val, vlen, &opt->z_index)) {
                    *err_msg = "EINVAL:invalid z-index";
                    return false;
                }
                break;
            case 'm':
                if (!parse_u32(val, vlen, &opt->more) || opt->more > 1u) {
                    *err_msg = "EINVAL:invalid more flag";
                    return false;
                }
                break;
            case 'q':
                if (!parse_u32(val, vlen, &opt->quiet) || opt->quiet > 2u) {
                    *err_msg = "EINVAL:invalid quiet flag";
                    return false;
                }
                break;
            case 'C':
                if (!parse_u32(val, vlen, &opt->no_move) || opt->no_move > 1u) {
                    *err_msg = "EINVAL:invalid cursor policy";
                    return false;
                }
                break;
            default:
                /* Ignore unknown keys for forward compatibility. */
                break;
            }
        }
        i = (comma < len) ? comma + 1 : len;
    }
    return true;
}

/* ---------- base64 decoder ---------- */

static int b64_val(uint8_t ch)
{
    if (ch >= 'A' && ch <= 'Z') return (int)(ch - 'A');
    if (ch >= 'a' && ch <= 'z') return (int)(ch - 'a') + 26;
    if (ch >= '0' && ch <= '9') return (int)(ch - '0') + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static bool gfx_b64_decode(const uint8_t *src, size_t src_len,
                           size_t max_out,
                           uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;

    if (src_len == 0) {
        return true;
    }

    size_t est = (src_len / 4u + 1u) * 3u;
    if (est > max_out) {
        est = max_out;
    }
    if (est == 0) {
        est = 1;
    }

    uint8_t *dst = malloc(est);
    if (!dst) {
        return false;
    }
    size_t cap = est;
    size_t len = 0;

    uint8_t quad[4];
    int qlen = 0;
    int pad_count = 0;
    bool finished = false;

    for (size_t i = 0; i < src_len; i++) {
        uint8_t ch = src[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        if (finished) {
            free(dst);
            return false;
        }
        if (ch == '=') {
            if (qlen < 2) {
                free(dst);
                return false;
            }
            quad[qlen++] = '=';
            pad_count++;
            if (qlen == 4) {
                size_t emit = (pad_count == 2) ? 1u : 2u;
                if (len + emit > max_out) {
                    free(dst);
                    return false;
                }
                if (len + emit > cap) {
                    size_t ncap = cap * 2u;
                    if (ncap > max_out) ncap = max_out;
                    if (ncap < len + emit) ncap = len + emit;
                    uint8_t *tmp = realloc(dst, ncap);
                    if (!tmp) {
                        free(dst);
                        return false;
                    }
                    dst = tmp;
                    cap = ncap;
                }
                int v0 = b64_val(quad[0]);
                int v1 = b64_val(quad[1]);
                if (v0 < 0 || v1 < 0) {
                    free(dst);
                    return false;
                }
                dst[len++] = (uint8_t)((v0 << 2) | (v1 >> 4));
                if (pad_count == 1) {
                    int v2 = b64_val(quad[2]);
                    if (v2 < 0) {
                        free(dst);
                        return false;
                    }
                    dst[len++] = (uint8_t)(((v1 & 0x0F) << 4) | (v2 >> 2));
                }
                qlen = 0;
                finished = true;
            }
            continue;
        }
        if (pad_count > 0 || b64_val(ch) < 0) {
            free(dst);
            return false;
        }
        quad[qlen++] = ch;
        if (qlen == 4) {
            if (len + 3u > max_out) {
                free(dst);
                return false;
            }
            if (len + 3u > cap) {
                size_t ncap = cap * 2u;
                if (ncap > max_out) ncap = max_out;
                if (ncap < len + 3u) ncap = len + 3u;
                uint8_t *tmp = realloc(dst, ncap);
                if (!tmp) {
                    free(dst);
                    return false;
                }
                dst = tmp;
                cap = ncap;
            }
            int v0 = b64_val(quad[0]);
            int v1 = b64_val(quad[1]);
            int v2 = b64_val(quad[2]);
            int v3 = b64_val(quad[3]);
            dst[len++] = (uint8_t)((v0 << 2) | (v1 >> 4));
            dst[len++] = (uint8_t)(((v1 & 0x0F) << 4) | (v2 >> 2));
            dst[len++] = (uint8_t)(((v2 & 0x03) << 6) | v3);
            qlen = 0;
        }
    }

    if (qlen != 0) {
        free(dst);
        return false;
    }

    *out_buf = dst;
    *out_len = len;
    return true;
}

/* ---------- zlib inflate with strict output cap ---------- */

static bool gfx_zlib_inflate(const uint8_t *src, size_t src_len,
                             size_t max_out,
                             uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;

    if (src_len == 0 || max_out == 0) {
        return false;
    }

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    if (inflateInit(&strm) != Z_OK) {
        return false;
    }

    size_t cap = src_len < 4096u ? 4096u : (src_len > max_out / 4u ? max_out : src_len * 4u);
    if (cap > max_out) {
        cap = max_out;
    }
    if (cap == 0) {
        cap = 1;
    }

    uint8_t *dst = malloc(cap);
    if (!dst) {
        inflateEnd(&strm);
        return false;
    }

    size_t in_pos = 0;
    size_t out_pos = 0;
    int ret = Z_OK;

    for (;;) {
        if (strm.avail_in == 0 && in_pos < src_len) {
            size_t chunk = src_len - in_pos;
            if (chunk > (size_t)UINT_MAX) {
                chunk = (size_t)UINT_MAX;
            }
            /* zlib API takes non-const next_in; cast is required. */
            strm.next_in = (Bytef *)(uintptr_t)(src + in_pos);
            strm.avail_in = (uInt)chunk;
            in_pos += chunk;
        }

        if (out_pos == cap) {
            if (cap >= max_out) {
                /* Probe whether the stream already ended or exceeds cap. */
                uint8_t probe;
                strm.next_out = &probe;
                strm.avail_out = 1;
                ret = inflate(&strm, Z_NO_FLUSH);
                if (ret == Z_STREAM_END && strm.avail_out == 1) {
                    break;
                }
                free(dst);
                inflateEnd(&strm);
                return false;
            }
            size_t ncap = (cap > max_out / 2u) ? max_out : (cap * 2u);
            uint8_t *tmp = realloc(dst, ncap);
            if (!tmp) {
                free(dst);
                inflateEnd(&strm);
                return false;
            }
            dst = tmp;
            cap = ncap;
        }

        size_t avail = cap - out_pos;
        if (avail > (size_t)UINT_MAX) {
            avail = (size_t)UINT_MAX;
        }
        strm.next_out = dst + out_pos;
        strm.avail_out = (uInt)avail;

        ret = inflate(&strm, Z_NO_FLUSH);
        out_pos += avail - strm.avail_out;

        if (ret == Z_STREAM_END) {
            break;
        }
        if (ret != Z_OK) {
            free(dst);
            inflateEnd(&strm);
            return false;
        }
        if (strm.avail_in == 0 && in_pos == src_len && strm.avail_out > 0) {
            /* Truncated zlib stream. */
            free(dst);
            inflateEnd(&strm);
            return false;
        }
    }

    inflateEnd(&strm);
    *out_buf = dst;
    *out_len = out_pos;
    return true;
}

/* ---------- safe libpng memory decoder ---------- */

typedef struct {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
} GfxPngReader;

static void gfx_png_error(png_structp png_ptr, png_const_charp msg)
{
    (void)msg;
    png_longjmp(png_ptr, 1);
}

static void gfx_png_warn(png_structp png_ptr, png_const_charp msg)
{
    (void)png_ptr;
    (void)msg;
}

static void gfx_png_read(png_structp png_ptr, png_bytep out, size_t length)
{
    GfxPngReader *r = (GfxPngReader *)png_get_io_ptr(png_ptr);
    if (!r || length > r->len - r->pos) {
        png_error(png_ptr, "truncated PNG stream");
        return;
    }
    memcpy(out, r->data + r->pos, length);
    r->pos += length;
}

static bool gfx_decode_png(const uint8_t *data, size_t len,
                           uint8_t **out_rgba,
                           uint32_t *out_w, uint32_t *out_h,
                           const char **err_msg)
{
    *out_rgba = NULL;
    *out_w = 0;
    *out_h = 0;

    if (len < 8 || png_sig_cmp(data, 0, 8) != 0) {
        *err_msg = "EBADDATA:invalid PNG signature";
        return false;
    }

    png_structp png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING,
                                                 NULL, gfx_png_error, gfx_png_warn);
    if (!png_ptr) {
        *err_msg = "ENOMEM:png_create_read_struct failed";
        return false;
    }

    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        png_destroy_read_struct(&png_ptr, NULL, NULL);
        *err_msg = "ENOMEM:png_create_info_struct failed";
        return false;
    }

    uint8_t *volatile rgba = NULL;
    png_bytep *volatile rows = NULL;
    GfxPngReader reader = { data, len, 0 };

    if (setjmp(png_jmpbuf(png_ptr)) != 0) {
        free(rows);
        free(rgba);
        png_destroy_read_struct(&png_ptr, &info_ptr, NULL);
        *err_msg = "EBADDATA:corrupted PNG data";
        return false;
    }

    png_set_user_limits(png_ptr, TERM_GFX_MAX_DIM, TERM_GFX_MAX_DIM);
    png_set_read_fn(png_ptr, &reader, gfx_png_read);

    png_read_info(png_ptr, info_ptr);

    png_uint_32 w = png_get_image_width(png_ptr, info_ptr);
    png_uint_32 h = png_get_image_height(png_ptr, info_ptr);
    int bit_depth  = png_get_bit_depth(png_ptr, info_ptr);
    int color_type = png_get_color_type(png_ptr, info_ptr);

    if (w == 0 || h == 0 || w > TERM_GFX_MAX_DIM || h > TERM_GFX_MAX_DIM) {
        png_error(png_ptr, "PNG dimensions out of bounds");
    }
    size_t pixels = (size_t)w * (size_t)h;
    if (pixels > TERM_GFX_MAX_MEMORY / 4u) {
        png_error(png_ptr, "PNG pixel buffer exceeds memory limit");
    }

    if (bit_depth == 16) {
        png_set_strip_16(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png_ptr);
    }
    if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
        png_set_tRNS_to_alpha(png_ptr);
    }
    if (color_type == PNG_COLOR_TYPE_RGB ||
        color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_filler(png_ptr, 0xFF, PNG_FILLER_AFTER);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png_ptr);
    }

    (void)png_set_interlace_handling(png_ptr);
    png_read_update_info(png_ptr, info_ptr);

    size_t rowbytes = png_get_rowbytes(png_ptr, info_ptr);
    size_t expected_rowbytes = (size_t)w * 4u;
    if (rowbytes != expected_rowbytes) {
        png_error(png_ptr, "unexpected PNG row size");
    }

    size_t total_bytes = pixels * 4u;
    uint8_t *buf = malloc(total_bytes);
    if (!buf) {
        png_error(png_ptr, "out of memory");
    }
    rgba = buf;

    png_bytep *rptrs = malloc((size_t)h * sizeof(png_bytep));
    if (!rptrs) {
        png_error(png_ptr, "out of memory");
    }
    rows = rptrs;

    for (png_uint_32 y = 0; y < h; y++) {
        rptrs[y] = buf + (size_t)y * expected_rowbytes;
    }

    png_read_image(png_ptr, rptrs);
    png_read_end(png_ptr, NULL);

    free(rptrs);
    rows = NULL;
    png_destroy_read_struct(&png_ptr, &info_ptr, NULL);

    *out_rgba = buf;
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    return true;
}

/* ---------- image & placement storage ---------- */

static GfxImageEntry *gfx_find_entry_mut(TerminalGraphics *g, uint32_t image_id)
{
    for (size_t i = 0; i < g->image_count; i++) {
        if (g->images[i].pub.id == image_id) {
            return &g->images[i];
        }
    }
    return NULL;
}

static bool gfx_has_placement_for_image(const TerminalGraphics *g, uint32_t image_id)
{
    for (size_t i = 0; i < g->placement_count; i++) {
        if (g->placements[i].image_id == image_id) {
            return true;
        }
    }
    return false;
}

static void gfx_drop_placements_for_image(TerminalGraphics *g, uint32_t image_id)
{
    size_t dst = 0;
    for (size_t i = 0; i < g->placement_count; i++) {
        if (g->placements[i].image_id != image_id) {
            if (dst != i) {
                g->placements[dst] = g->placements[i];
            }
            dst++;
        }
    }
    g->placement_count = dst;
}

static void gfx_remove_image_at(TerminalGraphics *g, size_t idx, bool drop_placements)
{
    uint32_t id = g->images[idx].pub.id;
    g->total_memory -= g->images[idx].byte_size;
    free(g->images[idx].pixels);

    if (idx + 1 < g->image_count) {
        memmove(&g->images[idx], &g->images[idx + 1],
                (g->image_count - idx - 1) * sizeof(GfxImageEntry));
    }
    g->image_count--;

    if (drop_placements) {
        gfx_drop_placements_for_image(g, id);
    }
}

static void gfx_remove_image_by_id(TerminalGraphics *g, uint32_t image_id, bool drop_placements)
{
    for (size_t i = 0; i < g->image_count; i++) {
        if (g->images[i].pub.id == image_id) {
            gfx_remove_image_at(g, i, drop_placements);
            return;
        }
    }
}

static bool gfx_evict_lru_for(TerminalGraphics *g, size_t needed)
{
    if (needed > TERM_GFX_MAX_MEMORY) {
        return false;
    }
    while (needed > TERM_GFX_MAX_MEMORY - g->total_memory) {
        if (g->image_count == 0) {
            return false;
        }
        size_t victim = 0;
        uint64_t oldest = g->images[0].last_used;
        for (size_t i = 1; i < g->image_count; i++) {
            if (g->images[i].last_used < oldest) {
                oldest = g->images[i].last_used;
                victim = i;
            }
        }
        gfx_remove_image_at(g, victim, true);
    }
    return true;
}

static uint32_t gfx_alloc_auto_id(TerminalGraphics *g)
{
    for (uint32_t attempt = 0; attempt < 65536u; attempt++) {
        uint32_t candidate = g->next_auto_id++;
        if (candidate == 0) {
            candidate = g->next_auto_id++;
        }
        if (!gfx_find_entry_mut(g, candidate)) {
            return candidate;
        }
    }
    return 0;
}

static bool gfx_store_image(TerminalGraphics *g, uint32_t id,
                            uint32_t width, uint32_t height,
                            uint8_t *rgba, size_t byte_size,
                            uint32_t *out_id)
{
    if (byte_size > TERM_GFX_MAX_MEMORY) {
        return false;
    }

    if (id == 0) {
        id = gfx_alloc_auto_id(g);
        if (id == 0) {
            return false;
        }
    } else {
        /* Replacing an existing image frees its previous pixel buffer first. */
        gfx_remove_image_by_id(g, id, false);
    }

    if (!gfx_evict_lru_for(g, byte_size)) {
        return false;
    }

    if (g->image_count == g->image_cap) {
        size_t ncap = (g->image_cap == 0) ? 16u : g->image_cap * 2u;
        GfxImageEntry *tmp = realloc(g->images, ncap * sizeof(GfxImageEntry));
        if (!tmp) {
            return false;
        }
        g->images = tmp;
        g->image_cap = ncap;
    }

    g->generation++;
    g->access_clock++;

    GfxImageEntry *e = &g->images[g->image_count++];
    e->pub.id         = id;
    e->pub.width      = width;
    e->pub.height     = height;
    e->pub.rgba       = rgba;
    e->pub.upload_gen = g->generation;
    e->pixels         = rgba;
    e->byte_size      = byte_size;
    e->last_used      = g->access_clock;
    g->total_memory  += byte_size;

    if (out_id) {
        *out_id = id;
    }
    return true;
}

static int ceil_div_u64(uint64_t num, uint64_t den)
{
    if (den == 0) {
        return 1;
    }
    uint64_t q = (num + den - 1u) / den;
    if (q < 1u) q = 1u;
    if (q > (uint64_t)GFX_MAX_CELL_SPAN) q = (uint64_t)GFX_MAX_CELL_SPAN;
    return (int)q;
}

static void gfx_compute_cell_span(uint32_t img_w, uint32_t img_h,
                                  uint32_t req_cols, uint32_t req_rows,
                                  int *out_cols, int *out_rows)
{
    if (req_cols > 0 && req_rows > 0) {
        *out_cols = (req_cols > (uint32_t)GFX_MAX_CELL_SPAN) ? GFX_MAX_CELL_SPAN : (int)req_cols;
        *out_rows = (req_rows > (uint32_t)GFX_MAX_CELL_SPAN) ? GFX_MAX_CELL_SPAN : (int)req_rows;
        return;
    }
    if (req_cols > 0) {
        uint64_t c = req_cols > (uint32_t)GFX_MAX_CELL_SPAN ? (uint64_t)GFX_MAX_CELL_SPAN : (uint64_t)req_cols;
        *out_cols = (int)c;
        *out_rows = ceil_div_u64(c * GFX_DEFAULT_CELL_W * (uint64_t)img_h,
                                 (uint64_t)img_w * GFX_DEFAULT_CELL_H);
        return;
    }
    if (req_rows > 0) {
        uint64_t r = req_rows > (uint32_t)GFX_MAX_CELL_SPAN ? (uint64_t)GFX_MAX_CELL_SPAN : (uint64_t)req_rows;
        *out_rows = (int)r;
        *out_cols = ceil_div_u64(r * GFX_DEFAULT_CELL_H * (uint64_t)img_w,
                                 (uint64_t)img_h * GFX_DEFAULT_CELL_W);
        return;
    }
    *out_cols = ceil_div_u64((uint64_t)img_w, GFX_DEFAULT_CELL_W);
    *out_rows = ceil_div_u64((uint64_t)img_h, GFX_DEFAULT_CELL_H);
}

static bool gfx_add_placement(TerminalGraphics *g,
                              const GfxImageEntry *img,
                              const GfxOptions *opt,
                              int cursor_abs_row, int cursor_col,
                              int term_cols, int term_rows,
                              int *out_adv_rows, int *out_adv_col)
{
    (void)term_rows;

    uint32_t img_w = img->pub.width;
    uint32_t img_h = img->pub.height;
    uint32_t src_x = 0u, src_y = 0u, src_w = 0u, src_h = 0u;
    uint32_t eff_w = img_w;
    uint32_t eff_h = img_h;

    if (opt->x != 0u || opt->y != 0u || opt->src_w != 0u || opt->src_h != 0u) {
        uint32_t sx = opt->x;
        uint32_t sy = opt->y;
        if (sx >= img_w) {
            sx = img_w - 1u;
        }
        if (sy >= img_h) {
            sy = img_h - 1u;
        }
        uint32_t max_w = img_w - sx;
        uint32_t max_h = img_h - sy;
        uint32_t sw = opt->src_w;
        uint32_t sh = opt->src_h;
        if (sw == 0u || sw > max_w) {
            sw = max_w;
        }
        if (sh == 0u || sh > max_h) {
            sh = max_h;
        }
        src_x = sx;
        src_y = sy;
        src_w = sw;
        src_h = sh;
        eff_w = sw;
        eff_h = sh;
    }

    int cols = 1;
    int rows = 1;
    gfx_compute_cell_span(eff_w, eff_h, opt->cols, opt->rows, &cols, &rows);

    TerminalGfxPlacement p;
    p.image_id     = img->pub.id;
    p.placement_id = opt->place_id;
    p.abs_row      = cursor_abs_row;
    p.col          = (cursor_col < 0) ? 0 : cursor_col;
    p.cols         = cols;
    p.rows         = rows;
    p.z_index      = opt->z_index;
    p.src_x        = src_x;
    p.src_y        = src_y;
    p.src_w        = src_w;
    p.src_h        = src_h;

    bool replaced = false;
    if (p.placement_id != 0u) {
        for (size_t i = 0; i < g->placement_count; i++) {
            if (g->placements[i].image_id == p.image_id &&
                g->placements[i].placement_id == p.placement_id) {
                g->placements[i] = p;
                replaced = true;
                break;
            }
        }
    }

    if (!replaced) {
        if (g->placement_count >= TERM_GFX_MAX_PLACEMENTS) {
            memmove(&g->placements[0], &g->placements[1],
                    (g->placement_count - 1) * sizeof(TerminalGfxPlacement));
            g->placement_count--;
        }
        if (g->placement_count == g->placement_cap) {
            size_t ncap = (g->placement_cap == 0) ? 16u : g->placement_cap * 2u;
            if (ncap > TERM_GFX_MAX_PLACEMENTS) {
                ncap = TERM_GFX_MAX_PLACEMENTS;
            }
            TerminalGfxPlacement *tmp = realloc(g->placements,
                                                ncap * sizeof(TerminalGfxPlacement));
            if (!tmp) {
                return false;
            }
            g->placements = tmp;
            g->placement_cap = ncap;
        }
        g->placements[g->placement_count++] = p;
    }

    if (opt->no_move == 0u) {
        int adv_rows = (rows > 1) ? (rows - 1) : 0;
        int adv_col = cols;
        if (term_cols > 0 && p.col + cols >= term_cols) {
            adv_rows = rows;
            adv_col = -p.col;
        }
        if (out_adv_rows) *out_adv_rows = adv_rows;
        if (out_adv_col)  *out_adv_col  = adv_col;
    }

    return true;
}

/* ---------- local transfer mediums (t=f, t=t, t=s) ---------- */

static bool gfx_decode_cstr(const uint8_t *b64_data, size_t b64_len,
                            size_t max_bytes,
                            char **out_str, size_t *out_len,
                            const char **err_msg)
{
    *out_str = NULL;
    *out_len = 0;

    uint8_t *dec = NULL;
    size_t dec_len = 0;
    if (!gfx_b64_decode(b64_data, b64_len, max_bytes, &dec, &dec_len)) {
        *err_msg = "EINVAL:invalid base64 path payload";
        return false;
    }
    if (dec_len == 0 || memchr(dec, '\0', dec_len) != NULL) {
        free(dec);
        *err_msg = "EINVAL:empty or NUL-containing path";
        return false;
    }
    char *s = malloc(dec_len + 1u);
    if (!s) {
        free(dec);
        *err_msg = "ENOMEM:out of memory";
        return false;
    }
    memcpy(s, dec, dec_len);
    s[dec_len] = '\0';
    free(dec);
    *out_str = s;
    *out_len = dec_len;
    return true;
}

static bool gfx_path_has_prefix_dir(const char *path, const char *dir)
{
    if (!path || !dir || dir[0] != '/') {
        return false;
    }
    size_t dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') {
        dlen--;
    }
    if (dlen <= 1u) {
        return false;
    }
    if (strncmp(path, dir, dlen) != 0) {
        return false;
    }
    return path[dlen] == '/';
}

static bool gfx_path_has_dotdot(const char *path)
{
    const char *p = path;
    while (*p != '\0') {
        if (p[0] == '.' && p[1] == '.' &&
            (p[2] == '/' || p[2] == '\0') &&
            (p == path || p[-1] == '/')) {
            return true;
        }
        p++;
    }
    return false;
}

/* Kitty spec safety rule for t=t: only unlink temp files located under /tmp/
 * or $TMPDIR/ whose path contains "tty-graphics-protocol". */
static bool gfx_should_unlink_temp(const char *path)
{
    if (!path || strstr(path, "tty-graphics-protocol") == NULL) {
        return false;
    }
    if (gfx_path_has_dotdot(path)) {
        return false;
    }
    if (gfx_path_has_prefix_dir(path, "/tmp")) {
        return true;
    }
    const char *tmpdir = getenv("TMPDIR");
    if (tmpdir && gfx_path_has_prefix_dir(path, tmpdir)) {
        return true;
    }
    return false;
}

static bool gfx_read_fd_bounded(int fd, uint64_t req_size, uint64_t req_offset,
                                uint8_t **out_buf, size_t *out_len,
                                bool *out_is_reg, const char **err_msg)
{
    *out_buf = NULL;
    *out_len = 0;
    if (out_is_reg) {
        *out_is_reg = false;
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        *err_msg = "EIO:fstat failed";
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        *err_msg = "EINVAL:source is not a regular file";
        return false;
    }
    if (out_is_reg) {
        *out_is_reg = true;
    }
    if (st.st_size < 0) {
        *err_msg = "EIO:invalid file size";
        return false;
    }
    uint64_t fsize = (uint64_t)st.st_size;
    if (fsize > TERM_GFX_MAX_PAYLOAD) {
        *err_msg = "ENOMEM:file exceeds maximum payload size";
        return false;
    }
    if (req_offset > fsize) {
        *err_msg = "EINVAL:offset exceeds file size";
        return false;
    }
    uint64_t avail = fsize - req_offset;
    if (req_size > avail) {
        *err_msg = "EINVAL:size exceeds available data";
        return false;
    }
    uint64_t to_read = (req_size > 0u) ? req_size : avail;
    if (to_read == 0u) {
        *err_msg = "EINVAL:empty payload";
        return false;
    }
    if (to_read > TERM_GFX_MAX_PAYLOAD) {
        *err_msg = "ENOMEM:payload exceeds limit";
        return false;
    }

    uint8_t *buf = malloc((size_t)to_read);
    if (!buf) {
        *err_msg = "ENOMEM:out of memory";
        return false;
    }

    size_t total = 0;
    size_t target = (size_t)to_read;
    while (total < target) {
        off_t off = (off_t)(req_offset + (uint64_t)total);
        ssize_t n = pread(fd, buf + total, target - total, off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            *err_msg = "EIO:read failed";
            return false;
        }
        if (n == 0) {
            free(buf);
            *err_msg = "EIO:unexpected EOF";
            return false;
        }
        total += (size_t)n;
    }

    *out_buf = buf;
    *out_len = total;
    return true;
}

static bool gfx_read_file_medium(const GfxOptions *opt,
                                 const uint8_t *b64_data, size_t b64_len,
                                 bool is_temp,
                                 uint8_t **out_buf, size_t *out_len,
                                 const char **err_msg)
{
    char *path = NULL;
    size_t path_len = 0;
    if (!gfx_decode_cstr(b64_data, b64_len, GFX_MAX_PATH_LEN,
                         &path, &path_len, err_msg)) {
        return false;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        free(path);
        *err_msg = "ENOENT:failed to open file";
        return false;
    }

    bool is_reg = false;
    bool ok = gfx_read_fd_bounded(fd, opt->data_size, opt->data_offset,
                                  out_buf, out_len, &is_reg, err_msg);
    close(fd);

    if (is_temp && is_reg && gfx_should_unlink_temp(path)) {
        (void)unlink(path);
    }

    free(path);
    return ok;
}

static bool gfx_is_valid_shm_name(const char *name, size_t len)
{
    if (len < 2u || len > GFX_MAX_SHM_NAME || name[0] != '/') {
        return false;
    }
    if (strchr(name + 1, '/') != NULL) {
        return false;
    }
    if (strcmp(name, "/.") == 0 || strcmp(name, "/..") == 0) {
        return false;
    }
    return true;
}

static bool gfx_read_shm_medium(const GfxOptions *opt,
                                const uint8_t *b64_data, size_t b64_len,
                                uint8_t **out_buf, size_t *out_len,
                                const char **err_msg)
{
    char *name = NULL;
    size_t name_len = 0;
    if (!gfx_decode_cstr(b64_data, b64_len, GFX_MAX_SHM_NAME,
                         &name, &name_len, err_msg)) {
        return false;
    }
    if (!gfx_is_valid_shm_name(name, name_len)) {
        free(name);
        *err_msg = "EINVAL:invalid shared memory name";
        return false;
    }

    int fd = shm_open(name, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) {
        free(name);
        *err_msg = "ENOENT:failed to open shared memory object";
        return false;
    }

    bool is_reg = false;
    bool ok = gfx_read_fd_bounded(fd, opt->data_size, opt->data_offset,
                                  out_buf, out_len, &is_reg, err_msg);
    close(fd);

    if (is_reg) {
        (void)shm_unlink(name);
    }

    free(name);
    return ok;
}

/* ---------- image payload decoding ---------- */

static bool gfx_decode_image(const GfxOptions *opt,
                             const uint8_t *b64_data, size_t b64_len,
                             uint8_t **out_rgba, size_t *out_bytes,
                             uint32_t *out_w, uint32_t *out_h,
                             const char **err_msg)
{
    *out_rgba  = NULL;
    *out_bytes = 0;
    *out_w     = 0;
    *out_h     = 0;

    if (opt->medium != 'd' && opt->medium != 'f' &&
        opt->medium != 't' && opt->medium != 's') {
        *err_msg = "ENOTSUP:unsupported transmission medium";
        return false;
    }
    if (opt->compress != 0 && opt->compress != 'z') {
        *err_msg = "ENOTSUP:unsupported compression";
        return false;
    }
    if (opt->format != 24u && opt->format != 32u && opt->format != 100u) {
        *err_msg = "EINVAL:unsupported format";
        return false;
    }
    if (b64_len == 0) {
        *err_msg = "EINVAL:missing image payload";
        return false;
    }

    /* Validate raw dimensions early for f=24/f=32. */
    size_t expected_raw = 0;
    size_t pixel_count = 0;
    if (opt->format == 24u || opt->format == 32u) {
        if (opt->width == 0 || opt->height == 0 ||
            opt->width > TERM_GFX_MAX_DIM || opt->height > TERM_GFX_MAX_DIM) {
            *err_msg = "EINVAL:invalid image dimensions";
            return false;
        }
        pixel_count = (size_t)opt->width * (size_t)opt->height;
        if (pixel_count > TERM_GFX_MAX_MEMORY / 4u) {
            *err_msg = "ENOMEM:image exceeds memory limit";
            return false;
        }
        size_t bpp = (opt->format == 24u) ? 3u : 4u;
        expected_raw = pixel_count * bpp;
    }

    uint8_t *decoded = NULL;
    size_t decoded_len = 0;
    switch (opt->medium) {
    case 'd':
        if (!gfx_b64_decode(b64_data, b64_len, TERM_GFX_MAX_PAYLOAD,
                            &decoded, &decoded_len)) {
            *err_msg = "EINVAL:invalid base64 payload";
            return false;
        }
        break;
    case 'f':
        if (!gfx_read_file_medium(opt, b64_data, b64_len, false,
                                  &decoded, &decoded_len, err_msg)) {
            return false;
        }
        break;
    case 't':
        if (!gfx_read_file_medium(opt, b64_data, b64_len, true,
                                  &decoded, &decoded_len, err_msg)) {
            return false;
        }
        break;
    case 's':
        if (!gfx_read_shm_medium(opt, b64_data, b64_len,
                                 &decoded, &decoded_len, err_msg)) {
            return false;
        }
        break;
    default:
        *err_msg = "ENOTSUP:unsupported transmission medium";
        return false;
    }

    uint8_t *raw = decoded;
    size_t raw_len = decoded_len;
    bool owns_raw = true;

    if (opt->compress == 'z') {
        size_t inflate_cap = (opt->format == 100u) ? TERM_GFX_MAX_PAYLOAD : expected_raw;
        uint8_t *inflated = NULL;
        size_t inflated_len = 0;
        bool ok = gfx_zlib_inflate(decoded, decoded_len, inflate_cap,
                                   &inflated, &inflated_len);
        free(decoded);
        decoded = NULL;
        if (!ok) {
            *err_msg = "EBADDATA:zlib inflate failed or exceeded limit";
            return false;
        }
        raw = inflated;
        raw_len = inflated_len;
    }

    if (opt->format == 100u) {
        uint8_t *rgba = NULL;
        uint32_t w = 0, h = 0;
        bool ok = gfx_decode_png(raw, raw_len, &rgba, &w, &h, err_msg);
        if (owns_raw) {
            free(raw);
        }
        if (!ok) {
            return false;
        }
        *out_rgba  = rgba;
        *out_bytes = (size_t)w * (size_t)h * 4u;
        *out_w     = w;
        *out_h     = h;
        return true;
    }

    if (raw_len != expected_raw) {
        if (owns_raw) {
            free(raw);
        }
        *err_msg = "EINVAL:payload length does not match dimensions";
        return false;
    }

    size_t rgba_bytes = pixel_count * 4u;
    if (opt->format == 32u) {
        *out_rgba  = raw;
        *out_bytes = rgba_bytes;
        *out_w     = opt->width;
        *out_h     = opt->height;
        return true;
    }

    /* f=24: expand RGB to RGBA (alpha = 255). */
    uint8_t *rgba = malloc(rgba_bytes);
    if (!rgba) {
        if (owns_raw) {
            free(raw);
        }
        *err_msg = "ENOMEM:out of memory";
        return false;
    }
    for (size_t p = 0; p < pixel_count; p++) {
        rgba[p * 4u + 0u] = raw[p * 3u + 0u];
        rgba[p * 4u + 1u] = raw[p * 3u + 1u];
        rgba[p * 4u + 2u] = raw[p * 3u + 2u];
        rgba[p * 4u + 3u] = 0xFFu;
    }
    if (owns_raw) {
        free(raw);
    }
    *out_rgba  = rgba;
    *out_bytes = rgba_bytes;
    *out_w     = opt->width;
    *out_h     = opt->height;
    return true;
}

/* ---------- delete handler ---------- */

static bool gfx_handle_delete(TerminalGraphics *g, const GfxOptions *opt,
                              int cursor_abs_row, int cursor_col)
{
    char mode = opt->del_mode;
    bool free_images = (mode >= 'A' && mode <= 'Z');
    char lower = free_images ? (char)(mode + ('a' - 'A')) : mode;

    bool changed = false;

    if (lower == 'a') {
        if (g->placement_count > 0) {
            g->placement_count = 0;
            changed = true;
        }
        if (free_images && g->image_count > 0) {
            for (size_t i = 0; i < g->image_count; i++) {
                free(g->images[i].pixels);
            }
            g->image_count = 0;
            g->total_memory = 0;
            changed = true;
        }
        if (changed) {
            g->generation++;
        }
        return changed;
    }

    uint32_t *touched_ids = NULL;
    size_t touched_count = 0;
    size_t touched_cap = 0;

    int target_row = (opt->y > 0u) ? (int)(opt->y - 1u) : cursor_abs_row;
    int target_col = (opt->x > 0u) ? (int)(opt->x - 1u) : cursor_col;

    size_t dst = 0;
    for (size_t i = 0; i < g->placement_count; i++) {
        const TerminalGfxPlacement *p = &g->placements[i];
        bool match = false;

        switch (lower) {
        case 'i':
            match = (p->image_id == opt->image_id) &&
                    (opt->place_id == 0u || p->placement_id == opt->place_id);
            break;
        case 'c':
            match = (cursor_abs_row >= p->abs_row && cursor_abs_row < p->abs_row + p->rows &&
                     cursor_col >= p->col && cursor_col < p->col + p->cols);
            break;
        case 'y':
            match = (target_row >= p->abs_row && target_row < p->abs_row + p->rows);
            break;
        case 'x':
            match = (target_col >= p->col && target_col < p->col + p->cols);
            break;
        case 'z':
            match = (p->z_index == opt->z_index);
            break;
        default:
            match = false;
            break;
        }

        if (match) {
            changed = true;
            if (free_images) {
                bool seen = false;
                for (size_t k = 0; k < touched_count; k++) {
                    if (touched_ids[k] == p->image_id) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    if (touched_count == touched_cap) {
                        size_t ncap = (touched_cap == 0) ? 16u : touched_cap * 2u;
                        uint32_t *tmp = realloc(touched_ids, ncap * sizeof(uint32_t));
                        if (tmp) {
                            touched_ids = tmp;
                            touched_cap = ncap;
                        }
                    }
                    if (touched_count < touched_cap) {
                        touched_ids[touched_count++] = p->image_id;
                    }
                }
            }
        } else {
            if (dst != i) {
                g->placements[dst] = g->placements[i];
            }
            dst++;
        }
    }
    g->placement_count = dst;

    if (free_images) {
        for (size_t k = 0; k < touched_count; k++) {
            if (!gfx_has_placement_for_image(g, touched_ids[k])) {
                gfx_remove_image_by_id(g, touched_ids[k], false);
            }
        }
        /* For d=I with no placement_id, remove the image even if unplaced. */
        if (lower == 'i' && opt->place_id == 0u && opt->image_id != 0u) {
            size_t before = g->image_count;
            gfx_remove_image_by_id(g, opt->image_id, true);
            if (g->image_count != before) {
                changed = true;
            }
        }
    }
    free(touched_ids);

    if (changed) {
        g->generation++;
    }
    return changed;
}

/* ---------- pending chunk buffer ---------- */

static void gfx_pending_clear(TerminalGraphics *g)
{
    free(g->pending_b64);
    g->pending_b64 = NULL;
    g->pending_len = 0;
    g->pending_cap = 0;
    g->pending_active = false;
    gfx_options_init(&g->pending_opts);
}

static bool gfx_pending_append(TerminalGraphics *g, const uint8_t *data, size_t len)
{
    if (len == 0) {
        return true;
    }
    if (len > TERM_GFX_MAX_PAYLOAD || g->pending_len > TERM_GFX_MAX_PAYLOAD - len) {
        return false;
    }
    size_t need = g->pending_len + len;
    if (need > g->pending_cap) {
        size_t ncap = (g->pending_cap == 0) ? 4096u : g->pending_cap;
        while (ncap < need) {
            if (ncap > TERM_GFX_MAX_PAYLOAD / 2u) {
                ncap = TERM_GFX_MAX_PAYLOAD;
                break;
            }
            ncap *= 2u;
        }
        if (ncap < need) {
            return false;
        }
        uint8_t *tmp = realloc(g->pending_b64, ncap);
        if (!tmp) {
            return false;
        }
        g->pending_b64 = tmp;
        g->pending_cap = ncap;
    }
    memcpy(g->pending_b64 + g->pending_len, data, len);
    g->pending_len += len;
    return true;
}

/* ---------- public API ---------- */

TerminalGraphics *gfx_create(void)
{
    TerminalGraphics *g = calloc(1, sizeof(*g));
    if (!g) {
        return NULL;
    }
    g->next_auto_id = 1u;
    gfx_options_init(&g->pending_opts);
    return g;
}

void gfx_destroy(TerminalGraphics *g)
{
    if (!g) {
        return;
    }
    gfx_reset(g);
    free(g->images);
    free(g->placements);
    free(g);
}

void gfx_reset(TerminalGraphics *g)
{
    if (!g) {
        return;
    }
    for (size_t i = 0; i < g->image_count; i++) {
        free(g->images[i].pixels);
    }
    g->image_count = 0;
    g->total_memory = 0;
    g->placement_count = 0;
    gfx_pending_clear(g);
    g->generation++;
}

void gfx_delete_all(TerminalGraphics *g)
{
    if (!g) {
        return;
    }
    if (g->placement_count > 0) {
        g->placement_count = 0;
        g->generation++;
    }
}

void gfx_on_scrollback_prune(TerminalGraphics *g, int min_abs_row)
{
    if (!g || min_abs_row <= 0 || g->placement_count == 0) {
        return;
    }
    bool changed = false;
    size_t dst = 0;
    for (size_t i = 0; i < g->placement_count; i++) {
        TerminalGfxPlacement p = g->placements[i];
        int bottom = (p.abs_row > INT_MAX - p.rows) ? INT_MAX : (p.abs_row + p.rows);
        if (bottom <= min_abs_row) {
            changed = true;
            continue;
        }
        p.abs_row -= min_abs_row;
        g->placements[dst++] = p;
        changed = true;
    }
    g->placement_count = dst;
    if (changed) {
        g->generation++;
    }
}

size_t gfx_image_count(const TerminalGraphics *g)
{
    return g ? g->image_count : 0u;
}

size_t gfx_memory_bytes(const TerminalGraphics *g)
{
    return g ? g->total_memory : 0u;
}

size_t gfx_placement_count(const TerminalGraphics *g)
{
    return g ? g->placement_count : 0u;
}

const TerminalGfxPlacement *gfx_placement_at(const TerminalGraphics *g, size_t index)
{
    if (!g || index >= g->placement_count) {
        return NULL;
    }
    return &g->placements[index];
}

const TerminalGfxImage *gfx_find_image(const TerminalGraphics *g, uint32_t image_id)
{
    if (!g || image_id == 0u) {
        return NULL;
    }
    for (size_t i = 0; i < g->image_count; i++) {
        if (g->images[i].pub.id == image_id) {
            return &g->images[i].pub;
        }
    }
    return NULL;
}

uint64_t gfx_generation(const TerminalGraphics *g)
{
    return g ? g->generation : 0u;
}

static bool gfx_execute_command(TerminalGraphics *g,
                                const GfxOptions *opt,
                                const uint8_t *b64_data, size_t b64_len,
                                int cursor_abs_row, int cursor_col,
                                int term_cols, int term_rows,
                                int *out_advance_rows, int *out_advance_col,
                                char *reply_buf, size_t reply_cap, size_t *reply_len)
{
    const char *err = NULL;

    switch (opt->action) {
    case 'q': {
        uint8_t *rgba = NULL;
        size_t rgba_bytes = 0;
        uint32_t w = 0, h = 0;
        if (!gfx_decode_image(opt, b64_data, b64_len,
                              &rgba, &rgba_bytes, &w, &h, &err)) {
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            opt->image_id, opt->place_id, opt->quiet, true, err);
            return false;
        }
        free(rgba);
        gfx_write_reply(reply_buf, reply_cap, reply_len,
                        opt->image_id, opt->place_id, opt->quiet, false, "OK");
        return false;
    }

    case 't':
    case 'T': {
        uint8_t *rgba = NULL;
        size_t rgba_bytes = 0;
        uint32_t w = 0, h = 0;
        if (!gfx_decode_image(opt, b64_data, b64_len,
                              &rgba, &rgba_bytes, &w, &h, &err)) {
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            opt->image_id, opt->place_id, opt->quiet, true, err);
            return false;
        }

        uint32_t stored_id = 0;
        if (!gfx_store_image(g, opt->image_id, w, h, rgba, rgba_bytes, &stored_id)) {
            free(rgba);
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            opt->image_id, opt->place_id, opt->quiet, true,
                            "ENOMEM:failed to store image");
            return false;
        }

        if (opt->action == 'T') {
            GfxImageEntry *entry = gfx_find_entry_mut(g, stored_id);
            if (!entry || !gfx_add_placement(g, entry, opt,
                                             cursor_abs_row, cursor_col,
                                             term_cols, term_rows,
                                             out_advance_rows, out_advance_col)) {
                gfx_write_reply(reply_buf, reply_cap, reply_len,
                                stored_id, opt->place_id, opt->quiet, true,
                                "ENOMEM:failed to create placement");
                return true; /* image itself was stored */
            }
        }

        gfx_write_reply(reply_buf, reply_cap, reply_len,
                        stored_id, opt->place_id, opt->quiet, false, "OK");
        return true;
    }

    case 'p': {
        if (opt->image_id == 0u) {
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            0u, opt->place_id, opt->quiet, true,
                            "EINVAL:missing image id");
            return false;
        }
        GfxImageEntry *entry = gfx_find_entry_mut(g, opt->image_id);
        if (!entry) {
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            opt->image_id, opt->place_id, opt->quiet, true,
                            "ENOENT:image not found");
            return false;
        }
        entry->last_used = ++g->access_clock;
        if (!gfx_add_placement(g, entry, opt,
                               cursor_abs_row, cursor_col,
                               term_cols, term_rows,
                               out_advance_rows, out_advance_col)) {
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            opt->image_id, opt->place_id, opt->quiet, true,
                            "ENOMEM:failed to create placement");
            return false;
        }
        g->generation++;
        gfx_write_reply(reply_buf, reply_cap, reply_len,
                        opt->image_id, opt->place_id, opt->quiet, false, "OK");
        return true;
    }

    case 'd':
        return gfx_handle_delete(g, opt, cursor_abs_row, cursor_col);

    default:
        gfx_write_reply(reply_buf, reply_cap, reply_len,
                        opt->image_id, opt->place_id, opt->quiet, true,
                        "ENOTSUP:unsupported action");
        return false;
    }
}

bool gfx_handle_apc(TerminalGraphics *g,
                    const uint8_t *payload, size_t len,
                    int cursor_abs_row, int cursor_col,
                    int term_cols, int term_rows,
                    int *out_advance_rows, int *out_advance_col,
                    char *reply_buf, size_t reply_cap, size_t *reply_len)
{
    if (out_advance_rows) *out_advance_rows = 0;
    if (out_advance_col)  *out_advance_col  = 0;
    if (reply_len)        *reply_len        = 0;
    if (reply_buf && reply_cap > 0) reply_buf[0] = '\0';

    if (!g || !payload || len == 0 || payload[0] != 'G') {
        return false;
    }

    const uint8_t *body = payload + 1;
    size_t body_len = len - 1;

    const uint8_t *semi = memchr(body, ';', body_len);
    const uint8_t *ctrl = body;
    size_t ctrl_len = semi ? (size_t)(semi - body) : body_len;
    const uint8_t *data = semi ? (semi + 1) : (body + body_len);
    size_t data_len = semi ? (body_len - ctrl_len - 1u) : 0u;

    GfxOptions opt;
    gfx_options_init(&opt);
    const char *err = NULL;
    if (!gfx_parse_controls(ctrl, ctrl_len, &opt, &err)) {
        if (g->pending_active && opt.more == 0u) {
            gfx_pending_clear(g);
        }
        gfx_write_reply(reply_buf, reply_cap, reply_len,
                        opt.image_id, opt.place_id, opt.quiet, true, err);
        return false;
    }

    /* Handle active chunked transfer continuation. */
    if (g->pending_active) {
        if (opt.has_action && opt.action != 't' && opt.action != 'T' && opt.action != 'q') {
            /* Independent non-transfer command (e.g., a=d / a=p). */
            return gfx_execute_command(g, &opt, data, data_len,
                                       cursor_abs_row, cursor_col,
                                       term_cols, term_rows,
                                       out_advance_rows, out_advance_col,
                                       reply_buf, reply_cap, reply_len);
        }
        if (opt.quiet != 0u) {
            g->pending_opts.quiet = opt.quiet;
        }
        if (!gfx_pending_append(g, data, data_len)) {
            uint32_t id = g->pending_opts.image_id;
            uint32_t pid = g->pending_opts.place_id;
            uint32_t quiet = g->pending_opts.quiet;
            gfx_pending_clear(g);
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            id, pid, quiet, true, "ENOMEM:payload exceeds limit");
            return false;
        }
        if (opt.more == 1u) {
            return false;
        }
        GfxOptions final_opt = g->pending_opts;
        uint8_t *final_data = g->pending_b64;
        size_t final_len = g->pending_len;
        g->pending_b64 = NULL;
        g->pending_len = 0;
        g->pending_cap = 0;
        g->pending_active = false;
        gfx_options_init(&g->pending_opts);

        bool changed = gfx_execute_command(g, &final_opt, final_data, final_len,
                                           cursor_abs_row, cursor_col,
                                           term_cols, term_rows,
                                           out_advance_rows, out_advance_col,
                                           reply_buf, reply_cap, reply_len);
        free(final_data);
        return changed;
    }

    /* Starting a new chunked transfer. */
    if (opt.more == 1u) {
        if (opt.action != 't' && opt.action != 'T' && opt.action != 'q') {
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            opt.image_id, opt.place_id, opt.quiet, true,
                            "EINVAL:chunked transfer not allowed for this action");
            return false;
        }
        g->pending_opts = opt;
        g->pending_active = true;
        if (!gfx_pending_append(g, data, data_len)) {
            uint32_t id = opt.image_id;
            uint32_t pid = opt.place_id;
            uint32_t quiet = opt.quiet;
            gfx_pending_clear(g);
            gfx_write_reply(reply_buf, reply_cap, reply_len,
                            id, pid, quiet, true, "ENOMEM:payload exceeds limit");
            return false;
        }
        return false;
    }

    /* Single-chunk command. */
    return gfx_execute_command(g, &opt, data, data_len,
                               cursor_abs_row, cursor_col,
                               term_cols, term_rows,
                               out_advance_rows, out_advance_col,
                               reply_buf, reply_cap, reply_len);
}
