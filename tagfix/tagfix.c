/* One artist for an album's songs (docs/modules/fixartists.md): the program behind the Fix Artists page. FLAC only.
 *
 * MIT licence (see LICENSE).
 *
 *   m1plus-tagfix list SONGS OUT          the artist names the songs carry
 *   m1plus-tagfix plan SONGS OUT          the titles a merge would change; writes nothing else
 *   m1plus-tagfix fix  SONGS OUT UNDO     merge
 *   m1plus-tagfix undo SONGS OUT UNDO     the comments saved in UNDO put back (but not to the song named NAME: it is playing)
 *
 * SONGS: "NAME\n", "1\n" or "0\n" (guests into the titles), then a path a line. OUT, renamed into place, tab-separated:
 *   B songs flacs        list, plan
 *   N songs name         list: a name, the most fitting first (songs 0: only the album artist field has it)
 *   T old new            plan: a title that changes
 *   P done total         fix, undo: progress
 *   F path artist albumartist title   fix, undo: this file is changed (title may be empty: the file has none)
 *   E path reason        this one is not, and is as it was
 *   D                    the end
 *
 * A song is never written in place: a copy with the new comment block goes to a file beside it, is synced, read back and
 * compared, and only then renamed over the song. The audio is copied as bytes. UNDO holds the comment blocks as they
 * were and is complete before the first song is touched.
 */
#include "../soulseek/card.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#define MAX_SONGS 300
#define MAX_FIELDS 2000
#define MAX_COMMENT (8u << 20)
#define PADDING 8192
#define TEXT 512
#define TMP ".m1plus-tagfix.tmp"

static const char *usb = CARD_USB, *out_path;
static char *song[MAX_SONGS], name[TEXT];
static unsigned nsong;
static int guests;
static char *report;
static size_t report_n;
static FILE *rep; /* the lines that stay */
static volatile sig_atomic_t stop;

/* ---- the report ---- */

static void clean(char *s) {
    for (; *s; s++)
        if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
}
static void publish(int done, int total, int end) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.new", out_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fflush(rep);
    if (total) fprintf(f, "P\t%d\t%d\n", done, total);
    fwrite(report, 1, report_n, f);
    if (end) fputs("D\n", f);
    fflush(f), fsync(fileno(f));
    if (!fclose(f)) rename(tmp, out_path);
}

/* ---- a FLAC file's header ---- */

struct flac {
    int fd;
    off_t size, audio; /* the first frame */
    unsigned char *head; /* "fLaC" and every metadata block, as in the file */
    size_t nhead;
    unsigned char *com; /* the comment block's content, in head; NULL: none */
    uint32_t ncom;
};
struct field {
    const char *s; /* KEY=value, not ended */
    uint32_t n;
};
struct comment {
    const unsigned char *vendor;
    uint32_t nvendor, n;
    struct field f[MAX_FIELDS];
};
static uint32_t le(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be24(const unsigned char *p) { return (uint32_t)p[0] << 16 | p[1] << 8 | p[2]; }

static int all_read(int fd, void *b, size_t n, off_t at) {
    for (size_t i = 0; i < n;) {
        ssize_t k = pread(fd, (char *)b + i, n - i, at + (off_t)i);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        i += (size_t)k;
    }
    return 0;
}
static int all_write(int fd, const void *b, size_t n) {
    for (size_t i = 0; i < n;) {
        ssize_t k = write(fd, (const char *)b + i, n - i);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        i += (size_t)k;
    }
    return 0;
}
static void flac_close(struct flac *x) {
    if (x->fd >= 0) close(x->fd);
    free(x->head);
    x->fd = -1, x->head = NULL;
}
static const char *flac_open(struct flac *x, const char *path) { /* NULL, or what is wrong */
    unsigned char h[4];
    struct stat st;
    size_t at = 4;
    memset(x, 0, sizeof *x);
    x->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (x->fd < 0) return "cannot be opened";
    if (fstat(x->fd, &st) || !S_ISREG(st.st_mode) || all_read(x->fd, h, 4, 0) || memcmp(h, "fLaC", 4))
        return "not a FLAC file";
    x->size = st.st_size;
    for (int last = 0; !last;) { /* the size first, then one read */
        if (all_read(x->fd, h, 4, (off_t)at)) return "damaged";
        last = h[0] & 0x80;
        if ((h[0] & 0x7f) == 0x7f) return "damaged";
        at += 4 + be24(h + 1);
        if ((off_t)at > x->size || at > 64u << 20) return "damaged";
    }
    x->audio = (off_t)at, x->nhead = at;
    if (!(x->head = malloc(at)) || all_read(x->fd, x->head, at, 0)) return "cannot be read";
    if ((x->head[4] & 0x7f) != 0) return "damaged";
    for (size_t i = 4; i < at; i += 4 + be24(x->head + i + 1))
        if ((x->head[i] & 0x7f) == 4) {
            if (x->com) return "damaged";
            x->com = x->head + i + 4, x->ncom = be24(x->head + i + 1);
        }
    return NULL;
}
static int comment_read(struct comment *c, const unsigned char *p, uint32_t n) {
    memset(c, 0, offsetof(struct comment, f));
    if (!p) return 0;
    if (n < 8 || le(p) > n - 8) return -1;
    c->vendor = p + 4, c->nvendor = le(p);
    uint32_t i = 4 + c->nvendor, k = le(p + i);
    i += 4;
    if (k > MAX_FIELDS - 32) return -1;
    for (; c->n < k; c->n++) {
        if (n - i < 4 || le(p + i) > n - i - 4) return -1;
        c->f[c->n] = (struct field){(const char *)p + i + 4, le(p + i)};
        i += 4 + le(p + i);
    }
    return 0;
}
static int is(const struct field *f, const char *key) {
    size_t k = strlen(key);
    return f->n > k && f->s[k] == '=' && !strncasecmp(f->s, key, k);
}
/* The values of a field, joined; 0 when there is none. */
static int value(const struct comment *c, const char *key, const char *join, char *out, size_t cap) {
    size_t n = 0, k = strlen(key) + 1;
    out[0] = 0;
    for (uint32_t i = 0; i < c->n; i++)
        if (is(&c->f[i], key) && c->f[i].n > k && n < cap - 1) {
            int w = snprintf(out + n, cap - n, "%s%.*s", n ? join : "", (int)(c->f[i].n - k), c->f[i].s + k);
            n = w < 0 ? n : n + (size_t)w < cap ? n + (size_t)w : cap - 1;
        }
    while (n && ((unsigned char)out[n - 1] & 0xc0) == 0x80 && n == cap - 1) out[--n] = 0; /* not half a character */
    clean(out);
    return n > 0;
}

/* ---- names ---- */

static const char *const ONE[] = {"ARTIST", "ALBUMARTIST"}; /* always there afterwards */
static const char *const SAME[] = {
    "ARTIST",           "ARTISTS",           "ARTISTSORT",         "ARTISTSSORT",
    "ARTIST_CREDIT",    "ARTISTS_CREDIT",    "ARTIST SORT",        "ALBUMARTIST",
    "ALBUM ARTIST",     "ALBUM_ARTIST",      "ALBUMARTISTS",       "ALBUMARTISTSORT",
    "ALBUMARTISTSSORT", "ALBUM ARTIST SORT", "ALBUMARTIST_CREDIT", "ALBUMARTISTS_CREDIT"};
static const char *const BETWEEN[] = {" featuring ", " feat. ", " feat ", " ft. ",    " ft ", " (featuring ",
                                      " (feat. ",    " (feat ", " (ft. ", " [feat. ", /* GUESTS of them name guests */
                                      " with ",      " and ",   " vs. ",  " vs ",     " & ",  " + ",
                                      " x ",         " / ",     "/",      "; ",       ";",    ", "};
#define GUESTS 10

static int word(const char *s, size_t n, const char *in) { /* s stands in it as whole words, but for case */
    size_t m = strlen(in);
    for (size_t i = 0; n && i + n <= m; i++)
        if (!strncasecmp(in + i, s, n) && (!i || !isalnum((unsigned char)in[i - 1])) &&
            !isalnum((unsigned char)in[i + n]))
            return 1;
    return 0;
}
static int between(const char *s) { /* which one s begins with, -1: none */
    for (int i = 0; i < (int)(sizeof BETWEEN / sizeof *BETWEEN); i++)
        if (!strncasecmp(s, BETWEEN[i], strlen(BETWEEN[i]))) return i;
    return -1;
}
/* The part of an artist line that the album's name does not have, in its own spelling: "A, B & C feat. D" with "A" is "B & C, D". */
static void others(const char *s, char *out, size_t cap) {
    const char *run = NULL, *end = NULL;
    size_t n = 0;
    out[0] = 0;
    for (const char *p = s;;) {
        const char *e = p;
        int b = -1;
        while (*e && (b = between(e)) < 0) e++;
        const char *t = e;
        while (t > p && (t[-1] == ')' || t[-1] == ']') && !memchr(p, t[-1] == ')' ? '(' : '[', (size_t)(t - p))) t--;
        int mine = t == p || word(p, (size_t)(t - p), name);
        if (!mine) run = run ? run : p, end = t;
        if (run && (mine || !*e || b < GUESTS)) {
            int w = snprintf(out + n, cap - n, "%s%.*s", n ? ", " : "", (int)(end - run), run);
            n = w < 0 ? n : n + (size_t)w < cap ? n + (size_t)w : cap - 1;
            run = NULL;
        }
        if (!*e) return;
        p = e + strlen(BETWEEN[b]);
    }
}
static int new_title(const struct comment *c, const char *title, char *out, size_t cap) { /* 1 when it changes */
    char a[TEXT], g[TEXT];
    static const char *const HAS[] = {"feat", "ft", "featuring"};
    if (!guests || !title[0] || !value(c, "ARTIST", "; ", a, sizeof a) || !strcasecmp(a, name)) return 0;
    others(a, g, sizeof g);
    if (!g[0] || word(g, strlen(g), title)) return 0;
    for (size_t i = 0; i < 3; i++)
        if (word(HAS[i], strlen(HAS[i]), title)) return 0;
    if (strlen(title) + strlen(g) + 10 > cap) return 0;
    snprintf(out, cap, strcasecmp(name, "Various Artists") ? "%s (feat. %s)" : "%s (%s)", title, g);
    return 1;
}

/* The new comment block: every field as it was and where it was, but for the artists and the title. */
static unsigned char *comment_make(const struct comment *c, uint32_t *len, char *title, size_t cap) {
    char old[TEXT], now[TEXT];
    static const char OURS[] = "m1plus";
    size_t need = 64 + c->nvendor + 2 * (sizeof "ALBUMARTIST=" + 4 + strlen(name)) + TEXT;
    uint32_t n = 0, count = 0;
    unsigned seen = 0;
    value(c, "TITLE", " ", old, sizeof old);
    int retitle = new_title(c, old, now, sizeof now);
    snprintf(title, cap, "%s", retitle ? now : old);
    for (uint32_t i = 0; i < c->n; i++) need += 4 + c->f[i].n + strlen(name);
    unsigned char *b = malloc(need);
    if (!b) return NULL;
#define PUT32(v) \
    (b[n] = (unsigned char)(v), b[n + 1] = (unsigned char)((v) >> 8), b[n + 2] = (unsigned char)((v) >> 16), \
     b[n + 3] = (unsigned char)((v) >> 24), n += 4)
#define PUT(p, k) (memcpy(b + n, p, k), n += (uint32_t)(k))
    uint32_t nv = c->vendor ? c->nvendor : sizeof OURS - 1;
    PUT32(nv);
    PUT(c->vendor ? (const void *)c->vendor : OURS, nv);
    uint32_t at = n;
    PUT32(0);
    int titled = 0;
    for (uint32_t i = 0; i < c->n; i++) {
        unsigned k = 0, K = sizeof SAME / sizeof *SAME;
        const struct field *f = &c->f[i];
        while (k < K && !is(f, SAME[k])) k++;
        const char *v = k < K ? name : retitle && is(f, "TITLE") ? now : NULL;
        if (k < K ? seen >> k & 1 : v && titled) continue; /* one of each */
        if (k < K)
            seen |= 1u << k;
        else if (v)
            titled = 1;
        if (v) {
            uint32_t key = (uint32_t)((const char *)memchr(f->s, '=', f->n) - f->s) + 1;
            PUT32(key + (uint32_t)strlen(v));
            PUT(f->s, key), PUT(v, strlen(v));
        } else {
            PUT32(f->n);
            PUT(f->s, f->n);
        }
        count++;
    }
    for (unsigned i = 0; i < 2; i++) {
        unsigned k = 0;
        while (strcmp(SAME[k], ONE[i])) k++;
        if (seen >> k & 1) continue;
        PUT32((uint32_t)(strlen(ONE[i]) + 1 + strlen(name)));
        PUT(ONE[i], strlen(ONE[i])), PUT("=", 1), PUT(name, strlen(name));
        count++;
    }
    uint32_t end = n;
    n = at;
    PUT32(count);
    *len = end;
    return b;
}

/* ---- writing ---- */

static uint64_t sum(uint64_t h, const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3u;
    return h;
}
#define SUM0 0xcbf29ce484222325u
static int ending(void) { return stop || card_taken(usb); }

static const char *rewrite(const char *path, struct flac *x, const unsigned char *com,
                           uint32_t ncom) { /* NULL when the song has the new comment */
    static unsigned char buf[1 << 17];
    char tmp[1200];
    struct stat st;
    struct statvfs v;
    const char *slash = strrchr(path, '/'), *bad = "cannot be written";
    size_t cap = x->nhead + ncom + PADDING + 16, n = 4;
    if (ncom >= 1u << 24 || ncom > MAX_COMMENT) return "too many tags";
    if (!slash || (size_t)snprintf(tmp, sizeof tmp, "%.*s/" TMP, (int)(slash - path), path) >= sizeof tmp)
        return "the path is too long";
    if (fstat(x->fd, &st)) return "cannot be read";
    if (!fstatvfs(x->fd, &v) && (uint64_t)v.f_bavail * v.f_frsize < (uint64_t)x->size + (32u << 20))
        return "the card is full";
    unsigned char *head = malloc(cap);
    if (!head) return "not enough memory";
    memcpy(head, "fLaC", 4);
#define BLOCK(type, len) \
    (head[n] = (unsigned char)(type), head[n + 1] = (unsigned char)((len) >> 16), \
     head[n + 2] = (unsigned char)((len) >> 8), head[n + 3] = (unsigned char)(len), n += 4)
    int put = 0;
    for (size_t i = 4; i < x->nhead;) { /* the blocks in their order; without the old padding */
        unsigned type = x->head[i] & 0x7f;
        uint32_t len = be24(x->head + i + 1);
        if (type == 4 || (i > 4 && !x->com && !put)) {
            BLOCK(4, ncom);
            memcpy(head + n, com, ncom), n += ncom, put = 1;
        }
        if (type != 4 && type != 1) {
            BLOCK(type, len);
            memcpy(head + n, x->head + i + 4, len), n += len;
        }
        i += 4 + len;
    }
    if (!put) {
        BLOCK(4, ncom);
        memcpy(head + n, com, ncom), n += ncom;
    }
    BLOCK(0x81, PADDING);
    memset(head + n, 0, PADDING), n += PADDING;

    unlink(tmp);
    int fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777);
    if (fd < 0) {
        free(head);
        return bad;
    }
    uint64_t want = sum(SUM0, head, n), got = SUM0;
    off_t size = (off_t)n + x->size - x->audio;
    int ok = !all_write(fd, head, n);
    free(head);
    for (off_t at = x->audio; ok && at < x->size;) {
        size_t k = x->size - at < (off_t)sizeof buf ? (size_t)(x->size - at) : sizeof buf;
        if (ending())
            ok = 0, bad = "stopped";
        else if (all_read(x->fd, buf, k, at))
            ok = 0, bad = "cannot be read";
        else
            want = sum(want, buf, k), ok = !all_write(fd, buf, k), at += (off_t)k;
    }
    if (ok && fsync(fd)) ok = 0;
    if (ok) posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED); /* the check reads the card, not the memory */
    for (off_t at = 0; ok && at < size;) {
        size_t k = size - at < (off_t)sizeof buf ? (size_t)(size - at) : sizeof buf;
        if (ending())
            ok = 0, bad = "stopped";
        else if (all_read(fd, buf, k, at))
            ok = 0;
        else
            got = sum(got, buf, k), at += (off_t)k;
    }
    if (ok && got != want) ok = 0, bad = "the copy was not the same";
    struct timespec t[2] = {st.st_atim, st.st_mtim};
    futimens(fd, t);
    if (close(fd)) ok = 0;
    if (ok && rename(tmp, path)) ok = 0;
    if (!ok)
        unlink(tmp);
    else if ((fd = open((snprintf(tmp, sizeof tmp, "%.*s", (int)(slash - path), path), tmp),
                        O_RDONLY | O_DIRECTORY | O_CLOEXEC)) >= 0)
        fsync(fd), close(fd);
    return ok ? NULL : bad;
}

/* ---- the modes ---- */

static int songs_read(const char *path) {
    static char line[1100];
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(name, sizeof name, f) || !fgets(line, sizeof line, f)) return fclose(f), -1;
    name[strcspn(name, "\n")] = 0, clean(name), guests = line[0] == '1';
    while (nsong < MAX_SONGS && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (line[0] && !(song[nsong++] = strdup(line))) return fclose(f), -1;
    }
    fclose(f);
    return 0;
}

struct who {
    char s[TEXT];
    int songs, album;
};
static void who_add(struct who *w, unsigned *n, const char *s, int album) {
    unsigned i = 0;
    if (!s[0]) return;
    while (i < *n && strcasecmp(w[i].s, s)) i++;
    if (i == *n) {
        if (*n == 40) return;
        memset(&w[i], 0, sizeof *w), snprintf(w[(*n)++].s, TEXT, "%s", s);
    }
    if (album)
        w[i].album++;
    else
        w[i].songs++;
}
static int who_cmp(const void *a, const void *b) {
    const struct who *x = a, *y = b;
    return x->album != y->album   ? y->album - x->album
           : x->songs != y->songs ? y->songs - x->songs
                                  : strcasecmp(x->s, y->s);
}
static struct comment com; /* 16 KB: not on the stack */

static void look(int plan) {
    static struct who w[40];
    unsigned nw = 0, flacs = 0;
    for (unsigned i = 0; i < nsong; i++) {
        struct flac x;
        char a[TEXT], b[TEXT];
        if (!flac_open(&x, song[i]) && !comment_read(&com, x.com, x.ncom)) {
            flacs++;
            if (!plan) {
                value(&com, "ARTIST", ", ", a, sizeof a), who_add(w, &nw, a, 0);
                if (value(&com, "ALBUMARTIST", ", ", a, sizeof a) || value(&com, "ALBUM ARTIST", ", ", a, sizeof a))
                    who_add(w, &nw, a, 1);
            } else if (value(&com, "TITLE", " ", a, sizeof a) && new_title(&com, a, b, sizeof b))
                fprintf(rep, "T\t%s\t%s\n", a, b);
        }
        flac_close(&x);
    }
    qsort(w, nw, sizeof *w, who_cmp);
    for (unsigned i = 0; i < nw; i++) fprintf(rep, "N\t%d\t%s\n", w[i].songs, w[i].s);
    fprintf(rep, "B\t%u\t%u\n", nsong, flacs);
    publish(0, 0, 1);
}

/* UNDO: "m1plus-tagfix 1\n", then for each song: the path and a newline, the comment's length as a number and a newline, the comment. */
#define UNDO_HEAD "m1plus-tagfix 1\n"
static int undo_save(const char *path) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fputs(UNDO_HEAD, f);
    for (unsigned i = 0; i < nsong; i++) {
        struct flac x;
        if (!flac_open(&x, song[i]) && !comment_read(&com, x.com, x.ncom)) {
            fprintf(f, "%s\n%u\n", song[i], x.com ? x.ncom : 0);
            if (x.com) fwrite(x.com, 1, x.ncom, f);
        }
        flac_close(&x);
    }
    int bad = fflush(f) || ferror(f) || fsync(fileno(f));
    bad |= fclose(f) != 0;
    if (bad || rename(tmp, path)) return unlink(tmp), -1;
    return 0;
}
static void changed(const char *path, const char *artist, const char *album, const char *title, const char *bad) {
    if (bad)
        fprintf(rep, "E\t%s\t%s\n", path, bad);
    else
        fprintf(rep, "F\t%s\t%s\t%s\t%s\n", path, artist, album, title);
}
static void fix(const char *undo) {
    if (!name[0] || undo_save(undo)) {
        fprintf(rep, "E\t\tthe old tags could not be saved\n");
        publish(0, (int)nsong, 1);
        return;
    }
    for (unsigned i = 0; i < nsong && !ending(); i++) {
        struct flac x;
        char title[TEXT] = "";
        uint32_t n = 0;
        publish((int)i, (int)nsong, 0);
        const char *bad = flac_open(&x, song[i]);
        if (!bad && comment_read(&com, x.com, x.ncom)) bad = "damaged";
        unsigned char *c = bad ? NULL : comment_make(&com, &n, title, sizeof title);
        if (!bad && !c) bad = "not enough memory";
        if (!bad && !(x.com && n == x.ncom && !memcmp(c, x.com, n))) bad = rewrite(song[i], &x, c, n);
        free(c), flac_close(&x);
        changed(song[i], name, name, title, bad);
    }
    publish((int)nsong, (int)nsong, 1);
}
static void undo(const char *path) {
    static char line[1100], num[32];
    FILE *f = fopen(path, "r");
    int total = 0, done = 0, left = 0;
    for (int pass = 0; f && pass < 2; pass++) {
        rewind(f);
        if (!fgets(line, sizeof line, f) || strcmp(line, UNDO_HEAD)) break;
        while (fgets(line, sizeof line, f) && fgets(num, sizeof num, f)) {
            unsigned long n = strtoul(num, NULL, 10);
            line[strcspn(line, "\n")] = 0;
            if (n > MAX_COMMENT) break;
            if (!pass) {
                if (fseek(f, (long)n, SEEK_CUR)) break;
                total++;
                continue;
            }
            unsigned char *c = malloc(n + 1);
            if (!c || fread(c, 1, n, f) != n) {
                free(c), left++;
                break;
            }
            struct flac x;
            char artist[TEXT] = "", album[TEXT] = "", title[TEXT] = "";
            publish(done, total, 0);
            const char *bad = ending() ? "stopped" : !strcmp(line, name) ? "it is playing" : NULL;
            memset(&x, 0, sizeof x), x.fd = -1;
            if (!bad) bad = flac_open(&x, line);
            static const unsigned char NONE[8];
            const unsigned char *use = n ? c : NONE;
            uint32_t len = n ? (uint32_t)n : sizeof NONE;
            if (!bad && comment_read(&com, use, len)) bad = "damaged";
            if (!bad)
                value(&com, "ARTIST", " / ", artist, sizeof artist),
                    (void)(value(&com, "ALBUMARTIST", " / ", album, sizeof album) ||
                           value(&com, "ALBUM ARTIST", " / ", album, sizeof album)),
                    value(&com, "TITLE", " ", title, sizeof title);
            if (!bad && !(x.com && x.ncom == len && !memcmp(use, x.com, len))) bad = rewrite(line, &x, use, len);
            flac_close(&x), free(c);
            changed(line, artist, album, title, bad);
            left += bad != NULL, done++;
        }
    }
    if (f) fclose(f);
    if (!total)
        fprintf(rep, "E\t\tnothing to undo\n");
    else if (!left)
        unlink(path);
    publish(done, total, 1);
}

static void on_signal(int n) { (void)n, stop = 1; }

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    out_path = argv[3];
    if (getenv("TAGFIX_USB")) usb = getenv("TAGFIX_USB");
    for (int fd = 3; fd < 1024; fd++) close(fd); /* the player's own files, inherited from it */
    setsid();
    if (nice(10) == -1) errno = 0;
    signal(SIGHUP, SIG_IGN), signal(SIGPIPE, SIG_IGN), signal(SIGTERM, on_signal), signal(SIGINT, on_signal);
    char p[600];
    snprintf(p, sizeof p, "%s.pid", out_path);
    if (strrchr(argv[2], '/')) snprintf(p, sizeof p, "%.*s/pid", (int)(strrchr(argv[2], '/') - argv[2]), argv[2]);
    int lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) return 1; /* one at a time */
    if (ftruncate(lock, 0) || dprintf(lock, "%d\n", (int)getpid()) < 0) return 1;
    rep = open_memstream(&report, &report_n);
    if (!rep) return 1;
    int r = 0;
    if (songs_read(argv[2]))
        r = 1;
    else if (!strcmp(argv[1], "undo") && argc > 4)
        undo(argv[4]);
    else if (!strcmp(argv[1], "list"))
        look(0);
    else if (!strcmp(argv[1], "plan"))
        look(1);
    else if (!strcmp(argv[1], "fix") && argc > 4)
        fix(argv[4]);
    else
        r = 2;
    unlink(p);
    for (unsigned i = 0; i < nsong; i++) free(song[i]);
    fclose(rep), free(report);
    if (card_taken(usb) && !strncmp(out_path, "/mnt/mmc/", 9)) card_release();
    return r;
}
