#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hard security and resource bounds for Kitty Graphics Protocol storage. */
#define TERM_GFX_MAX_DIM        4096u
#define TERM_GFX_MAX_MEMORY     (64u * 1024u * 1024u) /* 64 MiB RGBA pixel store */
#define TERM_GFX_MAX_PAYLOAD    (16u * 1024u * 1024u) /* 16 MiB pending/decoded payload */
#define TERM_GFX_MAX_PLACEMENTS 1024u

/* Decoded RGBA8888 image stored in TerminalGraphics.
 * `rgba` points to width * height * 4 tightly packed bytes (R,G,B,A).
 * Returned pointers remain valid until the next mutating gfx_* call
 * (upload/eviction/delete/reset/destroy). */
typedef struct {
    uint32_t       id;
    uint32_t       width;
    uint32_t       height;
    const uint8_t *rgba;
    uint64_t       upload_gen;
} TerminalGfxImage;

/* Placed instance of an image in absolute scrollback + live screen coordinates.
 * abs_row matches Terminal's coordinate convention (0 = oldest scrollback line,
 * scrollback_count = live row 0). */
typedef struct {
    uint32_t image_id;
    uint32_t placement_id;
    int      abs_row;
    int      col;
    int      cols;
    int      rows;
    int32_t  z_index;
    /* Optional source sub-rectangle in image pixels (0 src_w/src_h means full
     * remaining image width/height from src_x/src_y, or full image if 0). */
    uint32_t src_x;
    uint32_t src_y;
    uint32_t src_w;
    uint32_t src_h;
} TerminalGfxPlacement;

typedef struct TerminalGraphics TerminalGraphics;

TerminalGraphics *gfx_create(void);
void gfx_destroy(TerminalGraphics *g);

/* Clear all stored images, placements, and pending chunk state. */
void gfx_reset(TerminalGraphics *g);

/* Handle one Kitty Graphics APC payload (body between ESC_ and ESC\,
 * expected to begin with 'G').
 *
 * Returns true if image or placement state changed (triggering redraw).
 *
 * Cursor advancement (for a=T when C!=1):
 *   *out_advance_rows and *out_advance_col (when non-NULL) are set to the
 *   rows/column advance requested by the placement (0 when no move).
 *
 * Replies (for a=q, a=t/a=T/a=p unless suppressed by q=1 or q=2):
 *   Written into reply_buf (up to reply_cap bytes, NUL-terminated when
 *   reply_cap > 0), with byte length stored in *reply_len (0 if no reply). */
bool gfx_handle_apc(TerminalGraphics *g,
                    const uint8_t *payload, size_t len,
                    int cursor_abs_row, int cursor_col,
                    int term_cols, int term_rows,
                    int *out_advance_rows, int *out_advance_col,
                    char *reply_buf, size_t reply_cap, size_t *reply_len);

/* Drop placements whose bottom edge scrolled above min_abs_row, and shift
 * remaining placement abs_row values down by min_abs_row. */
void gfx_on_scrollback_prune(TerminalGraphics *g, int min_abs_row);

/* Remove all placements (leaving uploaded images intact unless freed by reset). */
void gfx_delete_all(TerminalGraphics *g);

size_t gfx_image_count(const TerminalGraphics *g);
size_t gfx_memory_bytes(const TerminalGraphics *g);
size_t gfx_placement_count(const TerminalGraphics *g);
const TerminalGfxPlacement *gfx_placement_at(const TerminalGraphics *g, size_t index);
const TerminalGfxImage *gfx_find_image(const TerminalGraphics *g, uint32_t image_id);
uint64_t gfx_generation(const TerminalGraphics *g);

#ifdef __cplusplus
}
#endif
