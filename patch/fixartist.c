/* Fix Artists (Settings > Developer, docs/modules/fixartists.md): one artist name for all songs of an album.
 *
 * MIT licence (see LICENSE).
 *
 * The files are read and written by /usr/bin/m1plus-tagfix (tagfix/tagfix.c), a process of its own; the page writes the song list into FA_DIR, starts it and polls its report.
 * Update Library skips a song it knows by name and path, so the new names are written into the player's database here, with stock's own query function (fa_apply). The report of a
 * merge lies on the card until that is done: when the page is gone, the status bar's 1 s tick does it (fixart_tick), and after a power cut the next opening of the page.
 *
 * The modes: the albums with FLAC songs, the newest first (FA_ALBUMS); the names the songs of one carry (FA_NAMES); what a merge changes (FA_PLAN); the work and its result (FA_RUN).
 */
#include "offsets.inc"
#include "stock.h"
#include "common.h"
#include "covercache.h"
#include "fixartist.h"
#include "home.h"
#include "i18n.h"
#include "keyboard.h"
#include "rowlist.h"
#include "search.h"

#define I(w, off) (*(int *)((char *)(w) + (off)))

static struct {
    int on, wait;
} fa_run __attribute__((section(".scratch")));

typedef struct {
    char *path, *album, *artist; /* one string each; path: of one of its songs */
    int names; /* different artists among its songs, as the database has them */
} fa_album_t;

static struct {
    void *win, *field, *head, *sub, *status, *hint, *pill[2];
    unsigned timer;
    rl_t l;
    fa_album_t *album;
    int nalbum, cur, off, mode;
    char *file; /* the report, FA_FILE bytes */
    char query[KB_MAX + 1], name[KB_MAX_LONG + 1], hintbuf[64];
    int guests, titles; /* the guests go into the titles; how many titles change */
    int songs, flacs;
    int busy, undo, ticks; /* the program works for this page; it undoes; how long it was not seen */
    const char *who[FA_NAMES_MAX]; /* the names in view, whole (in file): a row's text may be cut */
    const char *stop; /* why this album cannot be merged now */
} fa __attribute__((section(".scratch")));

/* ---- text helpers ---- */

static const char *fa_field(char **p) { /* the next tab-separated field of a line, ended with a NUL */
    char *s = *p, *e = s;
    if (!*s) return "";
    while (*e && *e != '\t') ++e;
    *p = *e ? e + 1 : e;
    *e = 0;
    return s;
}
static char *fa_line(char **p) {
    char *s = *p, *e = s;
    if (!*s) return (char *)0;
    while (*e && *e != '\n') ++e;
    *p = *e ? e + 1 : e;
    *e = 0;
    return s;
}
static int fa_low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int fa_has(const char *s, const char *q) { /* q in s, but for ASCII case */
    int i;
    for (; *s; ++s) {
        for (i = 0; q[i] && fa_low(s[i]) == fa_low(q[i]); ++i) {
        }
        if (!q[i]) return 1;
    }
    return !*q;
}
static int fa_len(const char *s) {
    int n = 0;
    while (s[n]) ++n;
    return n;
}
/* The length of an album's folder in a song's path: without the file name and without a last folder "CD 1", "Disc 2". */
static int fa_root(const char *path) {
    static const char *const DISC[] = {"cd", "disc", "disk"};
    int n = fa_len(path), m, i, k;
    while (n > 0 && path[n - 1] != '/') --n;
    for (m = n - 1; m > 0 && path[m - 1] != '/'; --m) {
    }
    for (i = 0; m > 0 && i < 3; ++i) {
        for (k = 0; DISC[i][k] && fa_low(path[m + k]) == DISC[i][k]; ++k) {
        }
        if (DISC[i][k]) continue;
        while (path[m + k] == ' ' || path[m + k] == '-' || path[m + k] == '_') ++k;
        if (path[m + k] >= '0' && path[m + k] <= '9') return m;
    }
    return n;
}
static int fa_same_root(const char *a, const char *b) {
    int n = fa_root(a), i;
    if (n != fa_root(b)) return 0;
    for (i = 0; i < n && a[i] == b[i]; ++i) {
    }
    return i == n;
}
static char *fa_quote(char *o, char *end,
                      const char *s) { /* an SQL string; the caller has made room (2 bytes for each and 2) */
    *o++ = '\'';
    for (; *s && o < end - 3; ++s) {
        if (*s == '\'') *o++ = '\'';
        *o++ = *s;
    }
    *o++ = '\'';
    *o = 0;
    return o;
}
static char *fa_cat(char *o, const char *s) {
    while (*s) *o++ = *s++;
    *o = 0;
    return o;
}

/* ---- the report and the database ---- */

static int fa_read(const char *path, char *out, int cap) {
    int fd = open(path, O_RDONLY, 0), n = 0, r;
    if (fd < 0) return 0;
    while (n < cap - 1 && (r = read(fd, out + n, (unsigned)(cap - 1 - n))) > 0) n += r;
    close(fd);
    out[n] = 0;
    return n;
}
static int fa_ended(const char *s, int n) {
    return n >= 2 && s[n - 2] == 'D' && s[n - 1] == '\n' && (n == 2 || s[n - 3] == '\n');
}
static int fa_running(void) { return proc_running(FA_DIR "/pid", "m1plus-tagfix"); }

/* The covers are cached under the artist's and the album's name: the picture follows the new name. */
static void fa_cover(const char *path, const char *artist) {
    const char *const one[1] = {path};
    char old[80], new[80];
    void *rows = cc_song_rows(one, 1), *rec = rows ? deque_at(rows, 0) : (void *)0;
    if (rec) {
        cc_path(old, sizeof old, cc_key_of(cc_str(rec, REC_ARTIST), cc_str(rec, REC_ALBUM)), "");
        cc_path(new, sizeof new, cc_key_of(artist, cc_str(rec, REC_ALBUM)), "");
        if (strcmp(old, new) && cc_file_size(old) > 0 && cc_file_size(new) <= 0) rename(old, new);
    }
    cc_song_rows_done();
}
/* The changed songs of a report into every table that has songs. The report is taken apart. 0: the library itself could not be written. */
static int fa_apply_lines(char *file) {
    static const char *const TABLE[] = {"songtable", "myfav", "recentplay", "oftenplay", "playlist"};
    int n = fa_len(file), cap = 0, ok = 1, i, t;
    char *p = file, *l, *sql, *o;
    for (i = 0; i < n; ++i) /* the F lines: each at most twice as long in SQL, and the words around it */
        if (file[i] == 'F' && (!i || file[i - 1] == '\n')) cap += 200;
    if (!cap) return 1;
    cap += 2 * n + 64;
    sql = calloc((unsigned)cap, 1);
    if (!sql) return 0;
    char *copy = calloc((unsigned)n + 1, 1);
    if (!copy) {
        free(sql);
        return 0;
    }
    for (t = 0; t < (int)(sizeof TABLE / sizeof *TABLE); ++t) {
        char *end = sql + cap;
        memcpy(copy, file, (unsigned)n + 1);
        p = copy, o = fa_cat(sql, "begin;");
        while ((l = fa_line(&p))) {
            const char *path, *artist, *album, *title;
            if (*fa_field(&l) != 'F') continue;
            path = fa_field(&l), artist = fa_field(&l), album = fa_field(&l), title = fa_field(&l);
            if (!*path) continue;
            if (!t) fa_cover(path, artist);
            o = fa_quote(fa_cat(fa_cat(fa_cat(o, "update "), TABLE[t]), " set songer="), end, artist);
            o = fa_quote(fa_cat(o, ",albumsonger="), end, album);
            if (*title) o = fa_quote(fa_cat(o, ",name="), end, title);
            o = fa_cat(fa_quote(fa_cat(o, " where fileurl="), end, path), ";");
        }
        fa_cat(o, "commit;");
        if (toolsQueryDbTable(STOCK_DB_PATH, sql, STOCK_SONG_ROW, 0) < 0 &&
            !t) { /* (a table that is not there yet: nothing to change) */
            ok = 0;
            break;
        }
    }
    free(copy), free(sql);
    return ok;
}
/* A finished report on the card: into the database, then away. 1 done or nothing to do, 0 it still runs, -1 failed (it stays for the next time). */
static int fa_apply(void) {
    char *b;
    int n, ok;
    if (access(FA_RESULT, F_OK) != 0) return fa_running() ? 0 : 1;
    if (fa_running()) return 0;
    b = calloc(FA_FILE, 1);
    if (!b) return -1;
    n = fa_read(FA_RESULT, b, FA_FILE);
    ok = !n || fa_apply_lines(b);
    free(b);
    if (!ok) return -1;
    unlink(FA_RESULT);
    return 1;
}
void fixart_tick(void) {
    if (!fa_run.on || --fa_run.wait > 0) {
        if (fa_run.on) reset_poweroptions_timer(1, 1, 0);
        return;
    }
    fa_run.wait = FA_CHECK;
    reset_poweroptions_timer(1, 1, 0);
    if (!fa.busy && fa_apply()) fa_run.on = 0; /* the page does it itself while it shows the work */
}

static int fa_start(const char *mode, const char *name, const char *const *path, int n) {
    char cmd[256];
    int fd, i, ok, fix = mode[0] == 'f' || mode[0] == 'u';
    mkdir(FA_DIR, 0755);
    if (fa_running()) return 0;
    unlink(FA_OUT);
    fd = open(FA_DIR "/in", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return 0;
    ok = write(fd, name, (unsigned)fa_len(name)) >= 0 && write(fd, fa.guests ? "\n1\n" : "\n0\n", 3) == 3;
    for (i = 0; ok && i < n; ++i)
        ok = write(fd, path[i], (unsigned)fa_len(path[i])) == fa_len(path[i]) && write(fd, "\n", 1) == 1;
    close(fd);
    if (!ok) return 0;
    if (fix) mkdir(CARD_DIR, 0755);
    snprintf(cmd, sizeof cmd, "/usr/bin/m1plus-tagfix %s " FA_DIR "/in %s " FA_UNDO " >/dev/null 2>&1 </dev/null &",
             mode, fix ? FA_RESULT : FA_OUT);
    system(cmd);
    fa.busy = 1, fa.ticks = 0;
    if (fix) fa_run.on = 1, fa_run.wait = FA_CHECK;
    return 1;
}

/* ---- the albums ---- */

static void fa_albums_free(void) {
    int i;
    for (i = 0; i < fa.nalbum; ++i) free(fa.album[i].path), free(fa.album[i].album), free(fa.album[i].artist);
    free(fa.album);
    fa.album = (fa_album_t *)0, fa.nalbum = 0;
}
/* One row for an album name in a folder (stock's own list has one for a name, wherever the songs are): two albums called "Greatest Hits" are two. */
static void fa_albums(void) {
    static const char sql[] =
        "select id,filename,fileurl,album,songer,style,name,composer,albumsonger,year,count(distinct "
        "songer),cd_num,time,time_end,time_create,Initial,bitdepth,samprate"
        " from songtable where fileurl like '%.flac' and ifnull(album,'')<>''"
        " group by album collate nocase,rtrim(fileurl,replace(fileurl,'/','')) order by max(id) desc";
    void *dq = (void *)0;
    int i, j, n;
    fa_albums_free();
    if (toolsQueryDbTable(STOCK_DB_PATH, sql, STOCK_SONG_ROW, 0) >= 0) dq = *(void **)PDEQ_TOOLS_TMP;
    n = dq ? (int)deque_size(dq) : 0;
    if (n > FA_MAX) n = FA_MAX;
    fa.album = n ? calloc((unsigned)n, sizeof *fa.album) : (fa_album_t *)0;
    for (i = 0; fa.album && i < n; ++i) {
        void *rec = deque_at(dq, (unsigned)i);
        const char *path = cc_str(rec, REC_PATH), *album = cc_str(rec, REC_ALBUM);
        fa_album_t *a = &fa.album[fa.nalbum];
        for (j = 0; j < fa.nalbum; ++j) /* the discs of one album */
            if (!cc_nocase(fa.album[j].album, album) && fa_same_root(fa.album[j].path, path)) break;
        if (j < fa.nalbum) {
            if (I(rec, REC_TRACK) > fa.album[j].names) fa.album[j].names = I(rec, REC_TRACK);
            continue;
        }
        a->path = strdup(path), a->album = strdup(album), a->artist = strdup(cc_str(rec, REC_ARTIST)),
        a->names = I(rec, REC_TRACK);
        ++fa.nalbum;
        if (!a->path || !a->album || !a->artist) {
            free(a->path), free(a->album), free(a->artist);
            --fa.nalbum;
            break;
        }
    }
    cc_song_rows_done();
}
/* The album's songs to the program, for `mode`; 0 when it does not start (fa.stop may say why). */
static int fa_songs(const char *mode) {
    const fa_album_t *a = &fa.album[fa.cur];
    char *sql = calloc((unsigned)(2 * fa_len(a->album) + 100), 1), *end;
    void *dq = (void *)0, *playing = cc_playing();
    const char **path;
    int i, n, np = 0, ok = 0;
    fa.stop = (const char *)0;
    if (!sql) return 0;
    end = sql + 2 * fa_len(a->album) + 90;
    fa_cat(fa_quote(fa_cat(sql, "select * from songtable where album="), end, a->album), " collate nocase");
    if (toolsQueryDbTable(STOCK_DB_PATH, sql, STOCK_SONG_ROW, 0) >= 0) dq = *(void **)PDEQ_TOOLS_TMP;
    free(sql);
    n = dq ? (int)deque_size(dq) : 0;
    path = n ? calloc((unsigned)n, sizeof *path) : (const char **)0;
    for (i = 0; path && i < n; ++i) {
        void *rec = deque_at(dq, (unsigned)i);
        const char *p = cc_str(rec, REC_PATH);
        if (!fa_same_root(p, a->path)) continue;
        if (I(rec, REC_CUE_START) || I(rec, REC_CUE_END)) fa.stop = "One file with a CUE sheet can't be changed";
        if (playing && !strcmp(cc_str(playing, REC_PATH), p)) fa.stop = "It is playing. Play something else first";
        path[np++] = p;
    }
    if (np > FA_SONGS) fa.stop = "Too many songs";
    if (np && !fa.stop) ok = fa_start(mode, fa.name, path, np);
    free(path);
    cc_song_rows_done();
    return ok;
}

/* ---- the page ---- */

static void fa_show(void *w, int on) {
    widget_set_visible(w, on, 0);
    widget_set_sensitive(w, on);
}
static void fa_label(void *w, const char *text) {
    widget_set_text_utf8(w, text);
    widget_set_visible(w, *text != 0, 0);
}
static void fa_pills(const char *a, const char *b) {
    fa_show(fa.pill[0], a != 0), fa_show(fa.pill[1], b != 0);
    if (a) widget_set_text_utf8(fa.pill[0], a), widget_resize(fa.pill[0], b ? RL_PILL_W : 288, RL_PILL_H);
    if (b) widget_set_text_utf8(fa.pill[1], b);
}
static void fa_rows_albums(void) {
    int i;
    rl_row_t *r;
    if (!fa.query[0] && access(FA_UNDO, F_OK) == 0)
        rl_pair(&fa.l, FA_REF_UNDO, "Undo last merge", "Puts the old tags back");
    for (i = 0; i < fa.nalbum; ++i) {
        const fa_album_t *a = &fa.album[i];
        if (!fa_has(a->album, fa.query) && !fa_has(a->artist, fa.query)) continue;
        if (!(r = rl_add(&fa.l, i))) break;
        snprintf(r->title, sizeof r->title, "%s", a->album);
        if (a->names > 1)
            snprintf(r->sub, sizeof r->sub, "%d artists \xc2\xb7 %s", a->names, a->artist);
        else
            snprintf(r->sub, sizeof r->sub, "%s", a->artist);
    }
}
/* The program's answer into rows: list, plan, or the errors of a merge. Returns how many songs were changed. */
static int fa_rows_report(void) {
    char *p = fa.file, *l;
    int done = 0, i = 0;
    fa.titles = 0;
    while ((l = fa_line(&p))) {
        char kind = *fa_field(&l), sub[40];
        if (kind == 'B')
            fa.songs = atoi(fa_field(&l)), fa.flacs = atoi(fa_field(&l));
        else if (kind == 'N') {
            int n = atoi(fa_field(&l));
            if (n)
                snprintf(sub, sizeof sub, "%d song%s", n, n == 1 ? "" : "s");
            else
                snprintf(sub, sizeof sub, "The album artist");
            if (i < FA_NAMES_MAX) fa.who[i] = fa_field(&l), rl_pair(&fa.l, i, fa.who[i], sub), ++i;
        } else if (kind == 'T') {
            const char *old = fa_field(&l);
            rl_pair(&fa.l, -1, fa_field(&l), old), ++fa.titles;
        } else if (kind == 'F')
            ++done;
        else if (kind == 'E') {
            const char *path = fa_field(&l), *name = path;
            for (; *path; ++path)
                if (*path == '/') name = path + 1;
            rl_pair(&fa.l, -1, *name ? name : "Nothing was changed", fa_field(&l));
        }
    }
    return done;
}
static void fa_sync(void) {
    const char *t = "", *h = "";
    int foot = 0, n, done = 0, total = 0;
    fa.l.n = 0;
    fa_show(fa.field, fa.mode == FA_ALBUMS);
    widget_set_text_utf8(fa.field, fa.query[0] ? fa.query : TR("Search"));
    fa_label(fa.head, fa.mode == FA_ALBUMS ? "" : fa.undo ? "Undo last merge" : fa.album[fa.cur].album);
    fa_label(fa.sub, fa.mode == FA_NAMES                                     ? "Which artist for all songs?"
                     : fa.mode == FA_PLAN || (fa.mode == FA_RUN && !fa.undo) ? fa.name
                                                                             : "");
    fa_pills((char *)0, (char *)0);
    if (fa.mode == FA_ALBUMS) {
        fa_rows_albums();
        if (!fa.l.n)
            t = fa.query[0] ? "Nothing found" : "No FLAC albums", h = fa.query[0] ? "" : "Run Update Library first";
    } else if (fa.stop)
        t = "Not now", h = fa.stop;
    else if (fa.busy) {
        t = fa.mode != FA_RUN ? "Reading tags\xe2\x80\xa6" : fa.undo ? "Undoing\xe2\x80\xa6" : "Merging\xe2\x80\xa6";
        if (fa.mode == FA_RUN && fa.file[0] == 'P') {
            char *p = fa.file + 2;
            done = atoi(fa_field(&p)), total = atoi(p);
            snprintf(fa.hintbuf, sizeof fa.hintbuf, "%d of %d songs", done, total), h = fa.hintbuf;
        }
    } else if (fa.mode == FA_NAMES) {
        fa_rows_report();
        rl_pair(&fa.l, FA_REF_TYPE, "Another name\xe2\x80\xa6", "Type it yourself");
    } else if (fa.mode == FA_PLAN) {
        rl_row_t *r = rl_add(&fa.l, -1);
        fa_rows_report();
        if (r) {
            snprintf(r->title, sizeof r->title, "%s", fa.name);
            snprintf(r->sub, sizeof r->sub, "Artist of all %d songs", fa.flacs);
        }
        if (fa.flacs < fa.songs) {
            char s[40];
            snprintf(s, sizeof s, "%d left as they are", fa.songs - fa.flacs);
            rl_pair(&fa.l, -1, s, "Not readable as FLAC");
        }
        foot = 1;
        fa_pills(fa.flacs ? "Merge Artists" : (char *)0, fa.titles   ? "Keep Titles"
                                                         : fa.guests ? (char *)0
                                                                     : "Add Guests");
    } else {
        rl_row_t *r = rl_add(&fa.l, -1);
        n = fa_rows_report();
        if (r)
            snprintf(r->title, sizeof r->title, "%d song%s changed", n, n == 1 ? "" : "s"),
                snprintf(r->sub, sizeof r->sub,
                         fa.undo ? "The old tags are back" : "Undo is at the top of the album list");
        foot = 1;
        fa_pills("Done", (char *)0);
    }
    fa_label(fa.status, t), fa_label(fa.hint, h);
    rl_layout(&fa.l, foot ? RL_FOOT : SE_BOTTOM, foot ? RL_PILL_Y - SE_LIST_Y - 8 : SE_LIST_H);
}
static void fa_go(int mode, int off) {
    fa.mode = mode;
    rl_unpress(&fa.l);
    fa_sync();
    rl_scroll(&fa.l, off);
}
static void fa_ask(int mode, const char *cmd) { /* a mode that starts with the program's answer */
    fa.file[0] = 0;
    if (!fa_songs(cmd) && !fa.stop) fa.stop = "Try again in a moment";
    fa_go(mode, 0);
}
static void fa_home(int again) { /* the albums, read anew after a change */
    fa.stop = (const char *)0, fa.undo = 0;
    if (again) fa_albums(), fa.off = 0;
    fa_go(FA_ALBUMS, fa.off);
}

static int fa_tick(const void *timer) {
    int fix = fa.mode == FA_RUN, n, r;
    (void)timer;
    if (!fa.win || !fa.busy) return RET_REPEAT;
    n = fa_read(fix ? FA_RESULT : FA_OUT, fa.file, FA_FILE);
    if (!fa_ended(fa.file, n)) {
        if (fa_running() || ++fa.ticks < FA_PATIENCE) {
            if (fix && n) fa_sync();
            return RET_REPEAT;
        }
        if (!fix || !n) { /* it did not start, or was ended */
            fa.busy = 0, fa.stop = "Try again in a moment";
            if (fix) fa_run.on = 0;
            fa_sync();
            return RET_REPEAT;
        }
    }
    if (fix) { /* the names into the database, before the page says that it is done */
        r = fa_apply();
        if (!r) return RET_REPEAT;
        fa_run.on = 0;
        if (r < 0) fa.stop = "The library could not be updated. Open this page again";
    }
    fa.busy = 0;
    fa_sync();
    return RET_REPEAT;
}

static void fa_searched(const char *text) {
    if (!fa.win) return;
    snprintf(fa.query, sizeof fa.query, "%s", text);
    fa_go(FA_ALBUMS, 0);
}
static void fa_named(const char *text) {
    if (!fa.win || fa.mode != FA_NAMES || !*text) return;
    snprintf(fa.name, sizeof fa.name, "%s", text);
    fa.guests = 1;
    fa_ask(FA_PLAN, "plan");
}
static int fa_on_field(void *ctx, void *e) {
    (void)ctx, (void)e;
    keyboard_open(TR("Search"), "Album or artist", fa.query[0] ? fa.query : (char *)0, fa_searched, (kb_cancel_fn)0, 0);
    return RET_OK;
}
static int fa_on_back(void *ctx, void *e) {
    if (fa.mode == FA_RUN && fa.busy) return RET_OK; /* the work is short, and its end is worth seeing */
    if (fa.mode == FA_PLAN)
        fa_ask(FA_NAMES, "list");
    else if (fa.mode != FA_ALBUMS)
        fa_home(fa.mode == FA_RUN);
    else if (fa.query[0])
        fa.query[0] = 0, fa_go(FA_ALBUMS, 0);
    else
        return pod_on_back(ctx, e);
    return RET_OK;
}
static int fa_on_pill(void *ctx, void *e) {
    (void)e;
    if (fa.busy) return RET_OK;
    if (fa.mode == FA_RUN)
        fa_home(1);
    else if (fa.mode == FA_PLAN && ctx)
        fa.guests = !fa.guests, fa_ask(FA_PLAN, "plan");
    else if (fa.mode == FA_PLAN)
        fa_ask(FA_RUN, "fix");
    return RET_OK;
}
static void fa_tap(int r) {
    int ref = fa.l.row[r].ref;
    if (fa.mode == FA_ALBUMS && ref == FA_REF_UNDO) {
        void *playing = cc_playing();
        fa.undo = 1, fa.file[0] = 0, fa.stop = (const char *)0;
        if (!fa_start("undo", playing ? cc_str(playing, REC_PATH) : "", (const char *const *)0, 0))
            fa.stop = "Try again in a moment";
        fa_go(FA_RUN, 0);
    } else if (fa.mode == FA_ALBUMS) {
        fa.off = rl_off(&fa.l), fa.cur = ref, fa.name[0] = 0;
        fa_ask(FA_NAMES, "list");
    } else if (fa.mode == FA_NAMES && ref == FA_REF_TYPE)
        keyboard_open(TR("Fix Artists"), "Artist", r && fa_len(fa.who[0]) <= KB_MAX_LONG ? fa.who[0] : (char *)0,
                      fa_named, (kb_cancel_fn)0, KB_LONG);
    else if (fa.mode == FA_NAMES) {
        if (fa_len(fa.who[ref]) < (int)sizeof fa.name)
            fa_named(fa.who[ref]); /* a longer one would be cut in the files */
    }
}
static int fa_on_destroy(void *ctx, void *e) {
    (void)e;
    if (ctx != fa.win) return RET_OK;
    if (fa.timer) timer_remove(fa.timer);
    rl_free(&fa.l);
    fa_albums_free();
    free(fa.file);
    memset(&fa, 0, sizeof fa);
    return RET_OK;
}

int fixart_open(void) {
    int ok;
    if (fa.win) return 0;
    if (access(KILL_SD, F_OK) == 0) return -1;
    memset(&fa, 0, sizeof fa);
    fa.win = window_open("m1plus_fixart");
    if (!fa.win) return -1;
    widget_on(fa.win, EVT_DESTROY, fa_on_destroy, fa.win);
    pod_bind(fa.win, "btn_return", fa_on_back, (void *)0);
    pod_bind(fa.win, "btn_backtoplayer", pod_on_player, (void *)0);
    fa.field = pod_bind(fa.win, "fa_field", fa_on_field, (void *)0);
    fa.pill[0] = pod_bind(fa.win, "fa_pill0", fa_on_pill, (void *)0);
    fa.pill[1] = pod_bind(fa.win, "fa_pill1", fa_on_pill, (void *)1);
    fa.head = widget_lookup(fa.win, "fa_head", 1), fa.sub = widget_lookup(fa.win, "fa_sub", 1);
    fa.status = widget_lookup(fa.win, "fa_status", 1), fa.hint = widget_lookup(fa.win, "fa_hint", 1);
    fa.file = calloc(FA_FILE, 1);
    ok = rl_open(&fa.l, fa.win, "fa_view", "fa_scrollview", FA_MAX + 1, fa_tap) && fa.field && fa.pill[0] &&
         fa.pill[1] && fa.head && fa.sub && fa.status && fa.hint && fa.file;
    if (ok) fa.timer = timer_add(fa_tick, (void *)0, FA_TICK_MS);
    if (!ok || !fa.timer) {
        navigator_back(); /* an asset that is not ours, or no memory: the destroy handler frees what exists */
        return -1;
    }
    label_set_line_wrap(fa.hint, 1);
    widget_set_prop_bool(fa.hint, "word_wrap", 1);
    if (fa_apply() == 0) fa_run.on = 1, fa_run.wait = FA_CHECK; /* one that was cut short, or still runs */
    fa_albums();
    fa_sync();
    return 0;
}
