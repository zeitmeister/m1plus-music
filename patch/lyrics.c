/* M1+ Music Now Playing, the lyrics page: our own line layout over the stock lyric loader.
 *
 * Copyright (c) 2026 Xin. MIT licence (see LICENSE). The look and motion are inspired by amll-dev/applemusic-like-lyrics (the current line anchored
 * above the middle, the other lines fading with their distance, each line starting its move a little after the one before it and settling with a
 * small overshoot), without its blur: the X2000 draws on the CPU.
 *
 * No hook of its own: patch/nowplaying.c's page timer (np_work) calls ly_tick, np_start ly_start, np_stop ly_stop. The stock page still loads
 * and parses the lyrics (online_loadexlyric, the local .lrc reader) and still builds one row per line in the list scroll_lrc (a child
 * of view_lrc), each with the int property "lrc_time" (the line's time, the same unit get_playtime counts in: stock compares them directly)
 * and the text. We read exactly that, so the local and the online source are the same to us, and show the lines in np_lyrics, a
 * scroll_view of the asset (it clips its children; neither axis slidable: it only receives the touches, listeners below) holding a pool of
 * LY_POOL labels made here. The stock list view_lrc is hidden (visible=false and sensitive=false, re-checked every tick); its widgets keep
 * their names and stock keeps filling and scrolling them. label_lyricmsg ("No lyrics") stays stock's.
 *
 * Layout: line i has LY_LINE_H pixels a text row (1..LY_LINES_MAX rows, estimated from the line's measured width) and LY_GAP below.
 * The anchored line's top sits at LY_ANCHOR (0.35 of the view) plus `man`, the manual scroll; the other lines follow from it up and down.
 * Opacity by distance from the current line: 1.0, 0.45, 0.32, 0.24, 0.18 (ly_opacity) times an edge factor that takes a line to 0 over the last LY_FADE px at the top and bottom
 * of the view (ly_edge); while the user has scrolled, every other line is LY_BROWSE_OP. Every line is white; the current one is only the most opaque. Face: a line of
 * Latin, Greek and Cyrillic only is drawn in the bold font file lyrics.ttf (style np_lyric_style), any other in the default font (np_lyric_cjk_style): AWTK picks a glyph from one font.
 *
 * Motion: when the anchored line changes by D pixels every line keeps its place on the screen and gets an offset of D that a damped spring
 * (ly_spring: a 65 entry table of 1024 x e^(-zt)(cos + sin), z 0.72, a few percent of overshoot, LY_SPRING_MS long) brings to 0, each line
 * starting LY_DELAY_MS later than the one before (the step shrinking by 20/21 a line, lines above the one before the current start at once).
 * The offsets are per label slot (o0, ts): a new move adds D to what each line still has. One LY_FRAME_MS timer exists while any line moves and ends
 * itself. A move of more than LY_SNAP_LINES lines jumps.
 *
 * Touch (listeners on np_lyrics; nothing is grabbed or stopped, so the slide view and the window manager see every event as on any page): a
 * vertical drag of LY_TAP_PX or more scrolls the lines with the finger (a sideways one is the slide view's); LY_IDLE_MS after the last touch (checked by
 * the 500 ms page tick) the lines move back to the current one with the same motion; a tap (less than LY_TAP_PX, not within LY_COAST_MS of a move that
 * started) on a line seeks the player to that line's lrc_time with the stock seek_time (the call the Now Playing slider makes) and moves the lines there.
 *
 * Interlude dots (stage 4): for a first line at LY_DOT_MIN_S seconds or later, three images (np_dot) at the anchor row fill dim to full by thirds of the intro, breathe and fade
 * out before the first line; the lines sit LY_DOT_PAD lower meanwhile (ly.pad). get_playtime counts whole seconds, so ly_clock interpolates a position in ms with time_now_ms.
 * One LY_DOT_MS timer (ly_dframe) exists while they show and the player plays; the page tick polls the same (ly_poll) and starts it. Docs: Interlude dots.
 *
 * Only the lines that touch the view are laid out (the label of line i is slot i % LY_POOL, a window of LY_POOL lines round the anchor); a label is
 * touched only when its line, style, opacity, size or position changed. Every failure leaves the stock list showing.
 *
 * Plain lyrics: stock's .lrc reader keeps only timed lines, so an untimed .lrc (LRCLIB's plain lyrics, saved by Find Cover & Lyrics) gives no rows and stock shows "No
 * lyrics". While stock has no rows the playing track's .lrc (or .LRC) is read once per track (ly_plain_load: at most LY_PLAIN_CAP bytes), and when it has no time tag at all
 * its lines take the stock rows' place (ly.plain; ly_time is then never reached, so no line is current): every line at full opacity, a free vertical scroll with no return
 * to a current line, no seek and no dots. label_lyricmsg is hidden meanwhile and given back as stock left it. Stock rows always win: they replace the plain lines.
 */
#include "offsets.inc"
#include "stock.h"
#include "home.h"
#include "lyrics.h"
#include "covercache.h"

#define LY_PLAIN_CAP 49152u /* an untimed .lrc read: the bytes kept (the size Find Cover & Lyrics saves at most) */

static struct {
    void *win, *src, *view, *box,
        *probe; /* the window, scroll_lrc (stock rows), view_lrc (stock list), np_lyrics (ours), the measuring label */
    void *lab[LY_POOL];
    int line[LY_POOL]; /* the line each label shows, -1 none */
    int mv[LY_POOL]; /* the line whose motion o0 / ts describe, -1 none */
    short y[LY_POOL]; /* where the label was last put (box coordinates) */
    short o0[LY_POOL]; /* the offset (px) the line's spring starts from ... */
    unsigned ts[LY_POOL]; /* ... at this time (time_now_ms; later than the move when the line is delayed) */
    unsigned char op[LY_POOL], sel[LY_POOL], vis[LY_POOL],
        rows[LY_POOL]; /* opacity, face (style: 0 bold Latin, 1 default font), visibility, height in rows */
    unsigned char pface; /* the face the probe measures in */
    unsigned sig; /* what the stock rows were when we last read them */
    int n; /* the rows, at most LY_MAX */
    int cur; /* the highlighted line, -1 before the first */
    int base; /* the line anchored at LY_ANCHOR + man */
    int man; /* the manual scroll: where the anchored line's top is, from LY_ANCHOR (px) */
    int gd, gcur; /* the latest move: its distance and its target line (a line new to a slot moves with it) */
    unsigned gt; /* and when it started */
    unsigned timer; /* the animation timer, 0 none */
    int dirty; /* the layout must be redone */
    int browse; /* the user has scrolled: the lines do not follow the song until LY_IDLE_MS after the last touch */
    int hold; /* a tap seeked: the tick does not move the lines until the player has caught up */
    unsigned hold_until, touch_at;
    int down, moved, tapok, sx, sy, ly; /* the touch: down, scrolling, tap allowed, where it began, the last y */
    /* The interlude dots: three images, their opacity (the group's, before the edge factor) and visibility; pad is how far the lines sit below the anchor
     * while they show; est is the player's position in ms (get_playtime counts whole seconds), interpolated by the monotonic clock. */
    void *dot[3];
    unsigned char dop[3], dvis[3], dlast[3];
    short dy;
    int pad, fresh, ck_ok, ck_pos, ck_pl, est;
    unsigned ck_t, dtimer;
    unsigned char ht[LY_MAX]; /* rows of each line, 0 not measured yet */
    unsigned char fc[LY_MAX]; /* face of each measured line */
    /* Plain lyrics (an untimed .lrc): the lines, NUL-separated in ptxt (heap), line i at ptxt + poff[i]; phash the track whose .lrc was looked at (0: look again);
     * msg is label_lyricmsg, hidden while the plain lines show, msgvis what to give it back. */
    int plain, msgvis;
    char *ptxt;
    unsigned poff[LY_MAX];
    unsigned phash;
    void *msg;
} ly __attribute__((section(".scratch")));

/* The damped spring, 1024 x g(t) every 10 ms, g = e^(-zeta wn t) (cos wd t + zeta / sqrt(1 - zeta^2) sin wd t), zeta 0.72, wn 12 /s, wd = wn sqrt(1 - zeta^2):
 * 1 at 0, -0.038 at 380 ms (the overshoot), -0.001 at 640 ms. test/pod/lyrics.py computes the same numbers. */
static const short ly_tab[LY_SPRING_MS / 10 + 1] = {
    1024, 1017, 998, 968, 931, 887, 838, 786, 732, 677, 622, 567, 513, 461, 412, 364, 320, 278, 239, 203, 171, 141,
    114,  90,   68,  49,  32,  18,  6,   -5,  -14, -21, -27, -31, -34, -37, -38, -39, -39, -39, -38, -37, -35, -34,
    -32,  -30,  -28, -25, -23, -21, -19, -17, -15, -14, -12, -10, -9,  -7,  -6,  -5,  -4,  -3,  -2,  -2,  -1};

/* The offset of a line whose spring started at o0 and has run `elapsed` ms (negative: not started, the whole offset; at LY_SPRING_MS and after: 0).
 * Linear between the table's entries, toward zero in the integer divisions; an overshoot past zero is cut at LY_OVERSHOOT_MAX px. */
__attribute__((noinline)) int ly_spring(int o0, int elapsed) {
    int idx, g, v;
    if (elapsed <= 0) return o0;
    if (elapsed >= LY_SPRING_MS) return 0;
    idx = elapsed / 10;
    g = ly_tab[idx] + (ly_tab[idx + 1] - ly_tab[idx]) * (elapsed % 10) / 10;
    v = (int)((long long)o0 * g / 1024);
    if (o0 > 0 && v < -LY_OVERSHOOT_MAX) v = -LY_OVERSHOOT_MAX;
    if (o0 < 0 && v > LY_OVERSHOOT_MAX) v = LY_OVERSHOOT_MAX;
    return v;
}

/* How long after a move starts line i starts: lines above the one before the target line c at once, then LY_DELAY_MS, the step shrinking by 20/21 a line. */
__attribute__((noinline)) int ly_delay(int i, int c) {
    int r = i - (c - 1), d = 0, s = LY_DELAY_MS;
    if (r > LY_POOL) r = LY_POOL;
    while (r-- > 0) {
        d += s;
        s = s * 20 / 21;
    }
    return d;
}

/* The time of stock row i; a missing row is never reached. */
static int ly_time(int i) {
    void *c;
    if (ly.plain) return 0x7fffffff; /* untimed: never current */
    c = widget_get_child(ly.src, (unsigned)i);
    return c ? widget_get_prop_int(c, "lrc_time", 0x7fffffff) : 0x7fffffff;
}

/* The text of stock row i into buf (LY_BUF bytes); 0 when the row or its text is missing. */
static int ly_text(int i, char *buf) {
    void *c;
    buf[0] = 0;
    if (ly.plain) {
        if (i < 0 || i >= ly.n || !ly.ptxt) return 0;
        {
            const char *t = ly.ptxt + ly.poff[i];
            int k = 0;
            while (t[k] && k < LY_BUF - 1) buf[k] = t[k], ++k; /* each line is under LY_BUF bytes (ly_plain_parse) */
            buf[k] = 0;
        }
        return 1;
    }
    c = widget_get_child(ly.src, (unsigned)i);
    if (!c || widget_get_text_utf8(c, buf, LY_BUF) != RET_OK) {
        buf[0] = 0;
        return 0;
    }
    return 1;
}

/* A signature of the stock rows: their number, the first and last row's handle and time. A new song's lyrics (the rows are destroyed and made again) change it. */
static unsigned ly_sig(int n) {
    unsigned h = 2166136261u;
    void *a = widget_get_child(ly.src, 0), *b = widget_get_child(ly.src, (unsigned)(n - 1));
    h = (h ^ (unsigned)n) * 16777619u;
    h = (h ^ (unsigned)(unsigned long)a) * 16777619u;
    h = (h ^ (unsigned)(unsigned long)b) * 16777619u;
    h = (h ^ (unsigned)ly_time(0)) * 16777619u;
    h = (h ^ (unsigned)ly_time(n - 1)) * 16777619u;
    return h | !h;
}

/* The code points of the bold face lyrics.ttf (the Inter Bold subset of tools/font_inter.py, less the combining marks and U+200B): test/pod/lyrics.py checks every
 * code point up to U+2FFF against that file's cmap. */
static const unsigned short ly_bold[][2] = {
    {0x20, 0x7e},     {0xa0, 0xac},     {0xae, 0x148},    {0x14a, 0x1c3},   {0x1c5, 0x24f},   {0x374, 0x376},
    {0x37a, 0x37f},   {0x384, 0x38a},   {0x38c, 0x38c},   {0x38e, 0x3a1},   {0x3a3, 0x3d7},   {0x3dc, 0x3dd},
    {0x3f0, 0x3f6},   {0x3f9, 0x3fa},   {0x3fc, 0x479},   {0x480, 0x49d},   {0x4a0, 0x4ff},   {0x52f, 0x52f},
    {0x1e00, 0x1e9b}, {0x1e9d, 0x1eff}, {0x2000, 0x200a}, {0x2010, 0x2027}, {0x202f, 0x2055}, {0x2057, 0x2057},
    {0x205f, 0x205f}, {0x2070, 0x2071}, {0x2074, 0x208e}, {0x2090, 0x209c}, {0x20a0, 0x20af}, {0x20b1, 0x20b5},
    {0x20b8, 0x20ba}, {0x20bc, 0x20c0}, {0x2116, 0x2116}, {0x2122, 0x2122}};

/* Whether every code point of the UTF-8 text s is in the bold face. Anything else (CJK, kana, Hangul, symbols, malformed bytes) makes the line the default
 * font's: AWTK takes a glyph from one font only. */
__attribute__((noinline)) int ly_latin(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned c = *p++;
        if (c >= 0x80) {
            int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 ? 1 : -1;
            if (n < 0 || c >= 0xf8) return 0;
            c &= 0x3f >> n;
            while (n--) {
                if ((*p & 0xc0) != 0x80) return 0;
                c = c << 6 | (*p++ & 0x3f);
            }
        }
        {
            unsigned k;
            for (k = 0; k < sizeof ly_bold / sizeof ly_bold[0]; ++k)
                if (c >= ly_bold[k][0] && c <= ly_bold[k][1]) break;
            if (k == sizeof ly_bold / sizeof ly_bold[0]) return 0;
        }
    }
    return 1;
}

static void ly_probe_face(int face) {
    if (ly.pface != face) {
        widget_use_style(ly.probe, face ? "np_lyric_cjk_style" : "np_lyric_style");
        ly.pface = (unsigned char)face;
    }
}

/* The rows line i takes: 1 + the width it measures at in the label's font over the width of a row (a word wrap wastes a little, so a line
 * over one row gets LY_WRAP_SLACK px more, LY_WRAP_SLACK_CJK in the default font), at most LY_LINES_MAX. Its face is chosen here (ly_latin). Cached. */
__attribute__((noinline)) int ly_rows(int i) {
    char buf[LY_BUF];
    int rows = 1, w = 0, face = 0;
    if (i < 0 || i >= ly.n) return 1;
    if (ly.ht[i]) return ly.ht[i];
    if (ly.probe && ly_text(i, buf) && buf[0]) {
        face = !ly_latin(buf);
        ly_probe_face(face);
        if (widget_set_text_utf8(ly.probe, buf) == RET_OK) {
            const unsigned *t = widget_get_text(ly.probe);
            if (t && *t) w = (int)(widget_measure_text(ly.probe, t) + 0.999f);
        }
    }
    ly.fc[i] = (unsigned char)face;
    if (w > LY_W) w += face ? LY_WRAP_SLACK_CJK : LY_WRAP_SLACK;
    rows = 1 + w / LY_W;
    if (w > 0 && w % LY_W == 0) rows -= 1;
    if (rows < 1) rows = 1;
    if (rows > LY_LINES_MAX) rows = LY_LINES_MAX;
    ly.ht[i] = (unsigned char)rows;
    return rows;
}

/* The pixels line i occupies, its gap included. */
static int ly_pitch(int i) { return ly_rows(i) * LY_LINE_H + LY_GAP; }

/* Opacity (0..255) of a line `dist` lines from the current one: 1.0, 0.45, 0.32, 0.24, then 0.18. */
__attribute__((noinline)) unsigned ly_opacity(int dist) {
    static const unsigned char table[5] = {255, 115, 82, 61, 46};
    if (dist < 0) dist = -dist;
    return table[dist > 4 ? 4 : dist];
}

/* The edge factor (0..255) of a label of `rows` rows at y: its row nearest an edge, by the row's centre, over the last LY_FADE px of the view (0 with the centre on the edge). */
__attribute__((noinline)) unsigned ly_edge(int y, int rows) {
    int top = y + rows * LY_LINE_H - LY_LINE_H / 2, bot = LY_VIEW_H - (y + LY_LINE_H / 2), e = top < bot ? top : bot;
    if (e <= 0) return 0;
    if (e >= LY_FADE) return 255;
    return (unsigned)(e * 255 / LY_FADE);
}

/* Interlude dots. A gap is the stretch of the song with no line current, `len` ms long, of which `el` ms have passed; stage 4 has one, the intro (from the start to
 * the first line); a gap between two lines would give ly_gap_len a start and a length from the two lines' times and ly_dots the same el. */

/* The opacity (0..255) of dot k (0..2) `el` ms into a gap of `len` ms: dim (LY_DOT_DIM) to 255 as the k-th third of the gap (less its last fade) passes, times a slow breath (triangle,
 * between 255 and LY_DOT_BREATH_MIN, from el so it freezes with the player), times a fade out over the last LY_DOT_FADE_MS. */
__attribute__((noinline)) unsigned ly_dot_op(int k, int el, int len) {
    int f, op, tri, left,
        fl = len - LY_DOT_FADE_MS; /* the dots fill over the gap but its last LY_DOT_FADE_MS, which is the fade out */
    if (len <= 0) return 0;
    if (fl < 1) fl = 1;
    if (el < 0) el = 0;
    f = el * 3 - k * fl;
    f = f < 0 ? 0 : f > fl ? fl : f;
    op = LY_DOT_DIM + (255 - LY_DOT_DIM) * f / fl;
    tri = el % LY_DOT_BREATH_MS;
    if (tri > LY_DOT_BREATH_MS / 2) tri = LY_DOT_BREATH_MS - tri;
    op = op * (255 - (255 - LY_DOT_BREATH_MIN) * tri / (LY_DOT_BREATH_MS / 2)) / 255;
    left = len - el;
    if (left < LY_DOT_FADE_MS) op = left <= 0 ? 0 : op * left / LY_DOT_FADE_MS;
    return (unsigned)op;
}

/* The length (ms) of the gap the dots fill now, 0 for none: before the first line, when it is at least LY_DOT_MIN_S seconds in and the dots exist. */
static int ly_gap_len(void) {
    int t;
    if (!ly.dot[0] || ly.n <= 0 || ly.cur >= 0) return 0;
    t = ly_time(0);
    return t >= LY_DOT_MIN_S && t < 10000 ? t * 1000 : 0;
}

static int ly_want_pad(void) { return ly_gap_len() ? LY_DOT_PAD : 0; }

/* The player's position in ms from get_playtime's whole seconds: a first read or a seek is taken as the middle of the second; a second that has just turned is its
 * start; between turns the monotonic clock adds the time that passed while playing (not across a pause), never past the end of the second. */
static void ly_clock(int pos, unsigned now, int playing) {
    int dt = (int)(now - ly.ck_t);
    ly.ck_t = now;
    if (!ly.ck_ok || pos < ly.ck_pos || pos > ly.ck_pos + 1)
        ly.est = pos * 1000 + 500;
    else if (pos == ly.ck_pos + 1)
        ly.est = pos * 1000;
    else if (playing && ly.ck_pl && dt > 0) {
        ly.est += dt;
        if (ly.est > pos * 1000 + 999) ly.est = pos * 1000 + 999;
    }
    ly.ck_ok = 1, ly.ck_pos = pos, ly.ck_pl = playing;
}

/* The dots of the gap, riding with line 0 (whose top is at d0): hidden when no gap is on, line 0 is not laid out, or the opacity is 0. */
static void ly_dots(int have0, int d0) {
    int k, y = d0 - LY_DOT_PAD, on = have0 && ly_gap_len() > 0;
    for (k = 0; k < 3; ++k) {
        unsigned op = on ? ly.dop[k] * ly_edge(y, 1) / 255 : 0;
        void *w = ly.dot[k];
        if (!w) return;
        if (!op) {
            if (ly.dvis[k]) {
                widget_set_visible(w, 0, 0);
                ly.dvis[k] = 0;
            }
            continue;
        }
        if (ly.dlast[k] != op || !ly.dvis[k]) {
            widget_set_opacity(w, (int)op);
            ly.dlast[k] = (unsigned char)op;
        }
        if (ly.dy != y + (LY_LINE_H - LY_DOT) / 2 || !ly.dvis[k])
            widget_move(w, LY_DOT_X + k * LY_DOT_PITCH, y + (LY_LINE_H - LY_DOT) / 2);
        if (!ly.dvis[k]) {
            widget_set_visible(w, 1, 0);
            ly.dvis[k] = 1;
        }
    }
    ly.dy = (short)(y + (LY_LINE_H - LY_DOT) / 2);
}

static int ly_off(int slot, unsigned now) { return ly_spring(ly.o0[slot], (int)(now - ly.ts[slot])); }

/* Some line still has a spring running. */
static int ly_busy(unsigned now) {
    int s;
    for (s = 0; s < LY_POOL; ++s)
        if (ly.mv[s] >= 0 && ly.o0[s] && (int)(now - ly.ts[s]) < LY_SPRING_MS) return 1;
    return 0;
}

static void ly_hide(int slot) {
    if (ly.vis[slot]) {
        widget_set_visible(ly.lab[slot], 0, 0);
        ly.vis[slot] = 0;
    }
}

/* Line i at y in the box: the label of its slot takes the text, style, size, opacity and place it needs. */
static void ly_place(int i, int y) {
    int slot = i % LY_POOL, rows = ly_rows(i), face = ly.fc[i];
    unsigned op = ly.plain    ? 255
                  : ly.browse ? (i == ly.cur ? 255 : LY_BROWSE_OP)
                              : ly_opacity(i - (ly.cur < 0 ? -1 : ly.cur));
    void *w = ly.lab[slot];
    op = op * ly_edge(y, rows) / 255;
    if (!op) { /* faded out at the edge */
        ly_hide(slot);
        return;
    }
    if (ly.line[slot] != i) {
        char buf[LY_BUF];
        ly_text(i, buf);
        widget_set_text_utf8(w, buf);
        ly.line[slot] = i;
        ly.rows[slot] = 0;
    }
    if (ly.rows[slot] != rows) {
        widget_resize(w, LY_W, rows * LY_LINE_H);
        ly.rows[slot] = (unsigned char)rows;
    }
    if (ly.sel[slot] != face) {
        widget_use_style(w, face ? "np_lyric_cjk_style" : "np_lyric_style");
        ly.sel[slot] = (unsigned char)face;
    }
    if (ly.op[slot] != op) {
        widget_set_opacity(w, (int)op);
        ly.op[slot] = (unsigned char)op;
    }
    if (ly.y[slot] != y || !ly.vis[slot]) {
        widget_move(w, 0, y);
        ly.y[slot] = (short)y;
    }
    if (!ly.vis[slot]) {
        widget_set_visible(w, 1, 0);
        ly.vis[slot] = 1;
    }
}

/* Lay the lines out: the LY_POOL lines round the anchored one, each at its nominal place plus its spring's offset, those that touch the view placed. */
static void ly_layout(void) {
    unsigned char used[LY_POOL];
    int np[LY_POOL], lo0, lo, hi, i, y, slot, have0 = 0, d0 = 0;
    unsigned now = time_now_ms();
    memset(used, 0, sizeof used);
    if (ly.n > 0) {
        lo0 = ly.base - LY_POOL / 2 + 1;
        if (lo0 < 0) lo0 = 0;
        lo = lo0, hi = ly.base + LY_POOL / 2;
        if (hi > ly.n - 1) hi = ly.n - 1;
        y = LY_ANCHOR + ly.man + ly.pad;
        np[ly.base - lo0] = y;
        for (i = ly.base; i < hi; ++i) {
            y += ly_pitch(i);
            if (y > LY_VIEW_H + LY_OFF_MAX) {
                hi = i;
                break;
            }
            np[i + 1 - lo0] = y;
        }
        y = LY_ANCHOR + ly.man + ly.pad;
        for (i = ly.base - 1; i >= lo0; --i) {
            y -= ly_pitch(i);
            if (y < -LY_OFF_MAX - LY_LINES_MAX * LY_LINE_H) {
                lo = i + 1;
                break;
            }
            np[i - lo0] = y;
        }
        for (i = lo; i <= hi; ++i) {
            int disp;
            slot = i % LY_POOL;
            if (ly.mv[slot] != i) { /* a line new to the slot moves with the latest move */
                ly.o0[slot] = (short)ly.gd;
                ly.ts[slot] = ly.gt + (unsigned)ly_delay(i, ly.gcur);
                ly.mv[slot] = i;
            }
            disp = np[i - lo0] + ly_off(slot, now);
            if (i == 0) have0 = 1, d0 = disp;
            if (disp + ly_rows(i) * LY_LINE_H > 0 && disp < LY_VIEW_H) {
                ly_place(i, disp);
                used[slot] = 1;
            }
        }
    }
    for (slot = 0; slot < LY_POOL; ++slot)
        if (!used[slot]) ly_hide(slot);
    ly_dots(have0, d0);
    ly.dirty = 0;
}

static int ly_frame(const void *timer) {
    (void)timer;
    if (!ly.box) return RET_OK;
    ly_layout();
    if (ly_busy(time_now_ms())) return RET_REPEAT;
    ly.timer = 0; /* RET_OK ends the timer */
    return RET_OK;
}

/* A spring is running: make sure the frame timer is. No timer: nothing moves smoothly, every line is where it belongs. */
static void ly_kick(void) {
    int s;
    if (ly.timer || !ly_busy(time_now_ms())) return;
    ly.timer = timer_add(ly_frame, (void *)0, LY_FRAME_MS);
    if (!ly.timer)
        for (s = 0; s < LY_POOL; ++s) ly.o0[s] = 0;
}

/* The anchored line becomes nb: every line stays where it is on the screen (the distance D between the two anchors, the manual scroll included, is
 * added to its offset) and its spring, delayed by its place, brings it to its new one. A move over LY_SNAP_LINES lines jumps. */
static void ly_move(int nb) {
    int d = ly.man + ly.pad - ly_want_pad(), i, s;
    unsigned now = time_now_ms();
    if (nb < 0) nb = 0;
    if (ly.n > 0 && nb > ly.n - 1) nb = ly.n - 1;
    if (nb - ly.base > LY_SNAP_LINES || ly.base - nb > LY_SNAP_LINES) {
        for (s = 0; s < LY_POOL; ++s) ly.o0[s] = 0;
        ly.gd = 0;
    } else {
        for (i = ly.base; i < nb; ++i) d += ly_pitch(i);
        for (i = nb; i < ly.base; ++i) d -= ly_pitch(i);
        for (s = 0; s < LY_POOL; ++s)
            if (ly.mv[s] >= 0) {
                int o = ly_off(s, now) + d;
                if (o > 4 * LY_VIEW_H) o = 4 * LY_VIEW_H;
                if (o < -4 * LY_VIEW_H) o = -4 * LY_VIEW_H;
                ly.o0[s] = (short)o;
                ly.ts[s] = now + (unsigned)ly_delay(ly.mv[s], nb);
            }
        ly.gd = d, ly.gt = now, ly.gcur = nb;
    }
    ly.base = nb;
    ly.man = 0;
    ly.pad = ly_want_pad(); /* the dots come or go with this move: the lines slide by their height */
    ly.dirty = 1;
    ly_kick();
}

/* The anchored line is the current one's (or the first): the song moved on, or the user stopped scrolling. */
static void ly_follow(void) { ly_move(ly.cur < 0 ? 0 : ly.cur); }

/* After a manual move: the anchored line is the one nearest the anchor again (|man| under half a pitch), and the first / last line stop at the anchor. */
static void ly_rebase(void) {
    while (ly.base > 0 && ly.man > ly_pitch(ly.base - 1) / 2) {
        ly.base -= 1;
        ly.man -= ly_pitch(ly.base);
    }
    while (ly.base < ly.n - 1 && ly.man < -ly_pitch(ly.base) / 2) {
        ly.man += ly_pitch(ly.base);
        ly.base += 1;
    }
    if (ly.base == 0 && ly.man > 0) ly.man = 0;
    if (ly.base >= ly.n - 1 && ly.man < 0) ly.man = 0;
}

/* The last line whose time has come at pos (-1 none), searched from the current one: the times grow. */
static int ly_find(int pos) {
    int i = ly.cur < 0 ? 0 : ly.cur;
    while (i > 0 && ly_time(i) > pos) --i;
    while (i + 1 < ly.n && ly_time(i + 1) <= pos) ++i;
    return ly_time(i) <= pos ? i : -1;
}

static void ly_poll(unsigned now);

/* The dots' frame (LY_DOT_MS): the same poll as the page tick, so the position, the current line and the dots agree, then the layout. It ends itself when the dots
 * are gone or the player is not playing (frozen dots stay as they are; the page tick starts it again). */
static int ly_dframe(const void *timer) {
    (void)timer;
    if (!ly.box) return RET_OK;
    ly_poll(time_now_ms());
    if (ly.dirty) ly_layout();
    if (ly.n > 0 && ly_gap_len() && mclGetPlayStatus() == 2) return RET_REPEAT;
    ly.dtimer = 0; /* RET_OK ends the timer */
    return RET_OK;
}

/* The dots show and the player plays: make sure the frame timer runs. A refused timer leaves the dots to the page tick (they move twice a second, never stuck). */
static void ly_dkick(void) {
    if (!ly.dtimer && ly.n > 0 && ly_gap_len() && mclGetPlayStatus() == 2)
        ly.dtimer = timer_add(ly_dframe, (void *)0, LY_DOT_MS);
}

/* Position, current line and dots (the part of the tick the dots' frame repeats). */
static void ly_poll(unsigned now) {
    int pos, st = mclGetPlayStatus(), k, len, np;
    if (ly.hold && (int)(now - ly.hold_until) >= 0) ly.hold = 0;
    pos = st == 1 ? 0 : get_playtime(); /* as the stock tick (0x5385b4..0x5385e8): stopped is 0 */
    if (pos >= 0) {
        ly_clock(pos, now, st == MB_PLAYING);
        if (!ly.hold) {
            int cur = ly_find(pos);
            if (cur != ly.cur) {
                ly.cur = cur;
                if (ly.browse) { /* the highlight moves, the lines stay under the finger: the dots' room comes or goes without moving them */
                    np = ly_want_pad();
                    ly.man += ly.pad - np, ly.pad = np;
                    ly.dirty = 1;
                } else
                    ly_follow();
            }
        }
    }
    if (ly.fresh) { /* new lyrics: the lines take their place (under the dots, if any) without a move */
        ly.fresh = 0, ly.pad = ly_want_pad();
        ly.dirty = 1;
    }
    len = ly_gap_len();
    for (k = 0; k < 3; ++k) {
        unsigned op = len ? ly_dot_op(k, ly.est, len) : 0;
        if (op != ly.dop[k]) ly.dop[k] = (unsigned char)op, ly.dirty = 1;
    }
    if (!len && ly.dvis[0]) ly.dirty = 1;
}

/* New lyrics (n lines): nothing of the old ones is kept. */
static void ly_reset(int n) {
    int i;
    memset(ly.ht, 0, sizeof ly.ht);
    for (i = 0; i < LY_POOL; ++i) ly.line[i] = ly.mv[i] = -1, ly.sel[i] = 0xff, ly.o0[i] = 0;
    ly.n = n, ly.cur = -1, ly.base = 0, ly.man = 0, ly.gd = 0, ly.browse = ly.hold = 0, ly.sig = 0, ly.dirty = 1;
    ly.pad = ly.ck_ok = 0, ly.fresh = 1, memset(ly.dop, 0, sizeof ly.dop);
}

/* The plain lines go (stock rows came, or another track): label_lyricmsg is given back as stock left it, and the lines are gone until the tick lays out new ones. */
static void ly_plain_drop(void) {
    if (ly.msg && ly.msgvis) {
        widget_set_sensitive(ly.msg, 1);
        widget_set_visible(ly.msg, 1, 0);
    }
    free(ly.ptxt);
    ly.ptxt = (char *)0;
    ly.plain = ly.msgvis = 0;
    ly_reset(0);
    ly.cur = -1;
}

/* A tag [<letters, digits or dots>:...] at s (a time [01:23.45] or a header [ar:...]; "[Chorus]" or "[Verse 1: X]" is text): its length, 0 for none.
 * *timed is set for a time tag (digits before the colon). */
static int ly_tag(const char *s, const char *end, int *timed) {
    const char *p = s + 1;
    int digits = 1;
    if (s >= end || *s != '[') return 0;
    while (p < end && ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '.')) {
        if (!(*p >= '0' && *p <= '9')) digits = 0;
        ++p;
    }
    if (p == s + 1 || p >= end || *p != ':') return 0;
    while (p < end && *p != ']') ++p;
    if (p >= end) return 0;
    if (digits) *timed = 1;
    return (int)(p + 1 - s);
}

/* The lines of an untimed .lrc, in place: buf (n bytes, buf[n] writable) becomes NUL-separated lines, off[k] the start of line k, at most max lines. A header tag ([ar:...])
 * is dropped with its line; spaces round a line are trimmed; a blank line stays as one empty line between verses (none first, last or twice); a line is cut at a
 * character boundary to fit LY_BUF; a UTF-8 BOM is skipped. Returns the number of lines, 0 when there is none or the text has a time tag (stock's to show). */
__attribute__((noinline)) int ly_plain_parse(char *buf, unsigned n, unsigned *off, int max) {
    char *end = buf + n, *p = buf, *o = buf;
    int k = 0, timed = 0, blank = 0;
    if (n >= 3 && (unsigned char)buf[0] == 0xef && (unsigned char)buf[1] == 0xbb && (unsigned char)buf[2] == 0xbf)
        p += 3;
    while (p < end && k < max) {
        char *e = p, *a, *b;
        int tagged = 0, t;
        while (e < end && *e != '\n') ++e;
        a = p, b = e;
        while ((t = ly_tag(a, b, &timed)) > 0) a += t, tagged = 1;
        if (timed) return 0;
        while (a < b && (*a == ' ' || *a == '\t')) ++a;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r')) --b;
        if (b - a > LY_BUF - 1) { /* cut at a character boundary */
            b = a + LY_BUF - 1;
            while (b > a && ((unsigned char)*b & 0xc0) == 0x80) --b;
        }
        if (a == b) {
            if (!tagged && k) blank = 1;
        } else {
            if (blank && k < max - 1) {
                off[k++] = (unsigned)(o - buf);
                *o++ = 0;
            }
            blank = 0;
            off[k++] = (unsigned)(o - buf);
            while (a < b) *o++ = *a++; /* o never passes a: a forward copy in place */
            *o++ = 0;
        }
        p = e < end ? e + 1 : end;
    }
    return k;
}

/* The playing track's path hashed (FNV-1a, never 0), 0 when nothing plays. */
static unsigned ly_track_hash(void) {
    const char *p = cc_str(cc_playing(), REC_PATH);
    unsigned h = 2166136261u;
    if (!*p) return 0;
    for (; *p; ++p) h = (h ^ (unsigned char)*p) * 16777619u;
    return h | !h;
}

/* The playing track's untimed .lrc into ly.ptxt / ly.poff (the file name with its extension replaced by .lrc, else .LRC: Find Cover & Lyrics' rule). Its line count, 0
 * when there is no file, it is empty or timed, or no memory. */
static int ly_plain_load(void) {
    char path[LY_BUF + 8];
    const char *src = cc_str(cc_playing(), REC_PATH);
    unsigned len = 0, k, dot = 0, got = 0;
    int fd, r, n;
    char *buf;
    while (src[len] && len < LY_BUF) ++len;
    if (!len || src[len]) return 0;
    for (k = 0; k < len; ++k) {
        if (src[k] == '/') dot = 0;
        if (src[k] == '.') dot = k;
    }
    if (!dot) dot = len;
    memcpy(path, src, dot);
    memcpy(path + dot, ".lrc", 5);
    if (access(path, F_OK)) {
        memcpy(path + dot, ".LRC", 5);
        if (access(path, F_OK)) return 0;
    }
    fd = open(path, O_RDONLY, 0);
    if (fd < 0) return 0;
    buf = calloc(LY_PLAIN_CAP + 1, 1);
    while (buf && got < LY_PLAIN_CAP && (r = read(fd, buf + got, LY_PLAIN_CAP - got)) > 0) got += (unsigned)r;
    close(fd);
    n = buf && got ? ly_plain_parse(buf, got, ly.poff, LY_MAX) : 0;
    if (n <= 0) {
        free(buf);
        return 0;
    }
    ly.ptxt = buf;
    return n;
}

void ly_recheck(void) { ly.phash = 0; }

void ly_tick(void) {
    int n;
    unsigned now;
    if (!ly.box) return;
    now = time_now_ms();
    if (widget_get_visible(ly.view)) { /* stock shows it again for its own purposes: ours is the page */
        widget_set_visible(ly.view, 0, 0);
        widget_set_sensitive(ly.view, 0);
    }
    n = (int)widget_count_children(ly.src);
    if (n > LY_MAX) n = LY_MAX;
    if (n > 0) {
        ly.phash = 0; /* the next song without rows looks for its .lrc again */
        if (ly.plain) ly_plain_drop(); /* stock's rows win */
        if (ly_sig(n) != ly.sig || n != ly.n) { /* new lyrics: nothing of the old ones is kept */
            ly_reset(n);
            ly.sig = ly_sig(n);
        }
    } else {
        unsigned h = ly_track_hash();
        if (h != ly.phash) { /* another track (or a .lrc just saved): its untimed .lrc, if it has one */
            ly.phash = h;
            if (ly.plain) ly_plain_drop();
            if (h && (n = ly_plain_load()) > 0) {
                ly_reset(n);
                ly.plain = 1;
                ly.msgvis = widget_get_visible(ly.msg);
            }
        }
        if (ly.plain && ly.msg && widget_get_visible(ly.msg)) { /* stock says "No lyrics": ours show instead */
            ly.msgvis = 1;
            widget_set_visible(ly.msg, 0, 0);
            widget_set_sensitive(ly.msg, 0);
        }
        if (!ly.plain && ly.n) { /* the lyrics are gone: the stock message shows */
            memset(ly.ht, 0, sizeof ly.ht);
            ly.n = 0, ly.cur = -1, ly.base = 0, ly.man = 0, ly.browse = ly.hold = 0, ly.sig = 0, ly.dirty = 1;
            ly.pad = ly.fresh = ly.ck_ok = 0, memset(ly.dop, 0, sizeof ly.dop);
            memset(ly.line, 0xff, sizeof ly.line);
            memset(ly.mv, 0xff, sizeof ly.mv);
        }
    }
    if (ly.n > 0) {
        ly_poll(now);
        if (ly.browse && !ly.plain && !ly.down &&
            (int)(now - ly.touch_at) >= LY_IDLE_MS) { /* the user let go: back to the current line, eased */
            ly.browse = 0;
            ly_follow();
        }
    }
    if (ly.dirty) ly_layout();
    ly_dkick();
}

/* A tap on line `line`: the player seeks to its time (the stock seek_time: the call the Now Playing slider makes; a stopped player does nothing) and the lines
 * move there at once; the tick leaves them alone for LY_HOLD_MS so the player's old position does not pull them back. */
static void ly_goto(int line) {
    int t;
    if (line < 0 || line >= ly.n || mclGetPlayStatus() == 1) return;
    t = ly_time(line);
    if (t == 0x7fffffff) return;
    seek_time(t);
    ly.browse = 0;
    ly.cur = line;
    ly.hold = 1, ly.hold_until = time_now_ms() + LY_HOLD_MS;
    ly_move(line);
    ly_layout();
}

static void ly_tap(int x, int y) {
    int pt[2], s;
    pt[0] = x, pt[1] = y;
    widget_to_local(ly.box, pt);
    for (s = 0; s < LY_POOL; ++s)
        if (ly.vis[s] && ly.line[s] >= 0 && pt[1] >= ly.y[s] - LY_GAP / 2 &&
            pt[1] < ly.y[s] + ly.rows[s] * LY_LINE_H + LY_GAP / 2) {
            ly_goto(ly.line[s]);
            return;
        }
}

static int ly_abs(int v) { return v < 0 ? -v : v; }

/* DOWN, MOVE, UP and ABORT of np_lyrics (listeners: they run after the scroll_view's own handler, which has no slidable axis, and never answer RET_STOP). */
static int ly_on_touch(void *ctx, void *e) {
    int type, x, y;
    unsigned now;
    (void)ctx;
    if (!e || !ly.box) return RET_OK;
    type = *(int *)e;
    x = *(int *)((char *)e + PE_X), y = *(int *)((char *)e + PE_Y);
    now = time_now_ms();
    ly.touch_at = now;
    if (type == EVT_POINTER_DOWN) {
        ly.down = 1, ly.moved = 0, ly.sx = x, ly.sy = y, ly.ly = y;
        ly.tapok = !(ly_busy(now) &&
                     (int)(now - ly.gt) <
                         LY_COAST_MS); /* a touch within 200 ms of a move that started is no tap (gestures.md) */
    } else if (type == EVT_POINTER_MOVE && ly.down) {
        if (!ly.moved) {
            if (ly_abs(y - ly.sy) >= LY_TAP_PX && ly_abs(y - ly.sy) > ly_abs(x - ly.sx))
                ly.moved = 1, ly.browse = 1, ly.ly = y;
            else if (ly_abs(x - ly.sx) >= LY_TAP_PX)
                ly.down = 0; /* sideways: the slide view's, and its abort ends the touch for us too */
        } else {
            ly.man += y - ly.ly;
            ly.ly = y;
            ly_rebase();
            ly_layout();
        }
    } else if (type == EVT_POINTER_UP && ly.down) {
        ly.down = 0;
        if (!ly.moved && ly.tapok && ly_abs(x - ly.sx) < LY_TAP_PX && ly_abs(y - ly.sy) < LY_TAP_PX) ly_tap(x, y);
    } else if (type == EVT_POINTER_ABORT) {
        ly.down = 0;
    }
    return RET_OK;
}

static void ly_label(void *w) {
    widget_use_style(w, "np_lyric_style");
    widget_set_sensitive(w, 0);
    widget_set_visible(w, 0, 0);
    label_set_line_wrap(w, 1);
    widget_set_prop_bool(w, "word_wrap", 1);
}

void ly_stop(void) {
    free(ly.ptxt);
    if (ly.timer) timer_remove(ly.timer);
    if (ly.dtimer) timer_remove(ly.dtimer);
    memset(&ly, 0, sizeof ly);
}

void ly_start(void *win) {
    int i;
    if (ly.win) ly_stop();
    memset(&ly, 0, sizeof ly);
    ly.src = widget_lookup(win, "scroll_lrc", 1);
    ly.view = widget_lookup(win, "view_lrc", 1);
    ly.box = widget_lookup(win, "np_lyrics", 1);
    ly.msg = widget_lookup(win, "label_lyricmsg", 1); /* none: the plain lines show without hiding it */
    if (!ly.src || !ly.view || !ly.box) goto fail;
    for (i = 0; i < LY_POOL; ++i) {
        ly.lab[i] = label_create(ly.box, 0, 0, LY_W, LY_LINE_H);
        if (!ly.lab[i]) goto fail;
        ly_label(ly.lab[i]);
        ly.line[i] = ly.mv[i] = -1, ly.sel[i] = 0, ly.op[i] = 255;
    }
    ly.probe = label_create(ly.box, 0, 0, LY_W, LY_LINE_H);
    if (!ly.probe) goto fail;
    ly_label(ly.probe);
    for (
        i = 0; i < 3;
        ++i) { /* the interlude dots: a refusal leaves the page without them (ly_gap_len is 0 while dot 0 is missing) */
        ly.dot[i] = image_create(ly.box, LY_DOT_X + i * LY_DOT_PITCH, 0, LY_DOT, LY_DOT);
        if (!ly.dot[i]) {
            ly.dot[0] = (void *)0;
            break;
        }
        image_base_set_image(ly.dot[i], "np_dot");
        widget_set_sensitive(ly.dot[i], 0);
        widget_set_visible(ly.dot[i], 0, 0);
    }
    ly.win = win;
    ly.cur = -1;
    widget_on(ly.box, EVT_POINTER_DOWN, ly_on_touch,
              (void *)0); /* a refusal leaves the lines without touch, nothing else */
    widget_on(ly.box, EVT_POINTER_MOVE, ly_on_touch, (void *)0);
    widget_on(ly.box, EVT_POINTER_UP, ly_on_touch, (void *)0);
    widget_on(ly.box, EVT_POINTER_ABORT, ly_on_touch, (void *)0);
    widget_set_visible(ly.view, 0, 0);
    widget_set_sensitive(ly.view, 0);
    return;
fail: /* nothing of ours is shown; the stock list stays */
    if (ly.box) widget_destroy_children(ly.box);
    memset(&ly, 0, sizeof ly);
}
