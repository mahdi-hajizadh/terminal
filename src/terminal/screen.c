#include "terminal/screen.h"
#include "terminal/utf8.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define TERM_MAX_COLS 4096
#define TERM_MAX_ROWS 4096

static TerminalCell make_empty_cell(uint32_t bg)
{
    TerminalCell c;
    c.codepoint = 0;
    c.combining[0] = 0;
    c.combining[1] = 0;
    c.foreground = TERM_COLOR_DEFAULT;
    c.background = bg;
    c.underline_color = TERM_COLOR_DEFAULT;
    c.attributes = 0;
    c.hyperlink_id = 0;
    c.underline_style = TERM_ULINE_NONE;
    c.width = 1;
    return c;
}

static void clear_cell_keep_bg(TerminalCell *cell)
{
    cell->codepoint = 0;
    cell->combining[0] = 0;
    cell->combining[1] = 0;
    cell->foreground = TERM_COLOR_DEFAULT;
    cell->underline_color = TERM_COLOR_DEFAULT;
    cell->attributes = 0;
    cell->hyperlink_id = 0;
    cell->underline_style = TERM_ULINE_NONE;
    cell->width = 1;
}

int terminal_char_width(uint32_t codepoint)
{
    if (codepoint < 0x20u || (codepoint >= 0x7Fu && codepoint <= 0x9Fu))
        return -1;
    if (codepoint <= 0x7Eu)
        return 1;
    if (codepoint == 0xFFFDu)
        return 1;
    if (codepoint > (uint32_t)INT_MAX)
        return -1;

    int w = wcwidth((wchar_t)codepoint);
    if (w < 0)
        return -1;
    if (w > 2)
        return 2;
    return w;
}

void screen_fill_line(TerminalLine *line, int cols, uint32_t bg)
{
    TerminalCell empty = make_empty_cell(bg);
    for (int x = 0; x < cols; x++)
        line->cells[x] = empty;
    line->wrapped = false;
    line->dirty = true;
    line->prompt_mark = TERM_PROMPT_NONE;
}

/* Clears the paired cell if x lands on either half of a wide character. */
static void break_wide_at(TerminalLine *line, int cols, int x)
{
    if (x < 0 || x >= cols)
        return;
    if (line->cells[x].width == 0 && x > 0 && line->cells[x - 1].width == 2) {
        clear_cell_keep_bg(&line->cells[x - 1]);
        clear_cell_keep_bg(&line->cells[x]);
    } else if (line->cells[x].width == 2 && x + 1 < cols &&
               line->cells[x + 1].width == 0) {
        clear_cell_keep_bg(&line->cells[x]);
        clear_cell_keep_bg(&line->cells[x + 1]);
    }
}

static bool init_line(TerminalLine *line, int cols, uint32_t bg)
{
    line->cells = malloc((size_t)cols * sizeof(TerminalCell));
    if (!line->cells)
        return false;
    screen_fill_line(line, cols, bg);
    return true;
}

static bool resize_single_line(TerminalLine *line, int old_cols, int new_cols)
{
    if (!line->cells)
        return true;

    TerminalCell *nc = realloc(line->cells, (size_t)new_cols * sizeof(TerminalCell));
    if (!nc)
        return false;

    line->cells = nc;
    if (new_cols > old_cols) {
        TerminalCell empty = make_empty_cell(TERM_COLOR_DEFAULT);
        for (int x = old_cols; x < new_cols; x++)
            line->cells[x] = empty;
    } else if (new_cols < old_cols) {
        /* If truncation cuts a wide character in half at the right edge, clear it. */
        if (new_cols > 0 && line->cells[new_cols - 1].width == 2)
            clear_cell_keep_bg(&line->cells[new_cols - 1]);
        line->wrapped = false;
    }
    line->dirty = true;
    return true;
}

bool screen_init(ScreenBuffer *sb, int cols, int rows, int scrollback_cap)
{
    if (!sb || cols < 1 || rows < 1 || cols > TERM_MAX_COLS || rows > TERM_MAX_ROWS)
        return false;
    if (scrollback_cap < 0)
        scrollback_cap = 0;

    memset(sb, 0, sizeof(*sb));
    sb->cols = cols;
    sb->rows = rows;
    sb->scroll_top = 0;
    sb->scroll_bottom = rows - 1;

    sb->lines = calloc((size_t)rows, sizeof(TerminalLine));
    if (!sb->lines)
        return false;

    for (int r = 0; r < rows; r++) {
        if (!init_line(&sb->lines[r], cols, TERM_COLOR_DEFAULT)) {
            screen_destroy(sb);
            return false;
        }
    }

    if (scrollback_cap > 0) {
        sb->sb_lines = calloc((size_t)scrollback_cap, sizeof(TerminalLine));
        if (!sb->sb_lines) {
            screen_destroy(sb);
            return false;
        }
        sb->sb_cap = scrollback_cap;
    }

    return true;
}

void screen_destroy(ScreenBuffer *sb)
{
    if (!sb)
        return;

    if (sb->lines) {
        for (int r = 0; r < sb->rows; r++)
            free(sb->lines[r].cells);
        free(sb->lines);
    }

    if (sb->sb_lines) {
        for (int i = 0; i < sb->sb_cap; i++)
            free(sb->sb_lines[i].cells);
        free(sb->sb_lines);
    }

    memset(sb, 0, sizeof(*sb));
}

bool screen_resize(ScreenBuffer *sb, int new_cols, int new_rows)
{
    if (!sb || new_cols < 1 || new_rows < 1 ||
        new_cols > TERM_MAX_COLS || new_rows > TERM_MAX_ROWS)
        return false;

    int old_cols = sb->cols;
    int old_rows = sb->rows;

    if (new_cols == old_cols && new_rows == old_rows)
        return true;

    /* Allocate new live lines array first so failure leaves screen usable. */
    TerminalLine *new_lines = calloc((size_t)new_rows, sizeof(TerminalLine));
    if (!new_lines)
        return false;

    int copy_rows = old_rows < new_rows ? old_rows : new_rows;
    /* Copy existing lines into new_lines (cells will be resized in place). */
    for (int r = 0; r < copy_rows; r++) {
        new_lines[r] = sb->lines[r];
    }
    /* Allocate any newly added rows at bottom. */
    for (int r = copy_rows; r < new_rows; r++) {
        if (!init_line(&new_lines[r], new_cols, TERM_COLOR_DEFAULT)) {
            for (int j = copy_rows; j < r; j++)
                free(new_lines[j].cells);
            free(new_lines);
            return false;
        }
    }

    /* Resize copied live lines to new_cols. */
    if (new_cols != old_cols) {
        for (int r = 0; r < copy_rows; r++) {
            if (!resize_single_line(&new_lines[r], old_cols, new_cols)) {
                /* Best-effort rollback: keep newly allocated rows freed. */
                for (int j = copy_rows; j < new_rows; j++)
                    free(new_lines[j].cells);
                free(new_lines);
                return false;
            }
        }
        /* Resize all allocated scrollback lines so width is uniform. */
        if (sb->sb_lines) {
            for (int i = 0; i < sb->sb_cap; i++) {
                if (sb->sb_lines[i].cells) {
                    if (!resize_single_line(&sb->sb_lines[i], old_cols, new_cols)) {
                        /* On OOM, drop scrollback line safely rather than mismatch width. */
                        free(sb->sb_lines[i].cells);
                        sb->sb_lines[i].cells = NULL;
                        sb->sb_count = 0;
                        sb->sb_head = 0;
                        break;
                    }
                }
            }
        }
    }

    /* Free truncated bottom rows. */
    for (int r = copy_rows; r < old_rows; r++)
        free(sb->lines[r].cells);
    free(sb->lines);

    sb->lines = new_lines;
    sb->cols = new_cols;
    sb->rows = new_rows;
    sb->scroll_top = 0;
    sb->scroll_bottom = new_rows - 1;

    if (sb->cursor_col >= new_cols)
        sb->cursor_col = new_cols - 1;
    if (sb->cursor_row >= new_rows)
        sb->cursor_row = new_rows - 1;
    if (sb->saved.col >= new_cols)
        sb->saved.col = new_cols - 1;
    if (sb->saved.row >= new_rows)
        sb->saved.row = new_rows - 1;
    if (sb->csi_saved.col >= new_cols)
        sb->csi_saved.col = new_cols - 1;
    if (sb->csi_saved.row >= new_rows)
        sb->csi_saved.row = new_rows - 1;

    sb->pending_wrap = false;
    sb->has_base_cell = false;
    screen_mark_all_dirty(sb);
    return true;
}

typedef struct {
    TerminalLine *items;
    int count;
    int cap;
} ReflowOut;

static void reflow_out_free(ReflowOut *out)
{
    if (!out)
        return;
    for (int i = 0; i < out->count; i++)
        free(out->items[i].cells);
    free(out->items);
    out->items = NULL;
    out->count = 0;
    out->cap = 0;
}

static TerminalLine *reflow_out_push(ReflowOut *out, int cols)
{
    if (out->count == out->cap) {
        int new_cap = out->cap ? out->cap * 2 : 64;
        if (new_cap < out->count + 1)
            return NULL;
        TerminalLine *ni = realloc(out->items, (size_t)new_cap * sizeof(TerminalLine));
        if (!ni)
            return NULL;
        out->items = ni;
        out->cap = new_cap;
    }
    TerminalLine *line = &out->items[out->count];
    if (!init_line(line, cols, TERM_COLOR_DEFAULT))
        return NULL;
    out->count++;
    return line;
}

static bool line_is_empty(const TerminalLine *line, int cols)
{
    for (int c = 0; c < cols; c++) {
        if (line->cells[c].codepoint != 0)
            return false;
    }
    return true;
}

static void map_cursor_idx(int target_abs, bool target_active, bool advance_wrap,
                           int pos, int w, int step, int keep_len,
                           int dst_row, int dst_col, int new_cols,
                           int *out_row, int *out_col, bool *out_pending_wrap,
                           bool *mapped)
{
    if (!target_active || *mapped)
        return;
    if (target_abs == pos || (w == 2 && target_abs == pos + 1)) {
        if (advance_wrap && pos + step >= keep_len) {
            if (dst_col + w < new_cols) {
                *out_row = dst_row;
                *out_col = dst_col + w;
                if (out_pending_wrap) *out_pending_wrap = false;
            } else {
                *out_row = dst_row;
                *out_col = new_cols - 1;
                if (out_pending_wrap) *out_pending_wrap = true;
            }
        } else {
            *out_row = dst_row;
            *out_col = dst_col;
            if (out_pending_wrap) *out_pending_wrap = false;
        }
        *mapped = true;
    }
}

bool screen_resize_reflow(ScreenBuffer *sb, int new_cols, int new_rows)
{
    if (!sb || new_cols < 1 || new_rows < 1 ||
        new_cols > TERM_MAX_COLS || new_rows > TERM_MAX_ROWS)
        return false;

    int old_cols = sb->cols;
    int old_rows = sb->rows;
    if (new_cols == old_cols && new_rows == old_rows)
        return true;

    int total_in = sb->sb_count + sb->rows;
    int cur_abs_row = sb->sb_count + sb->cursor_row;
    int cur_abs_col = sb->cursor_col;
    bool cur_pending_wrap = sb->pending_wrap;

    int saved_abs_row = sb->sb_count + sb->saved.row;
    int saved_abs_col = sb->saved.col;
    bool saved_pending_wrap = sb->saved.pending_wrap;

    int csi_abs_row = sb->sb_count + sb->csi_saved.row;
    int csi_abs_col = sb->csi_saved.col;
    bool csi_pending_wrap = sb->csi_saved.pending_wrap;

    ReflowOut out = {0};
    TerminalCell *flat = NULL;
    int flat_cap = 0;

    int cur_out_row = 0, cur_out_col = 0;
    bool cur_out_pw = false, cur_mapped = false;
    int saved_out_row = 0, saved_out_col = 0;
    bool saved_out_pw = false, saved_mapped = false;
    int csi_out_row = 0, csi_out_col = 0;
    bool csi_out_pw = false, csi_mapped = false;

    int r = 0;
    while (r < total_in) {
        int start_r = r;
        int end_r = r;
        while (end_r + 1 < total_in) {
            const TerminalLine *l = screen_get_abs_line(sb, end_r);
            if (!l || !l->wrapped)
                break;
            end_r++;
        }
        r = end_r + 1;

        int max_cells = (end_r - start_r + 1) * old_cols;
        if (max_cells > flat_cap) {
            int ncap = flat_cap ? flat_cap : 128;
            while (ncap < max_cells) {
                if (ncap > INT_MAX / 2) {
                    free(flat);
                    reflow_out_free(&out);
                    return false;
                }
                ncap *= 2;
            }
            TerminalCell *nf = realloc(flat, (size_t)ncap * sizeof(TerminalCell));
            if (!nf) {
                free(flat);
                reflow_out_free(&out);
                return false;
            }
            flat = nf;
            flat_cap = ncap;
        }

        bool cur_in_line = (cur_abs_row >= start_r && cur_abs_row <= end_r);
        bool saved_in_line = (saved_abs_row >= start_r && saved_abs_row <= end_r);
        bool csi_in_line = (csi_abs_row >= start_r && csi_abs_row <= end_r);

        int cur_flat = -1;
        int saved_flat = -1;
        int csi_flat = -1;

        /* Flatten logical line into `flat`, skipping wide-char wrap padding cells. */
        int flat_len = 0;
        uint8_t line_prompt_mark = TERM_PROMPT_NONE;
        for (int pr = start_r; pr <= end_r; pr++) {
            const TerminalLine *src = screen_get_abs_line(sb, pr);
            const TerminalLine *next = (pr < end_r) ? screen_get_abs_line(sb, pr + 1) : NULL;
            if (!src)
                continue;
            if (line_prompt_mark == TERM_PROMPT_NONE && src->prompt_mark != TERM_PROMPT_NONE)
                line_prompt_mark = src->prompt_mark;

            bool skip_last_pad = false;
            if (next && old_cols >= 2 &&
                src->cells[old_cols - 1].codepoint == 0 &&
                src->cells[old_cols - 1].width == 1 &&
                next->cells[0].width == 2) {
                bool cur_on_pad = cur_in_line && pr == cur_abs_row && cur_abs_col == old_cols - 1;
                bool saved_on_pad = saved_in_line && pr == saved_abs_row && saved_abs_col == old_cols - 1;
                bool csi_on_pad = csi_in_line && pr == csi_abs_row && csi_abs_col == old_cols - 1;
                if (!cur_on_pad && !saved_on_pad && !csi_on_pad)
                    skip_last_pad = true;
            }

            int copy_cols = skip_last_pad ? (old_cols - 1) : old_cols;
            for (int c = 0; c < copy_cols; c++) {
                if (cur_in_line && pr == cur_abs_row && c == cur_abs_col)
                    cur_flat = flat_len;
                if (saved_in_line && pr == saved_abs_row && c == saved_abs_col)
                    saved_flat = flat_len;
                if (csi_in_line && pr == csi_abs_row && c == csi_abs_col)
                    csi_flat = flat_len;
                flat[flat_len++] = src->cells[c];
            }
        }

        /* Snap cursors off wide-char continuation cells onto base cell. */
        if (cur_flat > 0 && cur_flat < flat_len && flat[cur_flat].width == 0 &&
            flat[cur_flat - 1].width == 2) {
            cur_flat--;
        }
        if (saved_flat > 0 && saved_flat < flat_len && flat[saved_flat].width == 0 &&
            flat[saved_flat - 1].width == 2) {
            saved_flat--;
        }
        if (csi_flat > 0 && csi_flat < flat_len && flat[csi_flat].width == 0 &&
            flat[csi_flat - 1].width == 2) {
            csi_flat--;
        }

        /* Find last non-empty cell (preserving wide continuation pair). */
        int last_non_empty = -1;
        for (int i = flat_len - 1; i >= 0; i--) {
            if (flat[i].codepoint != 0) {
                last_non_empty = i;
                break;
            }
        }
        int content_end = 0;
        if (last_non_empty >= 0) {
            content_end = last_non_empty + 1;
            if (flat[last_non_empty].width == 2 &&
                content_end < flat_len && flat[content_end].width == 0) {
                content_end++;
            }
        }

        /* Preserve trailing cells up to last non-empty cell or cursor position. */
        int keep_len = content_end;
        if (cur_in_line && cur_flat >= 0) {
            int need = cur_flat + 1;
            if (flat[cur_flat].width == 2 && need < flat_len && flat[need].width == 0)
                need++;
            if (need > keep_len)
                keep_len = need;
        }
        if (keep_len > flat_len)
            keep_len = flat_len;

        /* Re-wrap flat[0 .. keep_len - 1] into output lines of width `new_cols`. */
        int dst_row_idx = out.count;
        TerminalLine *dst = reflow_out_push(&out, new_cols);
        if (!dst) {
            free(flat);
            reflow_out_free(&out);
            return false;
        }
        dst->prompt_mark = line_prompt_mark;

        if (keep_len == 0) {
            if (cur_in_line && !cur_mapped) {
                cur_out_row = dst_row_idx;
                cur_out_col = 0;
                cur_out_pw = false;
                cur_mapped = true;
            }
            if (saved_in_line && !saved_mapped) {
                saved_out_row = dst_row_idx;
                saved_out_col = 0;
                saved_out_pw = false;
                saved_mapped = true;
            }
            if (csi_in_line && !csi_mapped) {
                csi_out_row = dst_row_idx;
                csi_out_col = 0;
                csi_out_pw = false;
                csi_mapped = true;
            }
            continue;
        }

        int dst_col = 0;
        int pos = 0;
        while (pos < keep_len) {
            TerminalCell cell = flat[pos];
            if (cell.width == 0) {
                /* Orphaned continuation cell; skip safely. */
                pos++;
                continue;
            }

            int w = (cell.width == 2) ? 2 : 1;
            bool has_cont = (w == 2 && pos + 1 < flat_len && flat[pos + 1].width == 0);
            int step = has_cont ? 2 : 1;

            if (w == 2 && new_cols < 2) {
                /* Wide character cannot fit on a 1-column screen. */
                map_cursor_idx(cur_flat, cur_in_line, cur_pending_wrap,
                               pos, w, step, keep_len, dst_row_idx, dst_col,
                               new_cols, &cur_out_row, &cur_out_col,
                               &cur_out_pw, &cur_mapped);
                map_cursor_idx(saved_flat, saved_in_line, saved_pending_wrap,
                               pos, w, step, keep_len, dst_row_idx, dst_col,
                               new_cols, &saved_out_row, &saved_out_col,
                               &saved_out_pw, &saved_mapped);
                map_cursor_idx(csi_flat, csi_in_line, csi_pending_wrap,
                               pos, w, step, keep_len, dst_row_idx, dst_col,
                               new_cols, &csi_out_row, &csi_out_col,
                               &csi_out_pw, &csi_mapped);
                dst->cells[0] = make_empty_cell(cell.background);
                dst_col = 1;
                pos += step;
            } else {
                if (dst_col + w > new_cols) {
                    dst->wrapped = true;
                    dst_row_idx = out.count;
                    dst = reflow_out_push(&out, new_cols);
                    if (!dst) {
                        free(flat);
                        reflow_out_free(&out);
                        return false;
                    }
                    dst_col = 0;
                }

                map_cursor_idx(cur_flat, cur_in_line, cur_pending_wrap,
                               pos, w, step, keep_len, dst_row_idx, dst_col,
                               new_cols, &cur_out_row, &cur_out_col,
                               &cur_out_pw, &cur_mapped);
                map_cursor_idx(saved_flat, saved_in_line, saved_pending_wrap,
                               pos, w, step, keep_len, dst_row_idx, dst_col,
                               new_cols, &saved_out_row, &saved_out_col,
                               &saved_out_pw, &saved_mapped);
                map_cursor_idx(csi_flat, csi_in_line, csi_pending_wrap,
                               pos, w, step, keep_len, dst_row_idx, dst_col,
                               new_cols, &csi_out_row, &csi_out_col,
                               &csi_out_pw, &csi_mapped);

                dst->cells[dst_col] = cell;
                dst->cells[dst_col].width = (uint8_t)w;
                if (w == 2) {
                    if (has_cont) {
                        dst->cells[dst_col + 1] = flat[pos + 1];
                    } else {
                        TerminalCell cont = make_empty_cell(cell.background);
                        cont.foreground = cell.foreground;
                        cont.attributes = cell.attributes;
                        cont.width = 0;
                        dst->cells[dst_col + 1] = cont;
                    }
                }
                dst_col += w;
                pos += step;
            }

            if (pos < keep_len && dst_col == new_cols) {
                dst->wrapped = true;
                dst_row_idx = out.count;
                dst = reflow_out_push(&out, new_cols);
                if (!dst) {
                    free(flat);
                    reflow_out_free(&out);
                    return false;
                }
                dst_col = 0;
            }
        }

        /* Handle saved/csi cursors if they were beyond keep_len on this logical line. */
        if (saved_in_line && !saved_mapped) {
            saved_out_row = dst_row_idx;
            saved_out_col = (dst_col < new_cols) ? dst_col : (new_cols - 1);
            saved_out_pw = false;
            saved_mapped = true;
        }
        if (csi_in_line && !csi_mapped) {
            csi_out_row = dst_row_idx;
            csi_out_col = (dst_col < new_cols) ? dst_col : (new_cols - 1);
            csi_out_pw = false;
            csi_mapped = true;
        }
        if (cur_in_line && !cur_mapped) {
            cur_out_row = dst_row_idx;
            cur_out_col = (dst_col < new_cols) ? dst_col : (new_cols - 1);
            cur_out_pw = false;
            cur_mapped = true;
        }
    }

    free(flat);

    if (out.count == 0) {
        if (!reflow_out_push(&out, new_cols)) {
            reflow_out_free(&out);
            return false;
        }
    }

    /* Trim trailing empty rows after cursor & last non-empty row when exceeding new_rows. */
    int last_keep_row = cur_out_row;
    for (int i = out.count - 1; i > last_keep_row; i--) {
        if (out.items[i].wrapped || !line_is_empty(&out.items[i], new_cols)) {
            last_keep_row = i;
            break;
        }
    }
    int trimmed_count = out.count;
    while (trimmed_count > new_rows && trimmed_count - 1 > last_keep_row)
        trimmed_count--;

    /* Partition output into scrollback + live rows. */
    int live_start = (trimmed_count > new_rows) ? (trimmed_count - new_rows) : 0;
    if (cur_out_row < live_start)
        live_start = cur_out_row;

    int new_sb_count = live_start;
    int sb_drop = 0;
    if (new_sb_count > sb->sb_cap) {
        sb_drop = new_sb_count - sb->sb_cap;
        new_sb_count = sb->sb_cap;
    }

    int live_copy = trimmed_count - live_start;
    if (live_copy > new_rows)
        live_copy = new_rows;

    /* Allocate new live lines array and new scrollback array before mutating sb. */
    TerminalLine *new_lines = calloc((size_t)new_rows, sizeof(TerminalLine));
    if (!new_lines) {
        reflow_out_free(&out);
        return false;
    }

    TerminalLine *new_sb_lines = NULL;
    if (sb->sb_cap > 0) {
        new_sb_lines = calloc((size_t)sb->sb_cap, sizeof(TerminalLine));
        if (!new_sb_lines) {
            free(new_lines);
            reflow_out_free(&out);
            return false;
        }
    }

    /* Allocate any blank padding lines needed at bottom of live screen. */
    for (int i = live_copy; i < new_rows; i++) {
        if (!init_line(&new_lines[i], new_cols, TERM_COLOR_DEFAULT)) {
            for (int j = live_copy; j < i; j++)
                free(new_lines[j].cells);
            free(new_lines);
            free(new_sb_lines);
            reflow_out_free(&out);
            return false;
        }
    }

    /* Ownership transfer: move kept output lines into new_sb_lines and new_lines. */
    for (int i = 0; i < sb_drop; i++)
        free(out.items[i].cells);
    for (int i = 0; i < new_sb_count; i++) {
        new_sb_lines[i] = out.items[sb_drop + i];
        new_sb_lines[i].dirty = true;
    }
    for (int i = 0; i < live_copy; i++) {
        new_lines[i] = out.items[live_start + i];
        new_lines[i].dirty = true;
    }
    for (int i = live_start + live_copy; i < out.count; i++)
        free(out.items[i].cells);
    free(out.items);

    /* Free old screen buffers. */
    for (int i = 0; i < sb->rows; i++)
        free(sb->lines[i].cells);
    free(sb->lines);
    if (sb->sb_lines) {
        for (int i = 0; i < sb->sb_cap; i++)
            free(sb->sb_lines[i].cells);
        free(sb->sb_lines);
    }

    sb->lines = new_lines;
    sb->sb_lines = new_sb_lines;
    sb->sb_head = 0;
    sb->sb_count = new_sb_count;
    sb->sb_dropped += (uint64_t)sb_drop;
    sb->cols = new_cols;
    sb->rows = new_rows;
    sb->scroll_top = 0;
    sb->scroll_bottom = new_rows - 1;

    sb->cursor_row = cur_out_row - live_start;
    sb->cursor_col = cur_out_col;
    if (sb->cursor_row < 0) sb->cursor_row = 0;
    if (sb->cursor_row >= new_rows) sb->cursor_row = new_rows - 1;
    if (sb->cursor_col < 0) sb->cursor_col = 0;
    if (sb->cursor_col >= new_cols) sb->cursor_col = new_cols - 1;
    sb->pending_wrap = cur_out_pw;
    sb->has_base_cell = false;

    sb->saved.row = saved_out_row - live_start;
    sb->saved.col = saved_out_col;
    if (sb->saved.row < 0) sb->saved.row = 0;
    if (sb->saved.row >= new_rows) sb->saved.row = new_rows - 1;
    if (sb->saved.col < 0) sb->saved.col = 0;
    if (sb->saved.col >= new_cols) sb->saved.col = new_cols - 1;
    sb->saved.pending_wrap = saved_out_pw;

    sb->csi_saved.row = csi_out_row - live_start;
    sb->csi_saved.col = csi_out_col;
    if (sb->csi_saved.row < 0) sb->csi_saved.row = 0;
    if (sb->csi_saved.row >= new_rows) sb->csi_saved.row = new_rows - 1;
    if (sb->csi_saved.col < 0) sb->csi_saved.col = 0;
    if (sb->csi_saved.col >= new_cols) sb->csi_saved.col = new_cols - 1;
    sb->csi_saved.pending_wrap = csi_out_pw;

    screen_mark_all_dirty(sb);
    return true;
}

void screen_clear_dirty(ScreenBuffer *sb)
{
    if (!sb)
        return;
    for (int r = 0; r < sb->rows; r++)
        sb->lines[r].dirty = false;
    for (int i = 0; i < sb->sb_count; i++) {
        int idx = (sb->sb_head + i) % sb->sb_cap;
        sb->sb_lines[idx].dirty = false;
    }
}

void screen_mark_all_dirty(ScreenBuffer *sb)
{
    if (!sb)
        return;
    for (int r = 0; r < sb->rows; r++)
        sb->lines[r].dirty = true;
}

void screen_clear_scrollback(ScreenBuffer *sb)
{
    if (!sb)
        return;
    sb->sb_head = 0;
    sb->sb_count = 0;
}

/* Swaps a scrolled-off live line into the scrollback ring and returns a
 * recycled TerminalCell* buffer (newly allocated only until ring fills). */
static void push_scrollback(ScreenBuffer *sb, TerminalLine *evicted, uint32_t bg)
{
    if (!sb->sb_lines || sb->sb_cap <= 0) {
        screen_fill_line(evicted, sb->cols, bg);
        return;
    }

    int dst_idx;
    if (sb->sb_count < sb->sb_cap) {
        dst_idx = (sb->sb_head + sb->sb_count) % sb->sb_cap;
        sb->sb_count++;
    } else {
        dst_idx = sb->sb_head;
        sb->sb_head = (sb->sb_head + 1) % sb->sb_cap;
        sb->sb_dropped++;
    }

    TerminalLine *slot = &sb->sb_lines[dst_idx];
    if (!slot->cells) {
        slot->cells = malloc((size_t)sb->cols * sizeof(TerminalCell));
        if (!slot->cells) {
            /* OOM fallback: discard scrollback push cleanly. */
            if (sb->sb_count > 0 && dst_idx != sb->sb_head)
                sb->sb_count--;
            screen_fill_line(evicted, sb->cols, bg);
            return;
        }
    }

    TerminalCell *recycled = slot->cells;
    *slot = *evicted;
    slot->dirty = true;

    evicted->cells = recycled;
    screen_fill_line(evicted, sb->cols, bg);
}

void screen_scroll_up(ScreenBuffer *sb, int top, int bottom, int count,
                      bool save_to_scrollback, uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    if (top < 0)
        top = 0;
    if (bottom >= sb->rows)
        bottom = sb->rows - 1;
    if (top > bottom)
        return;

    int height = bottom - top + 1;
    if (count > height)
        count = height;

    bool to_sb = save_to_scrollback && (top == 0) && (sb->sb_cap > 0);

    for (int step = 0; step < count; step++) {
        TerminalLine evicted = sb->lines[top];
        for (int r = top; r < bottom; r++) {
            sb->lines[r] = sb->lines[r + 1];
            sb->lines[r].dirty = true;
        }
        sb->lines[bottom] = evicted;
        if (to_sb)
            push_scrollback(sb, &sb->lines[bottom], bg);
        else
            screen_fill_line(&sb->lines[bottom], sb->cols, bg);
    }
    sb->has_base_cell = false;
}

void screen_scroll_down(ScreenBuffer *sb, int top, int bottom, int count,
                        uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    if (top < 0)
        top = 0;
    if (bottom >= sb->rows)
        bottom = sb->rows - 1;
    if (top > bottom)
        return;

    int height = bottom - top + 1;
    if (count > height)
        count = height;

    for (int step = 0; step < count; step++) {
        TerminalLine evicted = sb->lines[bottom];
        for (int r = bottom; r > top; r--) {
            sb->lines[r] = sb->lines[r - 1];
            sb->lines[r].dirty = true;
        }
        sb->lines[top] = evicted;
        screen_fill_line(&sb->lines[top], sb->cols, bg);
    }
    sb->has_base_cell = false;
}

static void erase_range(TerminalLine *line, int cols, int from, int to_incl, uint32_t bg)
{
    if (from < 0)
        from = 0;
    if (to_incl >= cols)
        to_incl = cols - 1;
    if (from > to_incl)
        return;

    break_wide_at(line, cols, from);
    break_wide_at(line, cols, to_incl);

    TerminalCell empty = make_empty_cell(bg);
    for (int x = from; x <= to_incl; x++)
        line->cells[x] = empty;
    line->dirty = true;
}

void screen_erase_display(ScreenBuffer *sb, int mode, uint32_t bg)
{
    if (!sb)
        return;

    switch (mode) {
    case 0: /* cursor to end of screen */
        erase_range(&sb->lines[sb->cursor_row], sb->cols,
                    sb->cursor_col, sb->cols - 1, bg);
        sb->lines[sb->cursor_row].wrapped = false;
        for (int r = sb->cursor_row + 1; r < sb->rows; r++)
            screen_fill_line(&sb->lines[r], sb->cols, bg);
        break;
    case 1: /* start of screen to cursor (inclusive) */
        for (int r = 0; r < sb->cursor_row; r++)
            screen_fill_line(&sb->lines[r], sb->cols, bg);
        erase_range(&sb->lines[sb->cursor_row], sb->cols,
                    0, sb->cursor_col, bg);
        break;
    case 2: /* entire screen */
        for (int r = 0; r < sb->rows; r++)
            screen_fill_line(&sb->lines[r], sb->cols, bg);
        break;
    case 3: /* erase scrollback */
        screen_clear_scrollback(sb);
        break;
    default:
        break;
    }
    sb->has_base_cell = false;
}

void screen_erase_line(ScreenBuffer *sb, int mode, uint32_t bg)
{
    if (!sb)
        return;

    TerminalLine *line = &sb->lines[sb->cursor_row];
    switch (mode) {
    case 0: /* cursor to end of line */
        erase_range(line, sb->cols, sb->cursor_col, sb->cols - 1, bg);
        line->wrapped = false;
        break;
    case 1: /* start of line to cursor (inclusive) */
        erase_range(line, sb->cols, 0, sb->cursor_col, bg);
        break;
    case 2: /* entire line */
        screen_fill_line(line, sb->cols, bg);
        break;
    default:
        break;
    }
    sb->has_base_cell = false;
}

void screen_erase_chars(ScreenBuffer *sb, int count, uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    int end = sb->cursor_col + count - 1;
    if (end >= sb->cols)
        end = sb->cols - 1;
    erase_range(&sb->lines[sb->cursor_row], sb->cols, sb->cursor_col, end, bg);
    sb->pending_wrap = false;
    sb->has_base_cell = false;
}

void screen_insert_chars(ScreenBuffer *sb, int count, uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    TerminalLine *line = &sb->lines[sb->cursor_row];
    int col = sb->cursor_col;
    int max_n = sb->cols - col;
    if (count > max_n)
        count = max_n;

    break_wide_at(line, sb->cols, col);

    if (col + count < sb->cols) {
        memmove(&line->cells[col + count], &line->cells[col],
                (size_t)(sb->cols - col - count) * sizeof(TerminalCell));
        /* If right edge cut a wide char, clear it. */
        if (line->cells[sb->cols - 1].width == 2)
            clear_cell_keep_bg(&line->cells[sb->cols - 1]);
    }

    TerminalCell empty = make_empty_cell(bg);
    for (int x = col; x < col + count; x++)
        line->cells[x] = empty;

    line->wrapped = false;
    line->dirty = true;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
}

void screen_delete_chars(ScreenBuffer *sb, int count, uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    TerminalLine *line = &sb->lines[sb->cursor_row];
    int col = sb->cursor_col;
    int max_n = sb->cols - col;
    if (count > max_n)
        count = max_n;

    break_wide_at(line, sb->cols, col);
    if (col + count < sb->cols)
        break_wide_at(line, sb->cols, col + count - 1);

    int remain = sb->cols - col - count;
    if (remain > 0) {
        memmove(&line->cells[col], &line->cells[col + count],
                (size_t)remain * sizeof(TerminalCell));
    }

    TerminalCell empty = make_empty_cell(bg);
    for (int x = sb->cols - count; x < sb->cols; x++)
        line->cells[x] = empty;

    line->wrapped = false;
    line->dirty = true;
    sb->pending_wrap = false;
    sb->has_base_cell = false;
}

void screen_insert_lines(ScreenBuffer *sb, int count, uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    if (sb->cursor_row < sb->scroll_top || sb->cursor_row > sb->scroll_bottom)
        return;
    screen_scroll_down(sb, sb->cursor_row, sb->scroll_bottom, count, bg);
    sb->pending_wrap = false;
    sb->has_base_cell = false;
}

void screen_delete_lines(ScreenBuffer *sb, int count, uint32_t bg)
{
    if (!sb || count <= 0)
        return;
    if (sb->cursor_row < sb->scroll_top || sb->cursor_row > sb->scroll_bottom)
        return;
    screen_scroll_up(sb, sb->cursor_row, sb->scroll_bottom, count, false, bg);
    sb->pending_wrap = false;
    sb->has_base_cell = false;
}

static void advance_wrap_line(ScreenBuffer *sb, bool save_to_scrollback, uint32_t erase_bg)
{
    sb->lines[sb->cursor_row].wrapped = true;
    sb->lines[sb->cursor_row].dirty = true;
    sb->cursor_col = 0;
    sb->pending_wrap = false;

    if (sb->cursor_row == sb->scroll_bottom) {
        screen_scroll_up(sb, sb->scroll_top, sb->scroll_bottom, 1,
                         save_to_scrollback, erase_bg);
    } else if (sb->cursor_row < sb->rows - 1) {
        sb->cursor_row++;
    }
}

static void attach_combining(ScreenBuffer *sb, uint32_t cp)
{
    if (!sb->has_base_cell)
        return;

    int base_col;
    if (sb->pending_wrap) {
        base_col = sb->cols - 1;
    } else if (sb->cursor_col > 0) {
        base_col = sb->cursor_col - 1;
    } else {
        return;
    }

    TerminalLine *line = &sb->lines[sb->cursor_row];
    if (base_col >= 0 && line->cells[base_col].width == 0 && base_col > 0)
        base_col--;

    if (base_col < 0 || base_col >= sb->cols)
        return;

    TerminalCell *base = &line->cells[base_col];
    if (base->codepoint == 0 || base->width == 0)
        return;

    if (base->combining[0] == 0) {
        base->combining[0] = cp;
        line->dirty = true;
    } else if (base->combining[1] == 0) {
        base->combining[1] = cp;
        line->dirty = true;
    }
    /* Marks beyond two are dropped. */
}

void screen_put_codepoint(ScreenBuffer *sb, uint32_t cp,
                          uint32_t fg, uint32_t bg, uint16_t attrs,
                          uint32_t ul_color, uint8_t ul_style,
                          uint16_t hyperlink_id,
                          bool auto_wrap, bool insert_mode,
                          bool save_to_scrollback, uint32_t erase_bg)
{
    if (!sb || sb->cols < 1 || sb->rows < 1)
        return;

    int w = terminal_char_width(cp);
    if (w < 0)
        return; /* Explicitly handle wcwidth() < 0; never cast to uint8_t */

    if (w == 0) {
        attach_combining(sb, cp);
        return;
    }

    if (w == 2 && sb->cols < 2)
        return; /* Wide char cannot fit on a 1-column screen */

    if (sb->pending_wrap && auto_wrap) {
        advance_wrap_line(sb, save_to_scrollback, erase_bg);
    } else if (sb->pending_wrap) {
        sb->pending_wrap = false;
    }

    /* Wide char at last column wraps under DECAWM. */
    if (w == 2 && sb->cursor_col == sb->cols - 1) {
        if (auto_wrap) {
            TerminalLine *cur = &sb->lines[sb->cursor_row];
            break_wide_at(cur, sb->cols, sb->cursor_col);
            cur->cells[sb->cursor_col] = make_empty_cell(erase_bg);
            advance_wrap_line(sb, save_to_scrollback, erase_bg);
        } else {
            return;
        }
    }

    TerminalLine *line = &sb->lines[sb->cursor_row];

    if (insert_mode)
        screen_insert_chars(sb, w, erase_bg);

    int col = sb->cursor_col;
    break_wide_at(line, sb->cols, col);
    if (w == 2)
        break_wide_at(line, sb->cols, col + 1);

    TerminalCell cell;
    cell.codepoint = cp;
    cell.combining[0] = 0;
    cell.combining[1] = 0;
    cell.foreground = fg;
    cell.background = bg;
    cell.underline_color = ul_color;
    cell.attributes = attrs;
    cell.hyperlink_id = hyperlink_id;
    cell.underline_style = ul_style;
    cell.width = (uint8_t)w;
    line->cells[col] = cell;

    if (w == 2) {
        TerminalCell cont = make_empty_cell(bg);
        cont.foreground = fg;
        cont.underline_color = ul_color;
        cont.attributes = attrs;
        cont.hyperlink_id = hyperlink_id;
        cont.underline_style = ul_style;
        cont.width = 0;
        line->cells[col + 1] = cont;
    }

    line->dirty = true;
    sb->has_base_cell = true;

    if (col + w >= sb->cols) {
        sb->cursor_col = sb->cols - 1;
        if (auto_wrap)
            sb->pending_wrap = true;
    } else {
        sb->cursor_col = col + w;
        sb->pending_wrap = false;
    }
}

const TerminalLine *screen_get_abs_line(const ScreenBuffer *sb, int abs_row)
{
    if (!sb || abs_row < 0)
        return NULL;
    if (abs_row < sb->sb_count) {
        int idx = (sb->sb_head + abs_row) % sb->sb_cap;
        if (!sb->sb_lines[idx].cells)
            return NULL;
        return &sb->sb_lines[idx];
    }
    int live = abs_row - sb->sb_count;
    if (live >= sb->rows)
        return NULL;
    return &sb->lines[live];
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static bool sb_reserve(StrBuf *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap)
        return true;
    size_t new_cap = b->cap ? b->cap * 2 : 128;
    while (new_cap < b->len + extra + 1) {
        if (new_cap > SIZE_MAX / 2)
            return false;
        new_cap *= 2;
    }
    char *p = realloc(b->data, new_cap);
    if (!p)
        return false;
    b->data = p;
    b->cap = new_cap;
    return true;
}

static bool sb_push_byte(StrBuf *b, char ch)
{
    if (!sb_reserve(b, 1))
        return false;
    b->data[b->len++] = ch;
    return true;
}

static bool sb_push_utf8(StrBuf *b, uint32_t cp)
{
    char tmp[4];
    size_t n = 0;

    if (cp <= 0x7Fu) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp <= 0x7FFu) {
        tmp[0] = (char)(0xC0u | (cp >> 6));
        tmp[1] = (char)(0x80u | (cp & 0x3Fu));
        n = 2;
    } else if (cp <= 0xFFFFu) {
        if (cp >= 0xD800u && cp <= 0xDFFFu)
            cp = 0xFFFDu;
        tmp[0] = (char)(0xE0u | (cp >> 12));
        tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[2] = (char)(0x80u | (cp & 0x3Fu));
        n = 3;
    } else if (cp <= 0x10FFFFu) {
        tmp[0] = (char)(0xF0u | (cp >> 18));
        tmp[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        tmp[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[3] = (char)(0x80u | (cp & 0x3Fu));
        n = 4;
    } else {
        cp = 0xFFFDu;
        tmp[0] = (char)0xEFu;
        tmp[1] = (char)0xBFu;
        tmp[2] = (char)0xBDu;
        n = 3;
    }

    if (!sb_reserve(b, n))
        return false;
    memcpy(b->data + b->len, tmp, n);
    b->len += n;
    return true;
}

char *screen_extract_text(const ScreenBuffer *sb,
                          int start_row, int start_col,
                          int end_row, int end_col)
{
    if (!sb || sb->rows < 1 || sb->cols < 1)
        return NULL;

    int total_rows = sb->sb_count + sb->rows;
    if (start_row < 0) start_row = 0;
    if (start_row >= total_rows) start_row = total_rows - 1;
    if (end_row < 0) end_row = 0;
    if (end_row >= total_rows) end_row = total_rows - 1;

    if (start_col < 0) start_col = 0;
    if (start_col >= sb->cols) start_col = sb->cols - 1;
    if (end_col < 0) end_col = 0;
    if (end_col >= sb->cols) end_col = sb->cols - 1;

    if (start_row > end_row || (start_row == end_row && start_col > end_col)) {
        int tr = start_row; start_row = end_row; end_row = tr;
        int tc = start_col; start_col = end_col; end_col = tc;
    }

    StrBuf out = {0};
    if (!sb_reserve(&out, 0))
        return NULL;

    for (int r = start_row; r <= end_row; r++) {
        const TerminalLine *line = screen_get_abs_line(sb, r);
        if (!line)
            continue;

        int c0 = (r == start_row) ? start_col : 0;
        int c1 = (r == end_row) ? end_col : (sb->cols - 1);

        /* Trim trailing empty (codepoint == 0) cells on this line segment. */
        int last = -1;
        for (int c = c1; c >= c0; c--) {
            if (line->cells[c].codepoint != 0) {
                last = c;
                break;
            }
        }

        for (int c = c0; c <= last; c++) {
            const TerminalCell *cell = &line->cells[c];
            if (cell->width == 0)
                continue; /* skip wide-char continuation cell */
            if (cell->codepoint == 0) {
                if (!sb_push_byte(&out, ' ')) {
                    free(out.data);
                    return NULL;
                }
            } else {
                if (!sb_push_utf8(&out, cell->codepoint)) {
                    free(out.data);
                    return NULL;
                }
                for (int k = 0; k < 2; k++) {
                    if (cell->combining[k] != 0) {
                        if (!sb_push_utf8(&out, cell->combining[k])) {
                            free(out.data);
                            return NULL;
                        }
                    }
                }
            }
        }

        if (r < end_row && !line->wrapped) {
            if (!sb_push_byte(&out, '\n')) {
                free(out.data);
                return NULL;
            }
        }
    }

    out.data[out.len] = '\0';
    return out.data;
}

static uint32_t fold_case_cp(uint32_t cp)
{
    if (cp >= 'A' && cp <= 'Z')
        return cp + ('a' - 'A');
    return cp;
}

size_t screen_search(const ScreenBuffer *sb,
                     const char *utf8_needle,
                     bool case_sensitive,
                     TerminalSearchMatch *out,
                     size_t max_matches)
{
    if (!sb || !utf8_needle || utf8_needle[0] == '\0' || sb->cols < 1 || sb->rows < 1)
        return 0;

    /* Decode UTF-8 needle into codepoints. */
    size_t nbytes = strlen(utf8_needle);
    uint32_t *needle = malloc((nbytes + 1) * sizeof(uint32_t));
    if (!needle)
        return 0;

    Utf8Decoder dec;
    utf8_decoder_reset(&dec);
    size_t nlen = 0;
    for (size_t i = 0; i < nbytes; i++) {
        uint32_t cp[2];
        size_t cnt = utf8_decoder_feed(&dec, (uint8_t)utf8_needle[i], cp);
        for (size_t k = 0; k < cnt; k++)
            needle[nlen++] = case_sensitive ? cp[k] : fold_case_cp(cp[k]);
    }
    uint32_t flushed;
    if (utf8_decoder_flush(&dec, &flushed) > 0)
        needle[nlen++] = case_sensitive ? flushed : fold_case_cp(flushed);

    if (nlen == 0) {
        free(needle);
        return 0;
    }

    int total_rows = sb->sb_count + sb->rows;
    size_t matches = 0;

    for (int r = 0; r < total_rows; r++) {
        const TerminalLine *line = screen_get_abs_line(sb, r);
        if (!line)
            continue;

        for (int c = 0; c < sb->cols; c++) {
            const TerminalCell *start = &line->cells[c];
            if (start->width == 0 || start->codepoint == 0)
                continue;
            uint32_t scp = start->codepoint;
            if (!case_sensitive)
                scp = fold_case_cp(scp);
            if (scp != needle[0])
                continue;

            int cur = c;
            size_t matched = 0;
            while (matched < nlen && cur < sb->cols) {
                const TerminalCell *cell = &line->cells[cur];
                if (cell->width == 0) {
                    cur++;
                    continue;
                }
                if (cell->codepoint == 0)
                    break;
                uint32_t ccp = cell->codepoint;
                if (!case_sensitive)
                    ccp = fold_case_cp(ccp);
                if (ccp != needle[matched])
                    break;
                matched++;
                cur += (cell->width == 2) ? 2 : 1;
            }
            if (matched == nlen) {
                if (out && matches < max_matches) {
                    out[matches].abs_row = r;
                    out[matches].col = c;
                    out[matches].len = cur - c;
                }
                matches++;
            }
        }
    }

    free(needle);
    return matches;
}
