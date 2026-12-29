/* A list of two-line rows painted into one content view, with taps: the Soulseek and Fix Artists pages' (docs/modules/soulseek.md "The page").
 *
 * MIT licence (see LICENSE).
 *
 * The asset is tools/pod_ui.py build_rowlist_page: a stock list_view > scroll_view that holds the view, and the two hidden labels whose text styles paint the rows.
 */
#pragma once
#include "grid.h"

#define RL_X 16
#define RL_TILES 16
#define RL_BAR_BG 0xff3a3838u
#define RL_BAR_FG 0xffffffffu
/* The page's other parts, read by tools/pod_ui.py too. */
#define RL_PILL_Y 400
#define RL_PILL_H 40
#define RL_PILL_W 140
#define RL_FOOT 68 /* air under the rows where the pills are */

typedef struct {
    char title[120], sub[120];
    int ref; /* the caller's; -1: not to be tapped */
    int bar; /* 0..1000: the progress line; -1 none */
} rl_row_t;

typedef struct {
    void *win, *sv, *view, *st_title, *st_sub;
    grid_t g;
    rl_row_t *row;
    int n, max;
    int end; /* rows are painted down to this y */
    int down, down_x, down_y, press;
    void (*tap)(int r);
} rl_t;

int rl_open(rl_t *l, void *win, const char *view, const char *sv, int max,
            void (*tap)(int r)); /* 0: an asset that is not ours, or no memory; rl_free all the same */
void rl_free(rl_t *l);
rl_row_t *rl_add(rl_t *l, int ref); /* an empty row; NULL: full */
void rl_pair(rl_t *l, int ref, const char *title, const char *sub);
void rl_layout(rl_t *l, int room,
               int end); /* after the rows changed: the content's height with room under it, painted anew */
int rl_off(rl_t *l); /* the scroll offset */
void rl_scroll(rl_t *l, int off);
void rl_unpress(rl_t *l);
