/* The painted list of two-line rows: see rowlist.h.
 *
 * MIT licence (see LICENSE).
 */
#include "offsets.inc"
#include "stock.h"
#include "azlist.h"
#include "common.h"
#include "home.h"
#include "rowlist.h"
#include "search.h"

#define I(w, off) (*(int *)((char *)(w) + (off)))

rl_row_t *rl_add(rl_t *l, int ref) {
    rl_row_t *r;
    if (l->n >= l->max) return (rl_row_t *)0;
    r = &l->row[l->n++];
    r->title[0] = r->sub[0] = 0, r->ref = ref, r->bar = -1;
    return r;
}
void rl_pair(rl_t *l, int ref, const char *title, const char *sub) {
    rl_row_t *r = rl_add(l, ref);
    if (!r) return;
    snprintf(r->title, sizeof r->title, "%s", title), snprintf(r->sub, sizeof r->sub, "%s", sub);
}
int rl_off(rl_t *l) { return I(l->sv, SC_YOFF); }
void rl_scroll(rl_t *l, int off) { widget_set_prop_int(l->sv, "yoffset", off); }
void rl_layout(rl_t *l, int room, int end) {
    int h = l->n * SE_ROW_H + room;
    if (h < SE_LIST_H) h = SE_LIST_H;
    l->end = end;
    widget_resize(l->view, 320, h);
    widget_set_prop_int(l->sv, "virtual_h", h);
    if (rl_off(l) > h - SE_LIST_H) rl_scroll(l, h - SE_LIST_H);
    grid_drop(&l->g); /* the texts are cut anew */
    widget_invalidate_force(l->win, (void *)0);
}

static grid_tile_t *rl_tile(rl_t *l, int r) {
    int fresh;
    grid_tile_t *t = grid_tile(&l->g, r, 0, 0, &fresh);
    if (fresh) grid_set(t, l->row[r].title, l->row[r].sub, 0);
    return t;
}
static int rl_on_paint(void *ctx, void *e) {
    rl_t *l = ctx;
    void *canvas = e ? *(void **)((char *)e + EVENT_PAINT_CANVAS) : (void *)0;
    int off, r, r0, r1, pass, w = 320 - 2 * RL_X;
    if (!canvas || !l->win) return RET_OK;
    off = rl_off(l), r0 = off < 0 ? 0 : off / SE_ROW_H, r1 = (off + SE_LIST_H - 1) / SE_ROW_H;
    if (r1 > l->n - 1) r1 = l->n - 1;
    I(canvas, CANVAS_OY) += off;
    for (r = r0; r <= r1; ++r) {
        int y = r * SE_ROW_H - off, bar = l->row[r].bar;
        if (l->press == r + 1) az_fill_h(canvas, 0, y, y + SE_ROW_H - 1, 320, LIST_PRESS, l->end);
        az_fill_h(canvas, RL_X, y + SE_ROW_H - 1, y + SE_ROW_H, w, LIST_HAIR, l->end);
        if (bar >= 0) {
            az_fill_h(canvas, RL_X, y + SE_ROW_H - 4, y + SE_ROW_H - 1, w, RL_BAR_BG, l->end);
            az_fill_h(canvas, RL_X, y + SE_ROW_H - 4, y + SE_ROW_H - 1, w * (bar > 1000 ? 1000 : bar) / 1000, RL_BAR_FG,
                      l->end);
        }
    }
    for (pass = 0; pass < 2; ++pass) {
        widget_prepare_text_style(pass ? l->st_sub : l->st_title, canvas);
        for (r = r0; r <= r1; ++r)
            grid_text(canvas, rl_tile(l, r), pass, RL_X, r * SE_ROW_H - off + (pass ? LIST_SUB_Y : LIST_TITLE_Y), w,
                      pass ? LIST_SUB_H : LIST_TITLE_H, l->end);
    }
    I(canvas, CANVAS_OY) -= off;
    return RET_OK;
}
static int rl_at(rl_t *l, void *e, int *x, int *y) { /* the row under the pointer, -1 for none that can be tapped */
    int pt[2], r;
    pt[0] = I(e, PE_X), pt[1] = I(e, PE_Y);
    widget_to_local(l->view, pt);
    *x = pt[0], *y = pt[1];
    r = pt[1] >= 0 ? pt[1] / SE_ROW_H : -1;
    return r < l->n && r >= 0 && l->row[r].ref != -1 ? r : -1;
}
void rl_unpress(rl_t *l) {
    l->down = -1;
    if (l->press) l->press = 0, widget_invalidate_force(l->sv, (void *)0);
}
static int rl_on_down(void *ctx, void *e) {
    rl_t *l = ctx;
    l->down = e && l->win ? rl_at(l, e, &l->down_x, &l->down_y) : -1;
    if (l->down >= 0) l->press = l->down + 1, widget_invalidate_force(l->sv, (void *)0);
    return RET_OK;
}
static int rl_on_up(void *ctx, void *e) {
    rl_t *l = ctx;
    int x, y, r, a = l->down;
    if (!l->win) return RET_OK;
    rl_unpress(l);
    if (a < 0 || !e) return RET_OK;
    r = rl_at(l, e, &x, &y);
    x -= l->down_x, y -= l->down_y;
    if (r == a && x < SC_DRAG_PX && x > -SC_DRAG_PX && y < SC_DRAG_PX && y > -SC_DRAG_PX) l->tap(r);
    return RET_OK;
}
static int rl_on_abort(void *ctx, void *e) { /* it became a drag */
    rl_t *l = ctx;
    (void)e;
    if (l->win) rl_unpress(l);
    return RET_OK;
}

int rl_open(rl_t *l, void *win, const char *view, const char *sv, int max, void (*tap)(int r)) {
    memset(l, 0, sizeof *l);
    l->win = win, l->max = max, l->tap = tap, l->down = -1, l->end = SE_LIST_H;
    l->view = widget_lookup(win, view, 1), l->sv = widget_lookup(win, sv, 1);
    l->st_title = widget_lookup(win, "label_row_title", 1), l->st_sub = widget_lookup(win, "label_row_sub", 1);
    l->row = calloc((unsigned)max, sizeof *l->row);
    if (!l->view || !l->sv || !l->st_title || !l->st_sub || !l->row || !grid_init(&l->g, win, RL_TILES, 8, 0)) return 0;
    widget_on(l->view, EVT_POINTER_DOWN, rl_on_down, l);
    widget_on(l->view, EVT_POINTER_UP, rl_on_up, l);
    widget_on(l->view, EVT_POINTER_ABORT, rl_on_abort, l);
    widget_on(l->view, EVT_AFTER_PAINT, rl_on_paint, l);
    return 1;
}
void rl_free(rl_t *l) {
    grid_free(&l->g);
    free(l->row);
    memset(l, 0, sizeof *l);
}
