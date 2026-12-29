/* The Soulseek page (docs/modules/soulseek.md "The page"): search, results, an album's songs, the downloads.
 *
 * MIT licence (see LICENSE).
 *
 * Everything on the network is done by /usr/bin/m1plus-slsk (soulseek/device.c), a process of its own that the page starts. The page writes command lines into SK_DIR/cmd (a FIFO, never
 * blocking) and reads the small files the program renames into place there (state, results, files) from its timer, so the UI thread waits for nothing. A command "here" every few seconds
 * tells the program that the page is open; without it the program ends by itself once nothing is left to download.
 *
 * ui/m1plus_soulseek.bin: the stock navbar, the search button, a two-line header, a list with ONE content view this file paints, a status block and two pills. The modes:
 *   SK_HOME     the search button; the downloads (and the way back to the last results)
 *   SK_RESULTS  the search button; one row per album
 *   SK_ALBUM    a result's songs; the pill downloads them all, a tap on a song that one
 *   SK_JOB      a download: its figures; the pills cancel it or take another user
 *   SK_ARTIST   a finished album whose tags name several artists: a tap chooses the folder
 *
 * Stock standby stops the Wi-Fi and the CPU, so while the program runs the status bar's 1 s tick (patch/battery.c bp_capacity) sets the standby and auto power-off countdowns again, as a
 * podcast download does; the screen goes off as usual. Until the page was opened the tick is one word read.
 */
#include "offsets.inc"
#include "stock.h"
#include "azlist.h"
#include "common.h"
#include "grid.h"
#include "home.h"
#include "i18n.h"
#include "keyboard.h"
#include "search.h"
#include "soulseek.h"

#define I(w, off) (*(int *)((char *)(w) + (off)))

static struct {
    int on, wait;
} sk_run __attribute__((section(".scratch")));

typedef struct {
    char title[120], sub[120];
    int ref; /* the result, song, job or choice; -1: not to be tapped */
    int bar; /* 0..1000: the progress line; -1 none */
} sk_row_t;
typedef struct {
    int id, state, done, songs, have, all, rate, place, others;
    char title[120], user[40], text[120];
} sk_job_t;

static struct {
    void *win, *field, *head, *sub, *list, *sv, *view, *status, *hint, *pill[2];
    void *st_title, *st_sub;
    unsigned timer;
    grid_t g;
    sk_row_t *row; /* SK_ROWS */
    int nrow;
    char *file, *state; /* SK_FILE bytes: the file being read; the state as it was read last */
    sk_job_t job[SK_JOBS];
    int njob;
    int link, searching, nres, answers;
    unsigned gen, got; /* the program's search number; the one whose results are in view */
    char why[120], query[KB_MAX + 1], count[32];
    int want; /* the query is still to be sent */
    unsigned want_gen;
    int mode, cur, off; /* the result or the job's id; the results' scroll offset while an album is up */
    int asked; /* the song list of result cur was asked for */
    int beat, start; /* ticks */
    int down, down_x, down_y, press;
} sk __attribute__((section(".scratch")));

/* ---- the program ---- */

static int sk_running(void) { return proc_running(SK_DIR "/pid", "m1plus-slsk"); }
static void sk_start(void) {
    system("/usr/bin/m1plus-slsk >/dev/null 2>&1 </dev/null &");
    sk_run.on = 1, sk_run.wait = SK_CHECK; /* it writes its pid file in a moment */
}
void slsk_tick(void) {
    if (!sk_run.on) return;
    if (--sk_run.wait <= 0) {
        sk_run.wait = SK_CHECK;
        if (!sk_running()) {
            sk_run.on = 0;
            return;
        }
    }
    reset_poweroptions_timer(1, 1, 0);
}
static int sk_tell(const char *line) { /* 1 when the program took it */
    int fd = open(SK_DIR "/cmd", O_WRONLY | SK_NONBLOCK, 0), n = 0, r;
    if (fd < 0) return 0;
    while (line[n]) ++n;
    r = write(fd, line, (unsigned)n);
    close(fd);
    return r == n;
}
/* A file of the program into sk.file: its length, 0 for none. */
static int sk_read(const char *path) {
    int fd = open(path, O_RDONLY, 0), n = 0, r;
    if (fd < 0) return 0;
    while (n < SK_FILE - 1 && (r = read(fd, sk.file + n, (unsigned)(SK_FILE - 1 - n))) > 0) n += r;
    close(fd);
    sk.file[n] = 0;
    return n;
}
/* The next tab-separated field of the line at *p, ended with a NUL; "" past the last. */
static const char *sk_field(char **p) {
    char *s = *p, *e = s;
    if (!*s) return "";
    while (*e && *e != '\t') ++e;
    *p = *e ? e + 1 : e;
    *e = 0;
    return s;
}
static int sk_int(char **p) { return atoi(sk_field(p)); }
static char *sk_line(char **p) { /* the next line, NULL at the end */
    char *s = *p, *e = s;
    if (!*s) return (char *)0;
    while (*e && *e != '\n') ++e;
    *p = *e ? e + 1 : e;
    *e = 0;
    return s;
}

/* ---- the rows ---- */

static void sk_mb(char *out, unsigned size, int kb) {
    if (kb < 10240)
        snprintf(out, size, "%d.%d MB", kb / 1024, kb % 1024 * 10 / 1024);
    else
        snprintf(out, size, "%d MB", kb / 1024);
}
static sk_row_t *sk_add(int ref) {
    sk_row_t *r;
    if (sk.nrow >= SK_ROWS) return (sk_row_t *)0;
    r = &sk.row[sk.nrow++];
    r->title[0] = r->sub[0] = 0, r->ref = ref, r->bar = -1;
    return r;
}
static void sk_pair(const char *title, const char *sub) {
    sk_row_t *r = sk_add(-1);
    if (!r) return;
    snprintf(r->title, sizeof r->title, "%s", title), snprintf(r->sub, sizeof r->sub, "%s", sub);
}
static void sk_job_line(const sk_job_t *j, char *out, unsigned size) {
    char a[24], b[24];
    sk_mb(a, sizeof a, j->have), sk_mb(b, sizeof b, j->all);
    switch (j->state) {
    case SKJ_WAIT:
        snprintf(out, size, sk.link == 1 ? "Connecting to %s" : "Waiting for the connection", j->user);
        break;
    case SKJ_QUEUE:
        if (j->place)
            snprintf(out, size, "Number %d in the queue", j->place);
        else
            snprintf(out, size, "In the queue");
        break;
    case SKJ_LOAD:
        snprintf(out, size, "%d of %d \xc2\xb7 %d KB/s \xc2\xb7 %s", j->done, j->songs, j->rate, b);
        break;
    case SKJ_DONE:
        snprintf(out, size, j->text[0] ? "%s" : "Done", j->text);
        break;
    case SKJ_ASK:
        snprintf(out, size, "Which artist? Tap to choose");
        break;
    default:
        snprintf(out, size, "Failed: %s", j->text);
    }
}
static int sk_bar(const sk_job_t *j) { return j->all > 1000 ? j->have / (j->all / 1000) : 0; }
static sk_job_t *sk_job(int id) {
    int i;
    for (i = 0; i < sk.njob; ++i)
        if (sk.job[i].id == id) return &sk.job[i];
    return (sk_job_t *)0;
}
static void sk_rows_home(void) {
    int i;
    sk_row_t *r;
    if (sk.searching == 2 && sk.nres && (r = sk_add(SK_REF_RESULTS))) {
        snprintf(r->title, sizeof r->title, "Last search");
        snprintf(r->sub, sizeof r->sub, "%s \xc2\xb7 %d found", sk.query, sk.nres);
    }
    for (i = sk.njob - 1; i >= 0; --i) { /* the newest first */
        const sk_job_t *j = &sk.job[i];
        if (!(r = sk_add(j->id))) break;
        snprintf(r->title, sizeof r->title, "%s", j->title);
        sk_job_line(j, r->sub, sizeof r->sub);
        if (j->state <= SKJ_LOAD) r->bar = sk_bar(j);
    }
}
static void sk_rows_results(void) {
    char *p = sk.file, *l;
    int i = 0;
    if (!sk_read(SK_DIR "/results")) return;
    while ((l = sk_line(&p))) {
        char mb[24], q[40], ext[8];
        int n, kb, kbps, hz, bits, slot, queued, k;
        sk_row_t *r;
        if (*sk_field(&l) != 'R' || (unsigned)sk_int(&l) != sk.gen) continue;
        n = sk_int(&l), kb = sk_int(&l), kbps = sk_int(&l), hz = sk_int(&l), bits = sk_int(&l), slot = sk_int(&l);
        sk_int(&l), queued = sk_int(&l), sk_int(&l);
        snprintf(ext, sizeof ext, "%s", sk_field(&l));
        for (k = 0; ext[k]; ++k)
            if (ext[k] >= 'a' && ext[k] <= 'z') ext[k] = (char)(ext[k] - 32);
        if (!(r = sk_add(i++))) break;
        snprintf(r->title, sizeof r->title, "%s", sk_field(&l));
        sk_mb(mb, sizeof mb, kb);
        if (bits > 16)
            snprintf(q, sizeof q, "%s %d/%d", ext, bits, hz / 1000);
        else if (kbps && strcmp(ext, "FLAC"))
            snprintf(q, sizeof q, "%s %d", ext, kbps);
        else
            snprintf(q, sizeof q, "%s", ext);
        snprintf(r->sub, sizeof r->sub, "%s%s \xc2\xb7 %d song%s \xc2\xb7 %s", q,
                 slot     ? " \xc2\xb7 free"
                 : queued ? " \xc2\xb7 queue"
                          : "",
                 n, n == 1 ? "" : "s", mb);
    }
}
static void sk_rows_album(void) {
    char *p = sk.file, *l;
    int i = 0;
    if (!sk_read(SK_DIR "/files")) return;
    l = sk_line(&p);
    if (!l || *sk_field(&l) != 'O' || (unsigned)sk_int(&l) != sk.gen || sk_int(&l) != sk.cur) return;
    while ((l = sk_line(&p))) {
        char mb[24];
        int secs, kb;
        sk_row_t *r;
        sk_field(&l), secs = sk_int(&l), kb = sk_int(&l);
        if (!(r = sk_add(i++))) break;
        snprintf(r->title, sizeof r->title, "%s", sk_field(&l));
        sk_mb(mb, sizeof mb, kb);
        if (secs)
            snprintf(r->sub, sizeof r->sub, "%d:%02d \xc2\xb7 %s", secs / 60, secs % 60, mb);
        else
            snprintf(r->sub, sizeof r->sub, "%s", mb);
    }
}
static void sk_rows_job(const sk_job_t *j) {
    char a[120], b[24], c[24];
    sk_job_line(j, a, sizeof a);
    sk_pair(a, "Status");
    if (j->state <= SKJ_LOAD && sk.nrow) sk.row[sk.nrow - 1].bar = sk_bar(j);
    snprintf(a, sizeof a, "%d of %d", j->done, j->songs);
    sk_pair(a, "Songs finished");
    if (j->state <= SKJ_LOAD) {
        sk_mb(b, sizeof b, j->have), sk_mb(c, sizeof c, j->all);
        snprintf(a, sizeof a, "%s of %s", b, c);
        sk_pair(a, "Downloaded");
        if (j->state == SKJ_LOAD) {
            snprintf(a, sizeof a, "%d KB/s", j->rate);
            sk_pair(a, "Speed");
        }
        snprintf(a, sizeof a, "%d", j->others);
        sk_pair(a, "Other users who have it");
    }
    if (j->state == SKJ_DONE) sk_pair("Run Update Library", "To see it in Albums and Artists");
}
static void sk_rows_artist(int id) {
    char *p = sk.file, *l;
    int i = 0, n = 0;
    while (sk.state[n]) ++n;
    memcpy(sk.file, sk.state, (unsigned)n + 1);
    while ((l = sk_line(&p))) {
        sk_row_t *r;
        if (*sk_field(&l) != 'C' || sk_int(&l) != id) continue;
        if (!(r = sk_add(i++))) break;
        snprintf(r->title, sizeof r->title, "%s", sk_field(&l));
        snprintf(r->sub, sizeof r->sub, "Use this artist's folder");
    }
}

/* ---- the page ---- */

static void sk_show(void *w, int on) {
    widget_set_visible(w, on, 0);
    widget_set_sensitive(w, on);
}
static void sk_label(void *w, const char *text) {
    widget_set_text_utf8(w, text);
    widget_set_visible(w, *text != 0, 0);
}
static int sk_off(void) { return I(sk.sv, SC_YOFF); }
static void sk_pills(const char *a, const char *b) { /* one: the whole width */
    sk_show(sk.pill[0], a != 0);
    sk_show(sk.pill[1], b != 0);
    if (a) widget_set_text_utf8(sk.pill[0], a), widget_resize(sk.pill[0], b ? SK_PILL_W : 288, SK_PILL_H);
    if (b) widget_set_text_utf8(sk.pill[1], b);
}
static int sk_starts(const char *s, const char *with) {
    while (*with && *s == *with) ++s, ++with;
    return !*with;
}
/* What the empty list says: a title and a line under it. */
static void sk_words(const char **t, const char **h) {
    *t = *h = "";
    if (sk.link == 2) {
        *t = "Can't log in", *h = sk.why;
        if (!strcmp(sk.why, "NOLOGIN"))
            *t = "No login yet", *h = "Put soulseek.txt with user= and password= on the card";
        else if (sk_starts(sk.why, "INVALIDPASS"))
            *h = "Wrong password, or the name is taken";
        return;
    }
    if (sk.mode == SK_HOME) {
        if (sk.link != 1)
            *t = "Connecting\xe2\x80\xa6", *h = sk.start > SK_SLOW ? "Is Wi-Fi on?" : "";
        else
            *t = "No downloads", *h = "Tap the field above to search";
    } else if (sk.mode == SK_RESULTS) {
        if (sk.want || sk.searching == 1) {
            snprintf(sk.count, sizeof sk.count, "%d users answered", sk.answers);
            *t = sk.link == 1 ? "Searching\xe2\x80\xa6" : "Connecting\xe2\x80\xa6", *h = sk.want ? "" : sk.count;
        } else if (sk.searching != 2)
            *t = "Connection lost", *h = "Search again";
        else
            *t = "Nothing found", *h = "Try fewer words, or check the spelling";
    } else if (sk.mode == SK_ALBUM)
        *t = "Loading\xe2\x80\xa6";
}
static void sk_sync(void) {
    const sk_job_t *j = sk.mode >= SK_JOB ? sk_job(sk.cur) : (sk_job_t *)0;
    const char *t = "", *h = "";
    int hh, room = sk.mode >= SK_ALBUM && sk.mode != SK_ARTIST ? SK_FOOT : SE_BOTTOM;
    if (sk.mode >= SK_JOB && (!j || (sk.mode == SK_ARTIST && j->state != SKJ_ASK)))
        sk.mode = SK_HOME; /* it is gone, or answered */
    if (sk.mode == SK_ALBUM && sk.gen != sk.got) sk.mode = SK_RESULTS; /* the results are */
    sk.nrow = 0;
    if (sk.mode == SK_HOME)
        sk_rows_home();
    else if (sk.mode == SK_RESULTS && sk.searching == 2 && !sk.want)
        sk_rows_results();
    else if (sk.mode == SK_ALBUM)
        sk_rows_album();
    else if (sk.mode == SK_JOB)
        sk_rows_job(j);
    else if (sk.mode == SK_ARTIST)
        sk_rows_artist(sk.cur);
    if (!sk.nrow) sk_words(&t, &h);
    sk_label(sk.status, t), sk_label(sk.hint, h);
    sk_show(sk.field, sk.mode <= SK_RESULTS);
    widget_set_text_utf8(sk.field, sk.query[0] ? sk.query : TR("Search"));
    if (sk.mode <= SK_RESULTS) sk_label(sk.head, ""), sk_label(sk.sub, "");
    if (sk.mode >= SK_JOB)
        sk_label(sk.head, j->title), sk_label(sk.sub, sk.mode == SK_ARTIST ? "Which artist?" : j->user);
    if (sk.mode == SK_ALBUM)
        sk_pills(sk.nrow ? "Download Album" : (char *)0, (char *)0);
    else if (sk.mode == SK_JOB && j->state <= SKJ_LOAD)
        sk_pills("Cancel", j->others ? "Other User" : (char *)0);
    else if (sk.mode == SK_JOB)
        sk_pills("Remove", j->state == SKJ_FAILED ? "Try Again" : (char *)0);
    else
        sk_pills((char *)0, (char *)0);
    hh = sk.nrow * SE_ROW_H + room;
    if (hh < SE_LIST_H) hh = SE_LIST_H;
    widget_resize(sk.view, 320, hh);
    widget_set_prop_int(sk.sv, "virtual_h", hh);
    if (sk_off() > hh - SE_LIST_H) widget_set_prop_int(sk.sv, "yoffset", hh - SE_LIST_H);
    grid_drop(&sk.g); /* the texts are cut anew */
    widget_invalidate_force(sk.win, (void *)0);
}
static void sk_go(int mode, int cur, int off) {
    sk.mode = mode, sk.cur = cur;
    sk.down = -1, sk.press = 0;
    sk_sync();
    widget_set_prop_int(sk.sv, "yoffset", off);
}

/* The program's state, when it changed. */
static int sk_state(void) {
    char *p = sk.file, *l;
    int n = sk_read(SK_DIR "/state"), i;
    if (n >= SK_STATE) return 0;
    for (i = 0; i <= n && sk.file[i] == sk.state[i]; ++i) {
    }
    if (n && i > n) return 0;
    if (!n) { /* it is not there (yet) */
        i = sk.link != 0 || sk.state[0];
        sk.state[0] = 0, sk.link = 0, sk.searching = 0, sk.njob = 0;
        return i;
    }
    memcpy(sk.state, sk.file, (unsigned)n + 1);
    sk.njob = 0;
    while ((l = sk_line(&p))) {
        char kind = *sk_field(&l);
        if (kind == 'S') {
            sk.link = sk_int(&l), sk.searching = sk_int(&l), sk.gen = (unsigned)sk_int(&l), sk.nres = sk_int(&l),
            sk.answers = sk_int(&l);
            snprintf(sk.why, sizeof sk.why, "%s", sk_field(&l));
        } else if (kind == 'J' && sk.njob < SK_JOBS) {
            sk_job_t *j = &sk.job[sk.njob++];
            j->id = sk_int(&l), j->state = sk_int(&l), j->done = sk_int(&l), j->songs = sk_int(&l),
            j->have = sk_int(&l), j->all = sk_int(&l);
            j->rate = sk_int(&l), j->place = sk_int(&l), j->others = sk_int(&l);
            snprintf(j->title, sizeof j->title, "%s", sk_field(&l));
            snprintf(j->user, sizeof j->user, "%s", sk_field(&l));
            snprintf(j->text, sizeof j->text, "%s", sk_field(&l));
        }
    }
    return 1;
}
static int sk_tick(const void *timer) {
    char line[KB_MAX + 16];
    int changed;
    (void)timer;
    if (!sk.win) return RET_OK;
    changed = sk_state();
    if (sk.link == 1)
        sk.start = 0;
    else if (++sk.start == SK_SLOW + 1)
        changed = 1;
    if (--sk.beat <= 0) { /* the page is open: and the program is there */
        sk.beat = SK_BEAT;
        if (!sk_tell("here\n") && !sk_running())
            sk_start();
        else
            sk_run.on = 1;
    }
    if (sk.want && sk.link == 1) {
        if (sk.gen != sk.want_gen && sk.searching != 3)
            sk.want = 0, changed = 1; /* it runs */
        else if (sk.gen == sk.want_gen || sk.searching == 3) {
            if (++sk.want > SK_RETRY) {
                snprintf(line, sizeof line, "search %s\n", sk.query);
                sk.want = 1, sk.want_gen = sk.gen;
                sk_tell(line);
            }
        }
    }
    if (sk.searching == 2 && sk.got != sk.gen) sk.got = sk.gen, changed = 1;
    if (sk.mode == SK_ALBUM && !sk.nrow && ++sk.asked < SK_BEAT * 2) changed = 1; /* the song list is on its way */
    if (changed && !grid_moving(sk.sv))
        sk_sync();
    else if (changed)
        sk.state[0] = 0; /* not under a moving finger: read again next time */
    return RET_REPEAT;
}

static void sk_searched(const char *text) {
    if (!sk.win) return;
    snprintf(sk.query, sizeof sk.query, "%s", text);
    sk.want = SK_RETRY, sk.want_gen = sk.gen; /* with the next tick */
    sk_go(SK_RESULTS, 0, 0);
}
static int sk_on_field(void *ctx, void *e) {
    (void)ctx, (void)e;
    if (sk.link != 2)
        keyboard_open(TR("Soulseek"), "Artist and album", sk.query[0] ? sk.query : (char *)0, sk_searched,
                      (kb_cancel_fn)0, 0);
    return RET_OK;
}
static int sk_on_back(void *ctx, void *e) {
    if (sk.mode == SK_ALBUM)
        sk_go(SK_RESULTS, 0, sk.off);
    else if (sk.mode != SK_HOME)
        sk_go(SK_HOME, 0, 0);
    else
        return pod_on_back(ctx, e);
    return RET_OK;
}
static void sk_get(int song) { /* -1: all */
    char line[48];
    if (song < 0)
        snprintf(line, sizeof line, "get %u %d\n", sk.gen, sk.cur);
    else
        snprintf(line, sizeof line, "get %u %d %d\n", sk.gen, sk.cur, song);
    if (sk_tell(line)) sk_go(SK_HOME, 0, 0);
}
static int sk_on_pill(void *ctx, void *e) {
    const sk_job_t *j = sk_job(sk.cur);
    char line[32];
    int second = ctx != (void *)0;
    (void)e;
    if (sk.mode == SK_ALBUM && !second) sk_get(-1);
    if (sk.mode != SK_JOB || !j) return RET_OK;
    snprintf(line, sizeof line, "%s %d\n", !second ? "cancel" : j->state == SKJ_FAILED ? "again" : "other", j->id);
    sk_tell(line);
    if (!second) sk_go(SK_HOME, 0, 0);
    return RET_OK;
}
static void sk_tap(int r) {
    char line[48];
    int ref = sk.row[r].ref;
    if (sk.mode == SK_HOME && ref == SK_REF_RESULTS)
        sk_go(SK_RESULTS, 0, sk.off);
    else if (sk.mode == SK_HOME) {
        const sk_job_t *j = sk_job(ref);
        sk_go(j && j->state == SKJ_ASK ? SK_ARTIST : SK_JOB, ref, 0);
    } else if (sk.mode == SK_RESULTS) {
        char title[120];
        snprintf(title, sizeof title, "%s", sk.row[r].title);
        sk.off = sk_off(), sk.asked = 0;
        snprintf(line, sizeof line, "open %u %d\n", sk.gen, ref);
        sk_tell(line);
        sk_go(SK_ALBUM, ref, 0);
        sk_label(sk.head, title), sk_label(sk.sub, "Tap a song to download only that one");
    } else if (sk.mode == SK_ALBUM)
        sk_get(ref);
    else if (sk.mode == SK_ARTIST) {
        snprintf(line, sizeof line, "artist %d %d\n", sk.cur, ref);
        if (sk_tell(line)) sk_go(SK_HOME, 0, 0);
    }
}

/* ---- paint and touch (as Find Cover & Lyrics' rows) ---- */

static grid_tile_t *sk_tile(int r) {
    int fresh;
    grid_tile_t *t = grid_tile(&sk.g, r, 0, 0, &fresh);
    if (fresh) grid_set(t, sk.row[r].title, sk.row[r].sub, 0);
    return t;
}
static int sk_on_paint(void *ctx, void *e) {
    void *canvas = e ? *(void **)((char *)e + EVENT_PAINT_CANVAS) : (void *)0;
    int off, r, r0, r1, pass, end;
    (void)ctx;
    if (!canvas || !sk.win) return RET_OK;
    off = sk_off(), r0 = off < 0 ? 0 : off / SE_ROW_H, r1 = (off + SE_LIST_H - 1) / SE_ROW_H;
    if (r1 > sk.nrow - 1) r1 = sk.nrow - 1;
    end = sk.mode == SK_ALBUM || sk.mode == SK_JOB ? SK_PILL_Y - SE_LIST_Y - 8 : SE_LIST_H; /* the pills' ground */
    I(canvas, CANVAS_OY) += off;
    for (r = r0; r <= r1; ++r) {
        int y = r * SE_ROW_H - off;
        if (sk.press == r + 1) az_fill_h(canvas, 0, y, y + SE_ROW_H - 1, 320, LIST_PRESS, end);
        az_fill_h(canvas, SK_X, y + SE_ROW_H - 1, y + SE_ROW_H, 320 - 2 * SK_X, LIST_HAIR, end);
        if (sk.row[r].bar >= 0) {
            az_fill_h(canvas, SK_X, y + SE_ROW_H - 4, y + SE_ROW_H - 1, 320 - 2 * SK_X, SK_BAR_BG, end);
            az_fill_h(canvas, SK_X, y + SE_ROW_H - 4, y + SE_ROW_H - 1,
                      (320 - 2 * SK_X) * (sk.row[r].bar > 1000 ? 1000 : sk.row[r].bar) / 1000, SK_BAR_FG, end);
        }
    }
    for (pass = 0; pass < 2; ++pass) {
        widget_prepare_text_style(pass ? sk.st_sub : sk.st_title, canvas);
        for (r = r0; r <= r1; ++r)
            grid_text(canvas, sk_tile(r), pass, SK_X, r * SE_ROW_H - off + (pass ? LIST_SUB_Y : LIST_TITLE_Y),
                      320 - 2 * SK_X, pass ? LIST_SUB_H : LIST_TITLE_H, end);
    }
    I(canvas, CANVAS_OY) -= off;
    return RET_OK;
}
static int sk_at(void *e, int *x, int *y) { /* the row under the pointer, -1 for none that can be tapped */
    int pt[2], r;
    pt[0] = I(e, PE_X), pt[1] = I(e, PE_Y);
    widget_to_local(sk.view, pt);
    *x = pt[0], *y = pt[1];
    r = pt[1] >= 0 ? pt[1] / SE_ROW_H : -1;
    return r < sk.nrow && r >= 0 && sk.row[r].ref != -1 ? r : -1;
}
static void sk_unpress(void) {
    if (sk.press) sk.press = 0, widget_invalidate_force(sk.sv, (void *)0);
}
static int sk_on_down(void *ctx, void *e) {
    (void)ctx;
    sk.down = e ? sk_at(e, &sk.down_x, &sk.down_y) : -1;
    if (sk.down >= 0) sk.press = sk.down + 1, widget_invalidate_force(sk.sv, (void *)0);
    return RET_OK;
}
static int sk_on_up(void *ctx, void *e) {
    int x, y, r, a = sk.down;
    (void)ctx;
    sk.down = -1;
    sk_unpress();
    if (a < 0 || !e) return RET_OK;
    r = sk_at(e, &x, &y);
    x -= sk.down_x, y -= sk.down_y;
    if (r == a && x < SC_DRAG_PX && x > -SC_DRAG_PX && y < SC_DRAG_PX && y > -SC_DRAG_PX) sk_tap(r);
    return RET_OK;
}
static int sk_on_abort(void *ctx, void *e) { /* it became a drag */
    (void)ctx, (void)e;
    sk.down = -1;
    sk_unpress();
    return RET_OK;
}
static int sk_on_destroy(void *ctx, void *e) {
    (void)e;
    if (ctx != sk.win) return RET_OK;
    if (sk.timer) timer_remove(sk.timer);
    grid_free(&sk.g);
    free(sk.row), free(sk.file), free(sk.state);
    memset(&sk, 0, sizeof sk);
    return RET_OK;
}

int soulseek_open(void) {
    int ok;
    if (sk.win) return 0;
    if (access(KILL_SD, F_OK) == 0) return -1;
    memset(&sk, 0, sizeof sk);
    sk.win = window_open("m1plus_soulseek");
    if (!sk.win) return -1;
    widget_on(sk.win, EVT_DESTROY, sk_on_destroy, sk.win);
    pod_bind(sk.win, "btn_return", sk_on_back, (void *)0);
    pod_bind(sk.win, "btn_backtoplayer", pod_on_player, (void *)0);
    sk.field = pod_bind(sk.win, "sk_field", sk_on_field, (void *)0);
    sk.pill[0] = pod_bind(sk.win, "sk_pill0", sk_on_pill, (void *)0);
    sk.pill[1] = pod_bind(sk.win, "sk_pill1", sk_on_pill, (void *)1);
    sk.head = widget_lookup(sk.win, "sk_head", 1), sk.sub = widget_lookup(sk.win, "sk_sub", 1);
    sk.list = widget_lookup(sk.win, "sk_listview", 1), sk.sv = widget_lookup(sk.win, "sk_scrollview", 1);
    sk.view = widget_lookup(sk.win, "sk_view", 1);
    sk.status = widget_lookup(sk.win, "sk_status", 1), sk.hint = widget_lookup(sk.win, "sk_hint", 1);
    sk.st_title = widget_lookup(sk.win, "label_row_title", 1), sk.st_sub = widget_lookup(sk.win, "label_row_sub", 1);
    sk.row = calloc(SK_ROWS, sizeof *sk.row), sk.file = calloc(SK_FILE, 1), sk.state = calloc(SK_STATE, 1);
    ok = sk.field && sk.pill[0] && sk.pill[1] && sk.head && sk.sub && sk.list && sk.sv && sk.view && sk.status &&
         sk.hint && sk.st_title && sk.st_sub && sk.row && sk.file && sk.state &&
         grid_init(&sk.g, sk.win, SK_TILES, 8, 0);
    if (ok) {
        widget_on(sk.view, EVT_POINTER_DOWN, sk_on_down, (void *)0);
        widget_on(sk.view, EVT_POINTER_UP, sk_on_up, (void *)0);
        widget_on(sk.view, EVT_POINTER_ABORT, sk_on_abort, (void *)0);
        widget_on(sk.view, EVT_AFTER_PAINT, sk_on_paint, (void *)0);
        label_set_line_wrap(sk.hint, 1);
        widget_set_prop_bool(sk.hint, "word_wrap", 1);
        sk.down = -1;
        sk.timer = timer_add(sk_tick, (void *)0, SK_TICK_MS);
    }
    if (!ok || !sk.timer) {
        navigator_back(); /* an asset that is not ours, or no memory: the destroy handler frees what exists */
        return -1;
    }
    sk_state();
    sk_sync();
    sk_tick((void *)0); /* starts the program */
    return 0;
}
