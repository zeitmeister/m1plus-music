/* The player's Soulseek program: does what the Soulseek page (patch/soulseek.c) asks for, in a process of its own (docs/modules/soulseek.md "On the player").
 *
 * MIT licence (see LICENSE).
 *
 * The page writes commands into a FIFO and reads small text files; neither side ever waits for the other, and nothing that goes wrong here can take the player's own program down. It gives
 * way to the player: low priority, and the first to go when memory runs out. It leaves by itself when the page is closed and nothing is left to download.
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include "slsk.h"
#include "tags.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_ROWS 60 /* results shown */
#define MAX_JOBS 12
#define MAX_ALT 6 /* other users kept for an album */
#define MAX_SONGS 100 /* of one folder */
#define LOG_MAX 262144

static struct {
    char user[SLSK_USER_MAX], password[128], format[8], server[128], library[200];
    int port, listen, local, window, stall,
        away; /* seconds: of a search; without a byte before another user is tried; without the page before leaving */
} conf = {.server = "server.slsknet.org",
          .library = "/mnt/mmc/music",
          .port = 2242,
          .listen = 2234,
          .window = 15,
          .stall = 180,
          .away = 20};

struct song {
    char *path;
    uint64_t size;
};
struct source { /* one user's copy of the album; songs[i] is the same song in every source of a job */
    char user[SLSK_USER_MAX];
    struct song *songs;
};
enum jstate { J_WAIT, J_QUEUE, J_LOAD, J_DONE, J_FAILED, J_ASK }; /* the page reads the numbers */
struct job {
    unsigned id, n, nsrc, at; /* at: the source in use */
    enum jstate state;
    char title[200], text[200];
    struct source src[MAX_ALT];
    struct slsk_dl **dl; /* n songs and the cover; NULL: not asked for now */
    char **file; /* the finished ones, on our side */
    uint64_t have, seen;
    double t_byte, t_rate, rate;
    struct slsk_album *albums;
    unsigned nalbums, album;
    int moved;
};
struct row { /* a line of the results: the best user's folder; the same album of others hangs below it */
    const struct slsk_folder *f;
    const struct slsk_file **songs; /* by name */
    int next; /* the next copy, -1 */
    int shown;
};

static struct slsk *s;
static struct job *jobs[MAX_JOBS];
static unsigned njobs, next_id = 1;
static struct row *rows;
static unsigned nrows, shown[MAX_ROWS], nshown, gen;
static const char *log_path, *outdir, *dir;
static double t_start, t_here, t_search, t_open, t_online, t_written;
static int link_state, searching, dirty = 1, fatal; /* link_state: 0 connecting, 1 online, 2 cannot */
static char link_text[160];
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig, stop = 1; }
static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
/* Opened for each line: no open file on the card in between. */
__attribute__((format(printf, 1, 2))) static void note(const char *fmt, ...) {
    FILE *f = fopen(log_path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "%7.1f  ", seconds() - t_start);
    vfprintf(f, fmt, ap), fputc('\n', f);
    va_end(ap);
    fclose(f);
}
static const char *base(const char *path) {
    const char *b = strrchr(path, '\\');
    return b ? b + 1 : path;
}
static void copy(char *out, size_t cap, const char *in) { snprintf(out, cap, "%s", in); }

static char usb_dir[200] = "/sys/kernel/config/usb_gadget/storage_demo";
static int read_conf(const char *path) {
    char line[512];
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *k = line, *v = strchr(line, '=');
        if (!strncmp(k, "\xef\xbb\xbf", 3)) k += 3; /* some editors start a file with this */
        while (isspace((unsigned char)*k)) k++;
        if (*k == '#' || !v) continue;
        *v++ = 0;
        for (char *e = k + strlen(k); e > k && isspace((unsigned char)e[-1]);) *--e = 0;
        while (isspace((unsigned char)*v)) v++;
        for (char *e = v + strlen(v); e > v && isspace((unsigned char)e[-1]);) *--e = 0;
        if (!strcasecmp(k, "user"))
            copy(conf.user, sizeof conf.user, v);
        else if (!strcasecmp(k, "password"))
            copy(conf.password, sizeof conf.password, v);
        else if (!strcasecmp(k, "format"))
            copy(conf.format, sizeof conf.format, v);
        else if (!strcasecmp(k, "library"))
            copy(conf.library, sizeof conf.library, v);
        else if (!strcasecmp(k, "server"))
            copy(conf.server, sizeof conf.server, v);
        else if (!strcasecmp(k, "port"))
            conf.port = atoi(v);
        else if (!strcasecmp(k, "listen"))
            conf.listen = atoi(v);
        else if (!strcasecmp(k, "local"))
            conf.local = atoi(v);
        else if (!strcasecmp(k, "window"))
            conf.window = atoi(v);
        else if (!strcasecmp(k, "stall"))
            conf.stall = atoi(v);
        else if (!strcasecmp(k, "usb"))
            copy(usb_dir, sizeof usb_dir, v);
        else if (!strcasecmp(k, "away"))
            conf.away = atoi(v);
    }
    fclose(f);
    return 0;
}

/* ---- the files the page reads ---- */

static FILE *out_open(void) {
    char p[300];
    snprintf(p, sizeof p, "%s/tmp", dir);
    return fopen(p, "w");
}
static void out_close(FILE *f, const char *name) { /* whole or not at all */
    char p[300], q[300];
    snprintf(p, sizeof p, "%s/tmp", dir), snprintf(q, sizeof q, "%s/%s", dir, name);
    int bad = ferror(f);
    if (fclose(f) || bad || rename(p, q)) unlink(p);
}
static void put_text(FILE *f, const char *t) { /* a tab-separated field */
    char b[300];
    slsk_clean(b, sizeof b, t);
    fprintf(f, "\t%s", b);
}
static void last_folder(char *out, size_t cap, const char *path, size_t dirlen) {
    size_t e = dirlen ? dirlen - 1 : 0, b = e;
    while (b && path[b - 1] != '\\') b--;
    snprintf(out, cap, "%.*s", (int)(e - b), path + b);
    /* "CD1" says nothing: the folder above goes in front */
    if (b > 1 && e - b < 8 && (!strncasecmp(out, "cd", 2) || !strncasecmp(out, "dis", 3))) {
        size_t a = b - 1;
        while (a && path[a - 1] != '\\') a--;
        snprintf(out, cap, "%.*s", (int)(e - a), path + a);
        for (char *p = out; *p; p++)
            if (*p == '\\') *p = ' ';
    }
}
static const char *ext(const char *path) {
    const char *e = strrchr(base(path), '.');
    return e ? e + 1 : "";
}
static unsigned songs_done(const struct job *j) {
    unsigned n = 0;
    for (unsigned i = 0; i < j->n; i++) n += j->file[i] != NULL;
    return n;
}
static void write_state(void) {
    FILE *f = out_open();
    if (!f) return;
    unsigned answers = s ? slsk_stats(s)->replies : 0;
    fprintf(f, "S\t%d\t%d\t%u\t%u\t%u", link_state, searching, gen, nshown, answers);
    put_text(f, link_text), fputc('\n', f);
    for (unsigned i = 0; i < njobs; i++) {
        struct job *j = jobs[i];
        uint64_t all = 0;
        unsigned place = 0;
        for (unsigned k = 0; k < j->n; k++) {
            all += j->src[j->at].songs[k].size;
            struct slsk_dl *d = j->dl[k];
            if (d && d->state == DL_QUEUED && d->place && (!place || d->place < place)) place = d->place;
        }
        fprintf(f, "J\t%u\t%d\t%u\t%u\t%u\t%u\t%u\t%u\t%u", j->id, (int)j->state, songs_done(j), j->n,
                (unsigned)(j->have >> 10), (unsigned)(all >> 10), (unsigned)(j->rate / 1000), place,
                j->nsrc > j->at + 1 ? j->nsrc - j->at - 1 : 0);
        put_text(f, j->title), put_text(f, j->nsrc ? j->src[j->at].user : ""), put_text(f, j->text), fputc('\n', f);
        if (j->state == J_ASK)
            for (unsigned k = 0; k < j->albums[j->album].nchoices; k++)
                fprintf(f, "C\t%u", j->id), put_text(f, j->albums[j->album].choices[k]), fputc('\n', f);
    }
    out_close(f, "state");
    dirty = 0, t_written = seconds();
}
static void write_results(void) {
    FILE *f = out_open();
    if (!f) return;
    for (unsigned i = 0; i < nshown; i++) {
        const struct row *r = &rows[shown[i]];
        const struct slsk_file *a = r->songs[0];
        uint64_t size = 0;
        unsigned users = 0;
        char t[200];
        for (unsigned k = 0; k < r->f->n; k++) size += r->songs[k]->size;
        for (int k = (int)shown[i]; k >= 0; k = rows[k].next) users++;
        last_folder(t, sizeof t, a->path, r->f->dirlen);
        fprintf(f, "R\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u", gen, r->f->n, (unsigned)(size >> 10), a->kbps, a->hz,
                a->bits, (unsigned)r->f->reply->slot_free, r->f->reply->speed / 1000, r->f->reply->queued, users);
        put_text(f, ext(a->path)), put_text(f, t[0] ? t : base(a->path)), put_text(f, r->f->reply->user),
            fputc('\n', f);
    }
    out_close(f, "results");
}
static void write_files(unsigned at) {
    FILE *f = out_open();
    if (!f) return;
    const struct row *r = &rows[shown[at]];
    fprintf(f, "O\t%u\t%u\n", gen, at);
    for (unsigned k = 0; k < r->f->n; k++) {
        fprintf(f, "F\t%u\t%u", r->songs[k]->secs, (unsigned)(r->songs[k]->size >> 10));
        put_text(f, base(r->songs[k]->path)), fputc('\n', f);
    }
    out_close(f, "files");
}

/* ---- results ---- */

static int by_name(const void *a, const void *b) {
    return strcasecmp((*(const struct slsk_file *const *)a)->path, (*(const struct slsk_file *const *)b)->path);
}
static void song_name(char *out, size_t cap, const char *path) { /* without the number in front and the extension */
    const char *b = base(path), *e = strrchr(b, '.');
    while (isdigit((unsigned char)*b) || *b == ' ' || *b == '-' || *b == '.' || *b == '_') b++;
    if (e < b) b = base(path);
    snprintf(out, cap, "%.*s", (int)(e > b ? e - b : (long)strlen(b)), b);
}
/* Two users' folders hold the same album in the same quality: song by song the same length, or without lengths the same name. */
static int same_album(const struct row *a, const struct row *b) {
    if (a->f->n != b->f->n || strcasecmp(ext(a->songs[0]->path), ext(b->songs[0]->path))) return 0;
    if (a->songs[0]->bits && b->songs[0]->bits && a->songs[0]->bits != b->songs[0]->bits) return 0;
    if (a->songs[0]->hz && b->songs[0]->hz && a->songs[0]->hz != b->songs[0]->hz) return 0;
    for (unsigned i = 0; i < a->f->n; i++) {
        const struct slsk_file *x = a->songs[i], *y = b->songs[i];
        long d = (long)x->secs - (long)y->secs;
        if (x->secs && y->secs && (d < -2 || d > 2)) return 0;
        if (!x->secs || !y->secs || a->f->n < 3) { /* few songs: their lengths alone may agree by chance */
            char p[200], q[200];
            song_name(p, sizeof p, x->path), song_name(q, sizeof q, y->path);
            if (!slsk_same(p, q)) return 0;
        }
    }
    return 1;
}
static void rows_free(void) {
    for (unsigned i = 0; i < nrows; i++) free(rows[i].songs);
    free(rows), rows = NULL, nrows = nshown = 0;
}
static void search_done(void) {
    const struct slsk_folder *f;
    unsigned n = slsk_search_end(s, &f);
    rows = calloc(n ? n : 1, sizeof *rows);
    for (int pass = 0; pass < 2 && rows; pass++) /* the format asked for first */
        for (unsigned i = 0; i < n; i++) {
            const struct slsk_file *file = &f[i].reply->files[f[i].first];
            if ((!conf.format[0] || !strcasecmp(ext(file->path), conf.format)) == pass || f[i].n > MAX_SONGS) continue;
            struct row *r = &rows[nrows];
            *r = (struct row){&f[i], malloc(f[i].n * sizeof *r->songs), -1, 0};
            if (!r->songs) continue;
            for (unsigned k = 0; k < f[i].n; k++) r->songs[k] = &file[k];
            qsort(r->songs, f[i].n, sizeof *r->songs, by_name);
            int at = -1;
            for (unsigned k = 0; k < nshown && at < 0; k++)
                if (same_album(&rows[shown[k]], r)) at = (int)shown[k];
            if (at >= 0) {
                while (rows[at].next >= 0) at = rows[at].next;
                rows[at].next = (int)nrows;
            } else if (nshown < MAX_ROWS) {
                shown[nshown++] = nrows;
            }
            nrows++;
        }
    const struct slsk_stats *st = slsk_stats(s);
    note("%u folders, %u shown | users reached so far %u of %u, not tried %u, answers %u", n, nshown, st->reached,
         st->reached + st->unreached, st->skipped, st->replies);
    write_results();
    searching = 2, dirty = 1;
}

/* ---- jobs ---- */

static void job_free(struct job *j) {
    for (unsigned i = 0; i < j->nsrc; i++) {
        for (unsigned k = 0; k < j->n && j->src[i].songs; k++) free(j->src[i].songs[k].path);
        free(j->src[i].songs);
    }
    for (unsigned k = 0; k <= j->n && j->file; k++) free(j->file[k]);
    free(j->dl), free(j->file), free(j->albums), free(j);
}
static void job_drop_downloads(struct job *j) {
    for (unsigned k = 0; k <= j->n && s; k++)
        if (j->dl[k]) slsk_forget(s, j->dl[k]);
    memset(j->dl, 0, (j->n + 1) * sizeof *j->dl);
}
static int held(const struct job *not, const struct slsk_dl *d) { /* another job has asked for this very file */
    for (unsigned i = 0; i < njobs; i++)
        for (unsigned k = 0; k <= jobs[i]->n; k++)
            if (jobs[i] != not && jobs[i]->dl[k] == d) return 1;
    return 0;
}
static void job_start(struct job *j) { /* what is still missing, from the source in use */
    struct source *u = &j->src[j->at];
    j->state = J_WAIT, j->t_byte = seconds(), j->text[0] = 0, j->rate = 0, dirty = 1;
    for (unsigned k = 0; k < j->n && s; k++)
        if (!j->file[k] && !j->dl[k]) {
            struct slsk_dl *d = slsk_get(s, u->user, u->songs[k].path, u->songs[k].size);
            if (d && !held(j, d)) j->dl[k] = d;
        }
    if (s && !j->file[j->n] && !j->dl[j->n]) j->dl[j->n] = slsk_get_cover(s, u->user, u->songs[0].path);
}
static int job_other(struct job *j, const char *why) {
    if (j->at + 1 >= j->nsrc) return 0;
    job_drop_downloads(j);
    note("%s: %s, from %s now", j->title, why, j->src[++j->at].user);
    job_start(j);
    return 1;
}
static struct job *job_new(unsigned n) {
    struct job *j;
    if (njobs == MAX_JOBS) { /* the oldest finished one gives way */
        unsigned i = 0;
        while (i < njobs && jobs[i]->state != J_DONE && jobs[i]->state != J_FAILED) i++;
        if (i == njobs) return NULL;
        job_free(jobs[i]);
        memmove(jobs + i, jobs + i + 1, (--njobs - i) * sizeof *jobs);
    }
    if (!(j = calloc(1, sizeof *j))) return NULL;
    j->n = n, j->dl = calloc(n + 1, sizeof *j->dl), j->file = calloc(n + 1, sizeof *j->file);
    if (!j->dl || !j->file) {
        job_free(j);
        return NULL;
    }
    j->id = next_id++;
    return j;
}
static void job_get(unsigned at, int one) { /* the result's folder, or one song of it */
    struct row *r = &rows[shown[at]];
    if (one >= (int)r->f->n) return;
    for (unsigned i = 0; i < njobs; i++) /* asked for already */
        if (jobs[i]->state < J_DONE && !strcmp(jobs[i]->src[0].user, r->f->reply->user) &&
            jobs[i]->n == (one < 0 ? r->f->n : 1) &&
            !strcmp(jobs[i]->src[0].songs[0].path, r->songs[one < 0 ? 0 : one]->path))
            return;
    struct job *j = job_new(one < 0 ? r->f->n : 1);
    if (!j) return;
    if (one < 0) last_folder(j->title, sizeof j->title, r->songs[0]->path, r->f->dirlen);
    if (!j->title[0]) song_name(j->title, sizeof j->title, r->songs[one < 0 ? 0 : one]->path);
    for (; r && j->nsrc < MAX_ALT; r = r->next < 0 ? NULL : &rows[r->next]) {
        struct source *u = &j->src[j->nsrc];
        int bad = 0;
        copy(u->user, sizeof u->user, r->f->reply->user);
        if (!(u->songs = calloc(j->n, sizeof *u->songs))) break;
        for (unsigned k = 0; k < j->n; k++) {
            const struct slsk_file *x = r->songs[one < 0 ? (int)k : one];
            u->songs[k] = (struct song){strdup(x->path), x->size}, bad |= !u->songs[k].path;
        }
        j->nsrc++;
        if (bad) {
            job_free(j);
            return;
        }
    }
    if (!j->nsrc) {
        job_free(j);
        return;
    }
    jobs[njobs++] = j;
    note("taking %u files from %s (%u other users have them): %s", j->n, j->src[0].user, j->nsrc - 1, j->title);
    job_start(j);
}
static void say(void *ctx, const char *text) {
    struct job *j = ctx;
    note("%s", text);
    copy(j->text, sizeof j->text, text);
}
/* The finished files into the library, album by album, until one needs an answer. */
static void job_sort(struct job *j) {
    for (; j->album < j->nalbums; j->album++) {
        struct slsk_album *a = &j->albums[j->album];
        if (!a->artist[0] && a->album[0] && a->nchoices) {
            copy(j->text, sizeof j->text, a->album);
            note("which artist? %s", a->album);
            j->state = J_ASK, dirty = 1;
            return;
        }
        j->moved += (int)slsk_place(conf.library, a, a->artist, say, j);
    }
    unsigned done = songs_done(j);
    j->state = J_DONE, dirty = 1;
    if (done < j->n)
        snprintf(j->text, sizeof j->text, "%u of %u songs", done, j->n);
    else if (j->moved)
        j->text[0] = 0;
}
static void job_finish(struct job *j) {
    const char **files = calloc(j->n + 1, sizeof *files);
    unsigned n = 0;
    for (unsigned k = 0; k <= j->n && files; k++)
        if (j->file[k]) files[n++] = j->file[k];
    job_drop_downloads(j);
    if (files && conf.library[0]) j->nalbums = slsk_albums(files, n, &j->albums);
    free(files);
    job_sort(j);
}
static void job_step(struct job *j, double t) {
    if (j->state >= J_DONE || !s) return;
    unsigned active = 0, queued = 0, open = 0, failed = 0;
    const char *why = "";
    uint64_t have = 0;
    for (unsigned k = 0; k <= j->n; k++) {
        struct slsk_dl *d = j->dl[k];
        if (d && d->state == DL_DONE) j->file[k] = strdup(d->dest), slsk_forget(s, d), d = j->dl[k] = NULL, dirty = 1;
        if (k == j->n) { /* the cover never holds up or fails an album whose songs are here, but for a moment */
            open += d && d->state < DL_DONE && songs_done(j) == j->n && t - j->t_byte < 30;
            break;
        }
        if (j->file[k]) have += j->src[j->at].songs[k].size;
        if (!d) {
            failed += !j->file[k];
            continue;
        }
        have += d->have;
        active += d->state == DL_ACTIVE, queued += d->state == DL_QUEUED, open += d->state < DL_DONE;
        if (d->state == DL_FAILED) failed++, why = d->why;
    }
    if (have > j->seen) j->t_byte = t;
    j->seen = have;
    if (t - j->t_rate >= 2) {
        if (j->t_rate > 0 && have >= j->have) {
            double now = (double)(have - j->have) / (t - j->t_rate);
            j->rate = j->rate > 0 ? (j->rate + now) / 2 : now;
        }
        dirty |= have != j->have, j->t_rate = t, j->have = have;
    }
    enum jstate st = active ? J_LOAD : queued ? J_QUEUE : J_WAIT;
    if (st != J_LOAD) j->rate = 0;
    if (st != j->state) j->state = st, dirty = 1;
    if (open) {
        if (t - j->t_byte > conf.stall && songs_done(j) < j->n)
            job_other(j, "nothing arrived for a while"), j->t_byte = t;
        return;
    }
    if (failed) {
        char reason[96];
        copy(reason, sizeof reason, why[0] ? why : "it is being downloaded already");
        if (job_other(j, reason)) return;
        if (!songs_done(j)) {
            job_drop_downloads(j);
            j->state = J_FAILED, dirty = 1;
            copy(j->text, sizeof j->text, reason);
            note("%s: failed, %s", j->title, reason);
            return;
        }
    }
    j->have = have;
    job_finish(j);
}
/* Albums of earlier sessions that still wait for their artist. */
static void leftovers(void) {
    DIR *d = opendir(outdir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) && njobs < MAX_JOBS / 2;) {
        char *p = NULL, *files[MAX_SONGS + 1];
        unsigned n = 0;
        int part = 0;
        DIR *in = e->d_name[0] != '.' && asprintf(&p, "%s/%s", outdir, e->d_name) > 0 ? opendir(p) : NULL;
        for (struct dirent *g; in && (g = readdir(in)) && n <= MAX_SONGS;) {
            part |= g->d_name[0] == '.' && strlen(g->d_name) > 2;
            if (g->d_name[0] != '.' && asprintf(&files[n], "%s/%s", p, g->d_name) > 0) n++;
        }
        if (in) closedir(in);
        struct slsk_album *a = NULL;
        unsigned na = n && !part ? slsk_albums((const char *const *)files, n, &a) : 0;
        struct job *j = na == 1 && a->album[0] && !a->artist[0] && a->nchoices ? job_new(n) : NULL;
        free(a);
        if (j) {
            copy(j->title, sizeof j->title, e->d_name);
            memcpy(j->file, files, n * sizeof *files), n = 0;
            j->src[0].songs = calloc(j->n, sizeof(struct song)); /* sizes 0: nothing is downloaded */
            jobs[njobs++] = j;
            if (j->src[0].songs) j->nsrc = 1;
            job_finish(j);
        }
        while (n) free(files[--n]);
        free(p);
    }
    closedir(d);
}

/* ---- the connection ---- */

static void on_event(void *ctx, enum slsk_event ev, const char *text, struct slsk_dl *d) {
    (void)ctx;
    dirty = 1;
    if (ev == SLSK_LOGGED_IN) link_state = 1, link_text[0] = 0, t_online = seconds(), note("logged in");
    if (ev == SLSK_LOGIN_FAILED || ev == SLSK_DISCONNECTED) {
        note("%s: %s", ev == SLSK_LOGIN_FAILED ? "login failed" : "disconnected", text);
        copy(link_text, sizeof link_text, text);
        fatal |= strstr(text, "INVALID") != NULL || strstr(text, "somewhere else") != NULL;
    }
    if (ev != SLSK_DOWNLOAD || (d->state == DL_QUEUED && d->place)) return;
    char name[256];
    slsk_clean(name, sizeof name, d->cover ? "cover" : base(d->path));
    double took = (double)d->t_ms / 1000;
    if (d->state == DL_DONE)
        note("%s: done, %.1f s, %.0f KB/s", name, took, took > 0 ? (double)(d->size - d->start) / 1000 / took : 0.0);
    if (d->state == DL_FAILED) note("%s: failed, %s", name, d->why);
}
static void disconnect(void) {
    for (unsigned i = 0; i < njobs; i++) memset(jobs[i]->dl, 0, (jobs[i]->n + 1) * sizeof *jobs[i]->dl);
    rows_free(), searching = 0, gen++;
    slsk_close(s), s = NULL;
    link_state = fatal ? 2 : 0, dirty = 1;
}
static void connect_now(void) {
    struct slsk_config cfg = {.host = conf.server,
                              .port = conf.port,
                              .listen_port = conf.listen,
                              .user = conf.user,
                              .password = conf.password,
                              .outdir = outdir,
                              .allow_private = conf.local,
                              .event = on_event};
    char err[160];
    t_open = seconds();
    if (!(s = slsk_open(&cfg, err, sizeof err))) {
        if (strcmp(err, link_text)) note("%s", err);
        copy(link_text, sizeof link_text, err), dirty = 1;
    }
}

static void command(char *line) {
    char *arg = strchr(line, ' ');
    unsigned a = 0, b = 0;
    int c = -1;
    t_here = seconds();
    if (arg) *arg++ = 0, sscanf(arg, "%u %u %d", &a, &b, &c);
    if (!strcmp(line, "quit"))
        stop = 1;
    else if (!strcmp(line, "search") && arg && link_state == 1) {
        rows_free(), gen++;
        if (slsk_search(s, arg))
            searching = 3, dirty = 1; /* too soon after the last: the page asks again */
        else
            searching = 1, t_search = t_here, dirty = 1, note("search: %s", arg);
    } else if (!strcmp(line, "open") && a == gen && b < nshown)
        write_files(b);
    else if (!strcmp(line, "get") && a == gen && b < nshown)
        job_get(b, c), dirty = 1;
    else {
        unsigned i = 0;
        while (i < njobs && jobs[i]->id != a) i++;
        if (i == njobs) return;
        struct job *j = jobs[i];
        if (!strcmp(line, "other") && j->state < J_DONE)
            job_other(j, "the user's wish");
        else if (!strcmp(line, "again") && j->state == J_FAILED)
            j->at = 0, job_start(j);
        else if (!strcmp(line, "artist") && j->state == J_ASK && b < j->albums[j->album].nchoices) {
            copy(j->albums[j->album].artist, TAG_MAX, j->albums[j->album].choices[b]);
            job_sort(j);
        } else if (!strcmp(line, "cancel")) { /* or off the list; what is finished stays on the card */
            job_drop_downloads(j), job_free(j);
            memmove(jobs + i, jobs + i + 1, (--njobs - i) * sizeof *jobs);
        }
        dirty = 1;
    }
}
static void commands(int fd) {
    static char buf[1024];
    static size_t n;
    ssize_t k;
    while ((k = read(fd, buf + n, sizeof buf - 1 - n)) > 0) {
        n += (size_t)k, buf[n] = 0;
        for (char *e; (e = strchr(buf, '\n'));) {
            *e++ = 0;
            command(buf);
            n -= (size_t)(e - buf), memmove(buf, e, n + 1);
        }
        if (n == sizeof buf - 1) n = 0;
    }
}
/* The card is on its way out: USB storage mode began (storage_config.sh makes this directory) or the card was pulled (add_removesd.sh removes the mark). */
static int card_taken(void) {
    static int marked;
    if (!access(usb_dir, F_OK)) return 1;
    if (!access("/tmp/mmc_add", F_OK))
        marked = 1;
    else if (marked)
        return 1;
    return 0;
}
static int busy(void) {
    for (unsigned i = 0; i < njobs; i++)
        if (jobs[i]->state < J_DONE) return 1;
    return 0;
}

int main(int argc, char **argv) {
    const char *conf_path = argc > 1 ? argv[1] : "/mnt/mmc/soulseek.txt";
    char p[300];
    log_path = argc > 2 ? argv[2] : "/mnt/mmc/soulseek-log.txt", outdir = argc > 3 ? argv[3] : "/mnt/mmc/Soulseek";
    dir = argc > 4 ? argv[4] : "/run/m1plus-slsk";
    for (int fd = 3; fd < 1024; fd++) close(fd); /* the player's own files and sound device, inherited from it */
    setsid();
    nice(10);
    signal(SIGHUP, SIG_IGN), signal(SIGPIPE, SIG_IGN), signal(SIGTERM, on_signal), signal(SIGINT, on_signal);
    mkdir(dir, 0755);
    snprintf(p, sizeof p, "%s/pid", dir);
    int lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) return 1; /* one at a time */
    char pid[16];
    int k = snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    if (ftruncate(lock, 0) || write(lock, pid, (size_t)k) != k) return 1;
    int oom = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (oom >= 0) k = (int)write(oom, "1000", 4), close(oom);
    snprintf(p, sizeof p, "%s/cmd", dir);
    if (mkfifo(p, 0600) && errno != EEXIST) return 1;
    int cmd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC); /* for writing too: never at its end */
    struct stat st;
    if (cmd < 0) return 1;
    if (!stat(log_path, &st) && st.st_size > LOG_MAX) unlink(log_path);
    t_start = t_here = t_online = seconds();
    note("---- start ----");
    if (read_conf(conf_path) || !conf.user[0] || !conf.password[0])
        fatal = 1, link_state = 2, copy(link_text, sizeof link_text, "NOLOGIN");
    else
        leftovers();
    int taken = 0;
    while (!stop && !(taken = card_taken())) {
        double t = seconds();
        if (!s && !fatal && (t_open == 0 || t - t_open > (conf.local ? 1 : 10))) {
            connect_now();
            for (unsigned i = 0; i < njobs && s; i++) jobs[i]->t_byte = t;
        }
        if (s) {
            int was = link_state, r = slsk_step(s, 200, cmd);
            if (r < 0 || (link_state != 1 && seconds() - t_open > 30))
                disconnect();
            else if (was != 1 && link_state == 1)
                for (unsigned i = 0; i < njobs; i++)
                    if (jobs[i]->state < J_DONE) job_start(jobs[i]);
        } else
            usleep(200000);
        commands(cmd);
        t = seconds();
        if (searching == 1 && s && t - t_search > conf.window) search_done();
        if (link_state == 1)
            for (unsigned i = 0; i < njobs; i++) job_step(jobs[i], t);
        if (dirty ? t - t_written > .4 : searching == 1 && t - t_written > 1) write_state();
        if (t - t_here > conf.away && (!busy() || fatal || (link_state != 1 && t - t_online > 600 && t - t_here > 600)))
            break;
        if (link_state == 1) t_online = t;
    }
    if (dirty) write_state();
    disconnect();
    note(taken ? "---- end: the card is needed ----" : "---- end ----");
    if (taken &&
        !strncmp(outdir, "/mnt/mmc/",
                 9)) { /* stock's own umount failed if a file was open: two systems must never write to one card */
        sync();
        umount("/mnt/mmc");
    }
    while (njobs) job_free(jobs[--njobs]);
    static const char *const FILES[] = {"cmd", "state", "results", "files", "tmp", "pid"};
    for (size_t i = 0; i < sizeof FILES / sizeof *FILES; i++) snprintf(p, sizeof p, "%s/%s", dir, FILES[i]), unlink(p);
    return 0;
}
