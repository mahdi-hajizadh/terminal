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

static TermPane *find_pane_id_subtree(TermLayoutNode *node, uint64_t pane_id)
{
    if (!node) {
        return NULL;
    }
    if (node->is_leaf) {
        return (node->pane && node->pane->id == pane_id) ? node->pane : NULL;
    }
    TermPane *found = find_pane_id_subtree(node->a, pane_id);
    if (found) {
        return found;
    }
    return find_pane_id_subtree(node->b, pane_id);
}

static bool subtree_has_running(const TermLayoutNode *node)
{
    if (!node) {
        return false;
    }
    if (node->is_leaf) {
        return node->pane && node->pane->term && terminal_command_running(node->pane->term);
    }
    return subtree_has_running(node->a) || subtree_has_running(node->b);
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

static bool hit_divider_subtree(TermLayoutNode *node,
                                int px,
                                int py,
                                TermLayoutNode **out_node,
                                bool *out_is_vertical)
{
    if (!node || node->is_leaf || !node->a || !node->b) {
        return false;
    }
    int grab = node->grab_half_px >= 6 ? node->grab_half_px : 6;
    if (node->split == TERM_SPLIT_VERTICAL) {
        int div_cx = node->a->rect.x + node->a->rect.w + node->gap_px / 2;
        if (abs(px - div_cx) <= grab && py >= node->rect.y && py < node->rect.y + node->rect.h) {
            if (out_node) *out_node = node;
            if (out_is_vertical) *out_is_vertical = true;
            return true;
        }
    } else if (node->split == TERM_SPLIT_HORIZONTAL) {
        int div_cy = node->a->rect.y + node->a->rect.h + node->gap_px / 2;
        if (abs(py - div_cy) <= grab && px >= node->rect.x && px < node->rect.x + node->rect.w) {
            if (out_node) *out_node = node;
            if (out_is_vertical) *out_is_vertical = false;
            return true;
        }
    }

    if (hit_divider_subtree(node->a, px, py, out_node, out_is_vertical)) {
        return true;
    }
    return hit_divider_subtree(node->b, px, py, out_node, out_is_vertical);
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
    tab->zoomed_pane = NULL;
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
    if (tab->zoomed_pane == pane || tab->pane_count <= 1) {
        tab->zoomed_pane = NULL;
    }

    if (destroy_cb) {
        destroy_cb(pane, user);
    }
    free(leaf);
    free(parent);
    return ws->tab_count > 0;
}

bool workspace_close_tab(TermWorkspace *ws,
                         int index,
                         TermPaneDestroyFn destroy_cb,
                         void *user)
{
    if (!ws || index < 0 || index >= ws->tab_count) {
        return ws && ws->tab_count > 0;
    }
    TermTab *tab = &ws->tabs[index];
    free_subtree(tab->root, destroy_cb, user);
    tab->root = NULL;
    tab->active_pane = NULL;
    tab->pane_count = 0;
    remove_tab_at(ws, index);
    return ws->tab_count > 0;
}

bool workspace_tab_has_running(const TermWorkspace *ws, int index)
{
    if (!ws || index < 0 || index >= ws->tab_count) {
        return false;
    }
    return subtree_has_running(ws->tabs[index].root);
}

bool workspace_move_tab(TermWorkspace *ws, int from_idx, int to_idx)
{
    if (!ws || ws->tab_count <= 1) {
        return false;
    }
    if (from_idx < 0 || from_idx >= ws->tab_count ||
        to_idx < 0 || to_idx >= ws->tab_count ||
        from_idx == to_idx) {
        return false;
    }

    TermTab moved = ws->tabs[from_idx];
    if (from_idx < to_idx) {
        for (int i = from_idx; i < to_idx; i++) {
            ws->tabs[i] = ws->tabs[i + 1];
        }
    } else {
        for (int i = from_idx; i > to_idx; i--) {
            ws->tabs[i] = ws->tabs[i - 1];
        }
    }
    ws->tabs[to_idx] = moved;

    if (ws->active_tab == from_idx) {
        ws->active_tab = to_idx;
    } else if (from_idx < ws->active_tab && ws->active_tab <= to_idx) {
        ws->active_tab--;
    } else if (to_idx <= ws->active_tab && ws->active_tab < from_idx) {
        ws->active_tab++;
    }
    return true;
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
            if (ws->tabs[i].zoomed_pane && ws->tabs[i].zoomed_pane != pane) {
                ws->tabs[i].zoomed_pane = NULL;
            }
            return;
        }
    }
}

bool workspace_toggle_zoom(TermWorkspace *ws)
{
    TermTab *tab = workspace_active_tab(ws);
    if (!tab || !tab->active_pane) {
        return false;
    }
    if (tab->zoomed_pane) {
        tab->zoomed_pane = NULL;
        return true;
    }
    if (tab->pane_count <= 1) {
        return false;
    }
    tab->zoomed_pane = tab->active_pane;
    return true;
}

bool workspace_is_zoomed(const TermWorkspace *ws)
{
    const TermTab *tab = workspace_active_tab_const(ws);
    return tab && tab->zoomed_pane != NULL && tab->pane_count > 1;
}

bool workspace_focus_direction(TermWorkspace *ws, int dx, int dy)
{
    TermTab *tab = workspace_active_tab(ws);
    if (!tab || tab->pane_count <= 1 || !tab->active_pane || tab->zoomed_pane) {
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
    if (tab->zoomed_pane && tab->pane_count > 1) {
        SDL_Rect r = tab->zoomed_pane->px_rect;
        if (px_x >= r.x && px_x < r.x + r.w && px_y >= r.y && px_y < r.y + r.h) {
            return tab->zoomed_pane;
        }
        return NULL;
    }
    return pane_at_subtree(tab->root, px_x, px_y);
}

TermPane *workspace_find_pane_by_id(TermWorkspace *ws, uint64_t pane_id)
{
    if (!ws || pane_id == 0) {
        return NULL;
    }
    for (int i = 0; i < ws->tab_count; i++) {
        TermPane *p = find_pane_id_subtree(ws->tabs[i].root, pane_id);
        if (p) {
            return p;
        }
    }
    return NULL;
}

bool layout_hit_divider(TermTab *tab,
                        int px,
                        int py,
                        TermLayoutNode **out_node,
                        bool *out_is_vertical)
{
    if (!tab || !tab->root || tab->pane_count <= 1 || tab->zoomed_pane) {
        return false;
    }
    return hit_divider_subtree(tab->root, px, py, out_node, out_is_vertical);
}

bool workspace_show_tab_pills(const TermWorkspace *ws,
                              const TerminalAppConfig *cfg)
{
    if (!ws || ws->tab_count <= 0) {
        return false;
    }
    int style = cfg ? cfg->tab_bar_style : TERM_TAB_BAR_AUTO;
    if (style == TERM_TAB_BAR_NEVER) {
        return false;
    }
    if (style == TERM_TAB_BAR_AUTO && ws->tab_count <= 1) {
        return false;
    }
    return true;
}

int workspace_tab_bar_height(const TermWorkspace *ws,
                             const TerminalAppConfig *cfg,
                             float display_scale)
{
    if (!ws || ws->tab_count <= 0) {
        return 0;
    }
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }
    if (cfg && cfg->integrated_titlebar) {
        int h = (int)lroundf((float)TERM_HEADER_BAR_LOGICAL_H * display_scale);
        return h < 28 ? 28 : h;
    }
    if (!workspace_show_tab_pills(ws, cfg)) {
        return 0;
    }
    int h = (int)lroundf((float)TERM_TAB_BAR_LOGICAL_H * display_scale);
    return h < 20 ? 20 : h;
}

void workspace_tab_bar_layout_ex(const TermWorkspace *ws,
                                 const TerminalAppConfig *cfg,
                                 int px_w,
                                 int tab_bar_h,
                                 float display_scale,
                                 TermTabBarLayout *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!ws || ws->tab_count <= 0 || tab_bar_h <= 0 || px_w <= 0) {
        return;
    }
    if (display_scale <= 0.0f) {
        display_scale = 1.0f;
    }

    out->tab_bar_h = tab_bar_h;

    if (cfg && cfg->integrated_titlebar) {
        out->integrated = true;

        /* Authentic Linux/GNOME layout:
         *   Left:  tabs (or '+' new-tab button when single tab)
         *   Right: monochrome Linux window controls: Minimize, Maximize, Close */
        int btn_sz = (int)lroundf(26.0f * display_scale);
        int max_btn = tab_bar_h - (int)lroundf(8.0f * display_scale);
        if (btn_sz > max_btn) btn_sz = max_btn;
        if (btn_sz < 18) btn_sz = 18;
        int btn_gap = (int)lroundf(6.0f * display_scale);
        if (btn_gap < 4) btn_gap = 4;
        int right_pad = (int)lroundf(10.0f * display_scale);
        int btn_y = (tab_bar_h - btn_sz) / 2;

        int close_x = px_w - right_pad - btn_sz;
        int max_x = close_x - btn_gap - btn_sz;
        int min_x = max_x - btn_gap - btn_sz;

        out->tl_rects[TERM_TL_MINIMIZE] = (SDL_Rect){ min_x, btn_y, btn_sz, btn_sz };
        out->tl_rects[TERM_TL_MAXIMIZE] = (SDL_Rect){ max_x, btn_y, btn_sz, btn_sz };
        out->tl_rects[TERM_TL_CLOSE]    = (SDL_Rect){ close_x, btn_y, btn_sz, btn_sz };

        int gpad = (int)lroundf(3.0f * display_scale);
        int gx = min_x - gpad;
        int gy = btn_y - gpad;
        if (gx < 0) gx = 0;
        if (gy < 0) gy = 0;
        int gx1 = close_x + btn_sz + gpad;
        int gy1 = btn_y + btn_sz + gpad;
        if (gx1 > px_w) gx1 = px_w;
        if (gy1 > tab_bar_h) gy1 = tab_bar_h;
        out->tl_group_rect = (SDL_Rect){ gx, gy, gx1 - gx, gy1 - gy };

        int left_pad = (int)lroundf(10.0f * display_scale);
        int right_bound = gx - (int)lroundf(12.0f * display_scale);

        int plus_sz = btn_sz;
        bool want_plus = (cfg->tab_bar_style != TERM_TAB_BAR_NEVER);

        if (workspace_show_tab_pills(ws, cfg) && right_bound > left_pad + 32) {
            int gap = (int)lroundf(6.0f * display_scale);
            if (gap < 4) gap = 4;
            int plus_reserve = want_plus ? (plus_sz + gap) : 0;
            int area_w = right_bound - left_pad - plus_reserve;
            if (area_w < 24) {
                area_w = right_bound - left_pad;
                want_plus = false;
            }
            int total_gap = gap * (ws->tab_count - 1);
            if (area_w - total_gap < ws->tab_count * 24) {
                gap = 2;
                total_gap = gap * (ws->tab_count - 1);
            }
            int avail = area_w - total_gap;
            if (avail < 1) avail = 1;
            int pill_w = avail / ws->tab_count;
            int max_pill_w = (int)lroundf(220.0f * display_scale);
            if (pill_w > max_pill_w) pill_w = max_pill_w;
            if (pill_w < 16) pill_w = 16;

            int pill_pad_y = (int)lroundf(5.0f * display_scale);
            if (pill_pad_y < 4) pill_pad_y = 4;
            int pill_h = tab_bar_h - 2 * pill_pad_y;
            if (pill_h < 16) pill_h = tab_bar_h - 4;

            int close_sz = (int)lroundf(16.0f * display_scale);
            if (close_sz > pill_h - 4) close_sz = pill_h - 4;
            if (close_sz < 10) close_sz = 10;
            int close_pad = (int)lroundf(6.0f * display_scale);
            if (close_pad < 3) close_pad = 3;
            int min_tab_for_close = (int)lroundf(54.0f * display_scale);

            out->tab_count = ws->tab_count;
            int last_right = left_pad;
            for (int i = 0; i < ws->tab_count && i < TERM_MAX_TABS; i++) {
                int tx = left_pad + i * (pill_w + gap);
                int tw = pill_w;
                if (tx + tw > left_pad + area_w) {
                    tw = (left_pad + area_w) - tx;
                }
                if (tw < 8) tw = 8;
                out->tab_rects[i] = (SDL_Rect){ tx, pill_pad_y, tw, pill_h };
                last_right = tx + tw;
                if (tw >= min_tab_for_close) {
                    out->close_rects[i] = (SDL_Rect){
                        tx + tw - close_pad - close_sz,
                        pill_pad_y + (pill_h - close_sz) / 2,
                        close_sz,
                        close_sz
                    };
                } else {
                    out->close_rects[i] = (SDL_Rect){ 0, 0, 0, 0 };
                }
            }
            if (want_plus && last_right + gap + plus_sz <= right_bound + 4) {
                out->plus_rect = (SDL_Rect){ last_right + gap, btn_y, plus_sz, plus_sz };
            }
        } else {
            out->tab_count = 0;
            int title_left = left_pad;
            if (want_plus && left_pad + plus_sz < right_bound - 16) {
                out->plus_rect = (SDL_Rect){ left_pad, btn_y, plus_sz, plus_sz };
                title_left = left_pad + plus_sz + (int)lroundf(10.0f * display_scale);
            }
            int tw = right_bound > title_left ? (right_bound - title_left) : 0;
            out->title_rect = (SDL_Rect){ title_left, 0, tw, tab_bar_h };
        }
        return;
    }

    out->tab_count = ws->tab_count;

    int plus_w = (int)lroundf(30.0f * display_scale);
    if (plus_w < tab_bar_h) {
        plus_w = tab_bar_h;
    }
    if (plus_w > px_w / 2) {
        plus_w = px_w / 2;
    }
    int tabs_w = px_w - plus_w;
    if (tabs_w < 1) {
        tabs_w = 1;
    }

    out->plus_rect = (SDL_Rect){ tabs_w, 0, px_w - tabs_w, tab_bar_h };

    int close_sz = (int)lroundf(16.0f * display_scale);
    int max_close = tab_bar_h - (int)lroundf(8.0f * display_scale);
    if (close_sz > max_close) {
        close_sz = max_close;
    }
    if (close_sz < 10) {
        close_sz = 10;
    }
    int close_pad = (int)lroundf(6.0f * display_scale);
    if (close_pad < 3) {
        close_pad = 3;
    }
    int min_tab_for_close = (int)lroundf(44.0f * display_scale);

    for (int i = 0; i < ws->tab_count && i < TERM_MAX_TABS; i++) {
        int tx0 = (int)(((long long)i * tabs_w) / ws->tab_count);
        int tx1 = (int)(((long long)(i + 1) * tabs_w) / ws->tab_count);
        int tw = tx1 - tx0;
        out->tab_rects[i] = (SDL_Rect){ tx0, 0, tw, tab_bar_h };
        if (tw >= min_tab_for_close) {
            out->close_rects[i] = (SDL_Rect){
                tx1 - close_pad - close_sz,
                (tab_bar_h - close_sz) / 2,
                close_sz,
                close_sz
            };
        } else {
            out->close_rects[i] = (SDL_Rect){ 0, 0, 0, 0 };
        }
    }
}

void workspace_tab_bar_layout(const TermWorkspace *ws,
                              int px_w,
                              int tab_bar_h,
                              float display_scale,
                              TermTabBarLayout *out)
{
    workspace_tab_bar_layout_ex(ws, NULL, px_w, tab_bar_h, display_scale, out);
}

int workspace_tab_at_pixel(const TermWorkspace *ws,
                           int px_w,
                           int tab_bar_h,
                           float display_scale,
                           int px_x,
                           int px_y)
{
    if (!ws || ws->tab_count <= 0 || tab_bar_h <= 0 || px_w <= 0) {
        return -1;
    }
    if (px_y < 0 || px_y >= tab_bar_h || px_x < 0 || px_x >= px_w) {
        return -1;
    }
    TermTabBarLayout lay;
    workspace_tab_bar_layout(ws, px_w, tab_bar_h, display_scale, &lay);
    for (int i = 0; i < lay.tab_count; i++) {
        SDL_Rect r = lay.tab_rects[i];
        if (px_x >= r.x && px_x < r.x + r.w && px_y >= r.y && px_y < r.y + r.h) {
            return i;
        }
    }
    return -1;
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
                           int grab_half_px,
                           const TermFont *font,
                           int pad_x_px,
                           int pad_y_px)
{
    if (!node) {
        return;
    }
    node->rect = rect;
    node->gap_px = gap_px;
    node->grab_half_px = grab_half_px;

    if (node->is_leaf) {
        if (node->pane) {
            node->pane->px_rect = rect;
            window_compute_grid_in_rect(rect, font, pad_x_px, pad_y_px,
                                        &node->pane->cols, &node->pane->rows);
        }
        return;
    }

    float ratio = node->ratio;
    if (ratio < 0.15f) {
        ratio = 0.15f;
    }
    if (ratio > 0.85f) {
        ratio = 0.85f;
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

    layout_subtree(node->a, ra, gap_px, grab_half_px, font, pad_x_px, pad_y_px);
    layout_subtree(node->b, rb, gap_px, grab_half_px, font, pad_x_px, pad_y_px);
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
    int tab_bar_h = workspace_tab_bar_height(ws, cfg, display_scale);
    int pad_x_px = (int)lroundf((float)(cfg ? cfg->padding_x : TERM_CFG_DEFAULT_PADDING_X) * display_scale);
    int pad_y_px = (int)lroundf((float)(cfg ? cfg->padding_y : TERM_CFG_DEFAULT_PADDING_Y) * display_scale);
    int bw = (int)roundf(display_scale);
    if (bw < 1) {
        bw = 1;
    }
    int gap_px = 2 * bw;
    int grab_half_px = (int)lroundf(6.0f * display_scale);
    if (grab_half_px < 6) {
        grab_half_px = 6;
    }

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
        layout_subtree(tab->root, body, gap_px, grab_half_px, font, pad_x_px, pad_y_px);
        if (tab->zoomed_pane) {
            if (tab->pane_count <= 1) {
                tab->zoomed_pane = NULL;
            } else {
                SDL_Rect zbody = { 0, body_y, body_w, body_h };
                tab->zoomed_pane->px_rect = zbody;
                window_compute_grid_in_rect(zbody, font, pad_x_px, pad_y_px,
                                            &tab->zoomed_pane->cols, &tab->zoomed_pane->rows);
            }
        }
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

/* --------------------------------------------------------------------------
 * Context menu shared geometry helpers
 * -------------------------------------------------------------------------- */

static bool menu_has_separator_before(int index)
{
    return index == 2 || index == 6 || index == 10;
}

SDL_Rect context_menu_item_rect(const TermContextMenu *menu, int index)
{
    SDL_Rect empty = { 0, 0, 0, 0 };
    if (!menu || index < 0 || index >= TERM_CTX_MENU_COUNT) {
        return empty;
    }
    int y = menu->y_px + menu->pad_y_px;
    for (int i = 0; i <= index; i++) {
        if (menu_has_separator_before(i)) {
            y += menu->sep_h_px;
        }
        if (i < index) {
            y += menu->item_h_px;
        }
    }
    return (SDL_Rect){ menu->x_px, y, menu->width_px, menu->item_h_px };
}

int context_menu_hit_test(const TermContextMenu *menu, int px_x, int px_y)
{
    if (!menu || !menu->open) {
        return -1;
    }
    for (int i = 0; i < TERM_CTX_MENU_COUNT; i++) {
        SDL_Rect r = context_menu_item_rect(menu, i);
        if (px_x >= r.x && px_x < r.x + r.w && px_y >= r.y && px_y < r.y + r.h) {
            return i;
        }
    }
    return -1;
}
