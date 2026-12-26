#include "terminal/frontend.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static TermLayoutNode *first_leaf(TermLayoutNode *node)
{
    if (!node) {
        return NULL;
    }
    while (!node->is_leaf) {
        if (node->a) {
            node = node->a;
        } else if (node->b) {
            node = node->b;
        } else {
            return NULL;
        }
    }
    return node;
}

static TermLayoutNode *find_leaf(TermLayoutNode *node, const TermPane *pane)
{
    if (!node || !pane) {
        return NULL;
    }
    if (node->is_leaf) {
        return (node->pane == pane) ? node : NULL;
    }
    TermLayoutNode *found = find_leaf(node->a, pane);
    if (found) {
        return found;
    }
    return find_leaf(node->b, pane);
}

static void free_subtree(TermLayoutNode *node, TermPaneDestroyFn destroy_cb, void *user)
{
    if (!node) {
        return;
    }
    if (node->is_leaf) {
        if (node->pane && destroy_cb) {
            destroy_cb(node->pane, user);
        }
    } else {
        free_subtree(node->a, destroy_cb, user);
        free_subtree(node->b, destroy_cb, user);
    }
    free(node);
}

static void collect_subtree(TermLayoutNode *node, TermPane **out, size_t max_count, size_t *count)
{
    if (!node || *count >= max_count) {
        return;
    }
    if (node->is_leaf) {
        if (node->pane) {
            out[(*count)++] = node->pane;
        }
        return;
    }
    collect_subtree(node->a, out, max_count, count);
    collect_subtree(node->b, out, max_count, count);
}

static void visit_subtree(TermLayoutNode *node, TermPaneVisitFn fn, void *user)
{
    if (!node || !fn) {
        return;
    }
    if (node->is_leaf) {
        if (node->pane) {
            fn(node->pane, user);
        }
        return;
    }
    visit_subtree(node->a, fn, user);
    visit_subtree(node->b, fn, user);
}

static TermPane *pane_at_subtree(TermLayoutNode *node, int px_x, int px_y)
{
    if (!node) {
        return NULL;
    }
    if (node->is_leaf) {
        if (!node->pane) {
            return NULL;
        }
        SDL_Rect r = node->pane->px_rect;
        if (px_x >= r.x && px_x < r.x + r.w && px_y >= r.y && px_y < r.y + r.h) {
            return node->pane;
        }
        return NULL;
    }
    TermPane *hit = pane_at_subtree(node->a, px_x, px_y);
    if (hit) {
        return hit;
    }
    return pane_at_subtree(node->b, px_x, px_y);
}

void workspace_init(TermWorkspace *ws)
{
    memset(ws, 0, sizeof(*ws));
    ws->next_pane_id = 1;
}

TermTab *workspace_active_tab(TermWorkspace *ws)
{
    if (!ws || ws->tab_count <= 0) {
        return NULL;
    }
    if (ws->active_tab < 0 || ws->active_tab >= ws->tab_count) {
        ws->active_tab = 0;
    }
    return &ws->tabs[ws->active_tab];
}

const TermTab *workspace_active_tab_const(const TermWorkspace *ws)
{
    if (!ws || ws->tab_count <= 0) {
        return NULL;
    }
    int idx = ws->active_tab;
    if (idx < 0 || idx >= ws->tab_count) {
        idx = 0;
    }
    return &ws->tabs[idx];
}

TermPane *workspace_active_pane(TermWorkspace *ws)
{
    TermTab *tab = workspace_active_tab(ws);
    return tab ? tab->active_pane : NULL;
}

int workspace_total_panes(const TermWorkspace *ws)
{
    if (!ws) {
        return 0;
    }
    int total = 0;
    for (int i = 0; i < ws->tab_count; i++) {
        total += ws->tabs[i].pane_count;
    }
    return total;
}

TermPane *workspace_add_tab(TermWorkspace *ws, TermPane *pane)
{
    if (!ws || !pane || ws->tab_count >= TERM_MAX_TABS) {
        return NULL;
    }
    TermLayoutNode *leaf = calloc(1, sizeof(*leaf));
    if (!leaf) {
        return NULL;
    }
    pane->id = ws->next_pane_id++;
    leaf->is_leaf = true;
    leaf->pane = pane;

    int idx = ws->tab_count++;
    ws->tabs[idx].root = leaf;
    ws->tabs[idx].active_pane = pane;
    ws->tabs[idx].pane_count = 1;
    ws->active_tab = idx;
    return pane;
}

TermPane *workspace_split_active(TermWorkspace *ws, TermSplitDir dir, TermPane *new_pane)
{
    if (!ws || !new_pane || (dir != TERM_SPLIT_VERTICAL && dir != TERM_SPLIT_HORIZONTAL)) {
        return NULL;
    }
    TermTab *tab = workspace_active_tab(ws);
    if (!tab || !tab->root || !tab->active_pane) {
        return NULL;
    }
    if (workspace_total_panes(ws) >= TERM_MAX_TOTAL_PANES) {
        return NULL;
    }
    TermLayoutNode *target = find_leaf(tab->root, tab->active_pane);
    if (!target) {
        return NULL;
    }

    TermLayoutNode *old_leaf = calloc(1, sizeof(*old_leaf));
    TermLayoutNode *new_leaf = calloc(1, sizeof(*new_leaf));
    if (!old_leaf || !new_leaf) {
        free(old_leaf);
        free(new_leaf);
        return NULL;
    }

    new_pane->id = ws->next_pane_id++;

    old_leaf->is_leaf = true;
    old_leaf->pane = target->pane;
    old_leaf->parent = target;

    new_leaf->is_leaf = true;
    new_leaf->pane = new_pane;
    new_leaf->parent = target;

    target->is_leaf = false;
    target->pane = NULL;
    target->split = dir;
    target->ratio = 0.5f;
    target->a = old_leaf;
    target->b = new_leaf;

    tab->pane_count++;
    tab->active_pane = new_pane;
    return new_pane;
}

static void remove_tab_at(TermWorkspace *ws, int idx)
{
    if (!ws || idx < 0 || idx >= ws->tab_count) {
        return;
    }
    for (int i = idx; i + 1 < ws->tab_count; i++) {
        ws->tabs[i] = ws->tabs[i + 1];
    }
    ws->tab_count--;
    memset(&ws->tabs[ws->tab_count], 0, sizeof(TermTab));
    if (ws->tab_count == 0) {
        ws->active_tab = 0;
    } else if (ws->active_tab >= ws->tab_count) {
        ws->active_tab = ws->tab_count - 1;
    } else if (ws->active_tab > idx) {
        ws->active_tab--;
    }
}

bool workspace_close_pane(TermWorkspace *ws,
                          TermPane *pane,
                          TermPaneDestroyFn destroy_cb,
                          void *user)
{
    if (!ws || !pane) {
        return ws && ws->tab_count > 0;
    }

    int tab_idx = -1;
    TermLayoutNode *leaf = NULL;
    for (int i = 0; i < ws->tab_count; i++) {
        leaf = find_leaf(ws->tabs[i].root, pane);
        if (leaf) {
            tab_idx = i;
            break;
        }
    }
    if (tab_idx < 0 || !leaf) {
        return ws->tab_count > 0;
    }

    TermTab *tab = &ws->tabs[tab_idx];
    if (!leaf->parent) {
        /* Last pane in tab -> remove tab */
        if (destroy_cb) {
            destroy_cb(pane, user);
        }
        free(leaf);
        tab->root = NULL;
        tab->active_pane = NULL;
        tab->pane_count = 0;
        remove_tab_at(ws, tab_idx);
        return ws->tab_count > 0;
    }

    TermLayoutNode *parent = leaf->parent;
    TermLayoutNode *sibling = (parent->a == leaf) ? parent->b : parent->a;
    TermLayoutNode *grand = parent->parent;

    sibling->parent = grand;
    if (grand) {
        if (grand->a == parent) {
            grand->a = sibling;
        } else {
            grand->b = sibling;
        }
    } else {
        tab->root = sibling;
    }

    if (tab->active_pane == pane) {
        TermLayoutNode *next_leaf = first_leaf(sibling);
        tab->active_pane = next_leaf ? next_leaf->pane : NULL;
    }
    tab->pane_count--;

    if (destroy_cb) {
        destroy_cb(pane, user);
    }
    free(leaf);
    free(parent);
    return ws->tab_count > 0;
}

void workspace_select_tab(TermWorkspace *ws, int index)
{
    if (!ws || ws->tab_count <= 0) {
        return;
    }
    if (index >= 0 && index < ws->tab_count) {
        ws->active_tab = index;
    }
}

void workspace_cycle_tab(TermWorkspace *ws, int delta)
{
    if (!ws || ws->tab_count <= 1) {
        return;
    }
    int next = (ws->active_tab + delta) % ws->tab_count;
    if (next < 0) {
        next += ws->tab_count;
    }
    ws->active_tab = next;
}

void workspace_focus_pane(TermWorkspace *ws, TermPane *pane)
{
    if (!ws || !pane) {
        return;
    }
    for (int i = 0; i < ws->tab_count; i++) {
        if (find_leaf(ws->tabs[i].root, pane)) {
            ws->active_tab = i;
            ws->tabs[i].active_pane = pane;
            return;
        }
    }
}

bool workspace_focus_direction(TermWorkspace *ws, int dx, int dy)
{
    TermTab *tab = workspace_active_tab(ws);
    if (!tab || tab->pane_count <= 1 || !tab->active_pane) {
        return false;
    }

    TermPane *panes[TERM_MAX_TOTAL_PANES];
    size_t count = 0;
    collect_subtree(tab->root, panes, TERM_MAX_TOTAL_PANES, &count);

    SDL_Rect cur = tab->active_pane->px_rect;
    int cur_cx = cur.x + cur.w / 2;
    int cur_cy = cur.y + cur.h / 2;

    TermPane *best = NULL;
    int best_score = INT_MAX;

    for (size_t i = 0; i < count; i++) {
        TermPane *cand = panes[i];
        if (cand == tab->active_pane) {
            continue;
        }
        SDL_Rect r = cand->px_rect;
        int cx = r.x + r.w / 2;
        int cy = r.y + r.h / 2;

        int primary = 0;
        int secondary = 0;
        bool valid = false;

        if (dx < 0 && r.x + r.w <= cur.x + 8 && cx < cur_cx) {
            primary = cur_cx - cx;
            secondary = abs(cy - cur_cy);
            valid = true;
        } else if (dx > 0 && r.x >= cur.x + cur.w - 8 && cx > cur_cx) {
            primary = cx - cur_cx;
            secondary = abs(cy - cur_cy);
            valid = true;
        } else if (dy < 0 && r.y + r.h <= cur.y + 8 && cy < cur_cy) {
            primary = cur_cy - cy;
            secondary = abs(cx - cur_cx);
            valid = true;
        } else if (dy > 0 && r.y >= cur.y + cur.h - 8 && cy > cur_cy) {
            primary = cy - cur_cy;
            secondary = abs(cx - cur_cx);
            valid = true;
        }

        if (valid) {
            int score = primary + secondary * 2;
            if (score < best_score) {
                best_score = score;
                best = cand;
            }
        }
    }

    if (best) {
        tab->active_pane = best;
        return true;
    }
    return false;
}

TermPane *workspace_pane_at_pixel(TermWorkspace *ws, int px_x, int px_y)
{
    TermTab *tab = workspace_active_tab(ws);
    if (!tab || !tab->root) {
        return NULL;
    }
    return pane_at_subtree(tab->root, px_x, px_y);
}

int workspace_tab_bar_height(const TermWorkspace *ws, float display_scale)
{
    if (!ws || ws->tab_count <= 1) {
        return 0;
    }
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    int h = (int)lroundf((float)TERM_TAB_BAR_LOGICAL_H * display_scale);
    return h < 20 ? 20 : h;
}

int workspace_tab_at_pixel(const TermWorkspace *ws, int px_w, int tab_bar_h, int px_x, int px_y)
{
    if (!ws || ws->tab_count <= 1 || tab_bar_h <= 0 || px_w <= 0) {
        return -1;
    }
    if (px_y < 0 || px_y >= tab_bar_h || px_x < 0 || px_x >= px_w) {
        return -1;
    }
    int idx = (px_x * ws->tab_count) / px_w;
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= ws->tab_count) {
        idx = ws->tab_count - 1;
    }
    return idx;
}

const char *workspace_tab_title(const TermWorkspace *ws, int index, char *fallback, size_t cap)
{
    if (!ws || index < 0 || index >= ws->tab_count) {
        return "terminal";
    }
    const TermTab *tab = &ws->tabs[index];
    if (tab->active_pane && tab->active_pane->title[0] != '\0') {
        return tab->active_pane->title;
    }
    if (fallback && cap > 0) {
        snprintf(fallback, cap, "Tab %d", index + 1);
        return fallback;
    }
    return "Tab";
}

static void layout_subtree(TermLayoutNode *node,
                           SDL_Rect rect,
                           int gap_px,
                           const TermFont *font,
                           int pad_x_px,
                           int pad_y_px)
{
    if (!node) {
        return;
    }
    if (node->is_leaf) {
        if (node->pane) {
            node->pane->px_rect = rect;
            window_compute_grid_in_rect(rect, font, pad_x_px, pad_y_px,
                                        &node->pane->cols, &node->pane->rows);
        }
        return;
    }

    float ratio = node->ratio;
    if (ratio < 0.1f) {
        ratio = 0.1f;
    }
    if (ratio > 0.9f) {
        ratio = 0.9f;
    }

    SDL_Rect ra = rect;
    SDL_Rect rb = rect;
    if (node->split == TERM_SPLIT_VERTICAL) {
        int usable = rect.w - gap_px;
        if (usable < 2) {
            usable = 2;
        }
        int wa = (int)lroundf((float)usable * ratio);
        if (wa < 1) {
            wa = 1;
        }
        if (wa >= usable) {
            wa = usable - 1;
        }
        ra.w = wa;
        rb.x = rect.x + wa + gap_px;
        rb.w = rect.w - wa - gap_px;
    } else {
        int usable = rect.h - gap_px;
        if (usable < 2) {
            usable = 2;
        }
        int ha = (int)lroundf((float)usable * ratio);
        if (ha < 1) {
            ha = 1;
        }
        if (ha >= usable) {
            ha = usable - 1;
        }
        ra.h = ha;
        rb.y = rect.y + ha + gap_px;
        rb.h = rect.h - ha - gap_px;
    }

    layout_subtree(node->a, ra, gap_px, font, pad_x_px, pad_y_px);
    layout_subtree(node->b, rb, gap_px, font, pad_x_px, pad_y_px);
}

void workspace_compute_layout(TermWorkspace *ws,
                              const TermFont *font,
                              const TerminalAppConfig *cfg,
                              int win_px_w,
                              int win_px_h,
                              float display_scale)
{
    if (!ws) {
        return;
    }
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    int tab_bar_h = workspace_tab_bar_height(ws, display_scale);
    int pad_x_px = (int)lroundf((float)(cfg ? cfg->padding_x : TERM_CFG_DEFAULT_PADDING_X) * display_scale);
    int pad_y_px = (int)lroundf((float)(cfg ? cfg->padding_y : TERM_CFG_DEFAULT_PADDING_Y) * display_scale);
    int bw = (int)roundf(display_scale);
    if (bw < 1) {
        bw = 1;
    }
    int gap_px = 2 * bw;

    int body_y = tab_bar_h;
    int body_h = win_px_h - tab_bar_h;
    if (body_h < 1) {
        body_h = 1;
    }
    int body_w = win_px_w > 0 ? win_px_w : 1;

    for (int i = 0; i < ws->tab_count; i++) {
        TermTab *tab = &ws->tabs[i];
        int outer_border = (tab->pane_count > 1) ? gap_px : 0;
        SDL_Rect body = {
            outer_border,
            body_y + outer_border,
            body_w - 2 * outer_border,
            body_h - 2 * outer_border
        };
        if (body.w < 1) {
            body.w = 1;
        }
        if (body.h < 1) {
            body.h = 1;
        }
        layout_subtree(tab->root, body, gap_px, font, pad_x_px, pad_y_px);
    }
}

size_t workspace_collect_panes(TermWorkspace *ws, TermPane **out, size_t max_count)
{
    if (!ws || !out || max_count == 0) {
        return 0;
    }
    size_t count = 0;
    for (int i = 0; i < ws->tab_count && count < max_count; i++) {
        collect_subtree(ws->tabs[i].root, out, max_count, &count);
    }
    return count;
}

void workspace_foreach_pane(TermWorkspace *ws, TermPaneVisitFn fn, void *user)
{
    if (!ws || !fn) {
        return;
    }
    for (int i = 0; i < ws->tab_count; i++) {
        visit_subtree(ws->tabs[i].root, fn, user);
    }
}

void workspace_destroy(TermWorkspace *ws, TermPaneDestroyFn destroy_cb, void *user)
{
    if (!ws) {
        return;
    }
    for (int i = 0; i < ws->tab_count; i++) {
        free_subtree(ws->tabs[i].root, destroy_cb, user);
        ws->tabs[i].root = NULL;
        ws->tabs[i].active_pane = NULL;
        ws->tabs[i].pane_count = 0;
    }
    ws->tab_count = 0;
    ws->active_tab = 0;
}
