/* Finished files into library/artist/album/; see tags.h.
 *
 * MIT licence (see LICENSE).
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include "slsk.h"
#include "tags.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- names that mean the same ---- */

/* U+00C0..U+017F as the letters a listener would type; ' ' stays as it is. */
static const char BASE[] = "aaaaaaaceeeeiiiidnooooo ouuuuy saaaaaaaceeeeiiiidnooooo ouuuuy y"
                           "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiii  jjkkklllllll"
                           "lllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";

/* A name without case, accents, punctuation and a leading "The": "The Beatles" and "beatles", "Sigur Rós" and "Sigur Ros", "AC/DC" and "AC_DC". */
static void fold(char *out, size_t cap, const char *in) {
    const uint8_t *p = (const uint8_t *)in;
    size_t o = 0;
    if (!strncasecmp(in, "the ", 4)) p += 4;
    while (*p && o + 5 < cap) {
        if (*p < 0x80) {
            if (*p >= 'A' && *p <= 'Z')
                out[o++] = (char)(*p + 32);
            else if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))
                out[o++] = (char)*p;
            else if (*p == '&')
                memcpy(out + o, "and", 3), o += 3;
            p++;
            continue;
        }
        int n = *p < 0xe0 ? 2 : *p < 0xf0 ? 3 : 4;
        unsigned v = n == 2 ? (*p & 31u) << 6 | (p[1] & 63u) : 0;
        if (v >= 0x300 && v < 0x370) { /* an accent of its own */
        } else if (v >= 0xc0 && v < 0x180 && BASE[v - 0xc0] != ' ') {
            out[o++] = BASE[v - 0xc0];
        } else if (n == 3 && p[0] == 0xe2 && p[1] == 0x80) { /* dashes, quotes, dots */
        } else if (v >= 0x80 && v < 0xc0) { /* signs */
        } else {
            if ((v >= 0x391 && v <= 0x3a9) || (v >= 0x410 && v <= 0x42f))
                v += 32; /* Greek and Cyrillic capitals */
            else if (v >= 0x400 && v <= 0x40f)
                v += 80;
            if (n == 2)
                out[o++] = (char)(0xc0 | v >> 6), out[o++] = (char)(0x80 | (v & 63));
            else
                memcpy(out + o, p, (size_t)n), o += (size_t)n;
        }
        for (; n && *p; n--) p++;
    }
    out[o] = 0;
}
int slsk_same(const char *a, const char *b) {
    char x[TAG_MAX + 60], y[TAG_MAX + 60];
    if (!strcasecmp(a, b)) return 1;
    fold(x, sizeof x, a), fold(y, sizeof y, b);
    return x[0] && !strcmp(x, y); /* names of signs only ("!!!") have to be equal as they are */
}
static int picture(const char *file) { /* a cover goes along with the songs and says nothing about them */
    const char *e = strrchr(file, '.');
    return e && (!strcasecmp(e, ".jpg") || !strcasecmp(e, ".png"));
}
static void main_artist(char *a) { /* "X feat. Y" is X */
    static const char *const W[] = {" feat. ", " feat ", " ft. ",  " ft ", " featuring ",
                                    " (feat",  " (ft",   " [feat", " [ft"};
    for (size_t i = 0; i < sizeof W / sizeof *W; i++) {
        char *p = strcasestr(a, W[i]);
        if (p && p > a) *p = 0;
    }
}

/* ---- which album, whose ---- */

static void choice(struct slsk_album *a, const char *name) {
    for (unsigned i = 0; i < a->nchoices; i++)
        if (slsk_same(a->choices[i], name)) return;
    if (name[0] && a->nchoices < ALBUM_CHOICES) snprintf(a->choices[a->nchoices++], TAG_MAX, "%s", name);
}
unsigned slsk_albums(const char *const *files, unsigned n, struct slsk_album **out) {
    struct slsk_tags *t = calloc(n ? n : 1, sizeof *t);
    struct slsk_album *a = NULL;
    unsigned na = 0, named = 0;
    for (unsigned i = 0; i < n && t; i++) slsk_tags_read(files[i], &t[i]);
    for (int pass = 0; pass < 2 && t; pass++) { /* the files that name an album, then the others */
        for (unsigned i = 0; i < n; i++) {
            if ((t[i].album[0] == 0) != pass) continue;
            struct slsk_album *to = NULL;
            for (unsigned j = 0; j < na && !to; j++)
                if (pass ? named == 1 || !a[j].album[0] : slsk_same(a[j].album, t[i].album)) to = &a[j];
            if (!to) {
                struct slsk_album *g = realloc(a, (na + 1) * sizeof *a);
                if (!g) break;
                a = g, to = &a[na++];
                memset(to, 0, sizeof *to);
                snprintf(to->album, sizeof to->album, "%s", t[i].album);
                named += !pass;
            }
            if (to->nfiles < ALBUM_FILES) to->files[to->nfiles++] = files[i];
        }
    }
    for (unsigned j = 0; j < na; j++) {
        struct slsk_album *b = &a[j];
        char who[2][TAG_MAX] = {"", ""}; /* the album artist, the artist */
        int agree[2] = {1, 1}, mixed = 0;
        for (unsigned k = 0; k < b->nfiles; k++) {
            struct slsk_tags *x = t;
            while (files[x - t] != b->files[k]) x++;
            if (picture(b->files[k])) continue;
            main_artist(x->artist);
            mixed |= x->compilation;
            const char *v[2] = {x->albumartist, x->artist};
            for (int w = 0; w < 2; w++) {
                if (!v[w][0])
                    agree[w] &= w == 0; /* a missing album artist says nothing, a missing artist is a doubt */
                else if (!who[w][0])
                    snprintf(who[w], TAG_MAX, "%s", v[w]);
                else
                    agree[w] &= slsk_same(who[w], v[w]);
            }
            choice(b, x->albumartist);
        }
        for (unsigned k = 0; k < n; k++)
            for (unsigned m = 0; m < b->nfiles; m++)
                if (files[k] == b->files[m]) choice(b, t[k].artist);
        if (who[0][0] && agree[0])
            snprintf(b->artist, sizeof b->artist, "%s", who[0]);
        else if (!who[0][0] && who[1][0] && agree[1] && !mixed)
            snprintf(b->artist, sizeof b->artist, "%s", who[1]);
        else if (b->nchoices > 1 || mixed) {
            if (b->nchoices == ALBUM_CHOICES) b->nchoices--;
            choice(b, "Various Artists");
        }
    }
    free(t);
    *out = a;
    return na;
}

/* ---- the folders ---- */

/* dir/name as a folder: the one already there under that name, or the like of it, else a new one. The path, to be freed; NULL on failure. */
static char *folder(const char *dir, const char *name, int *made) {
    char want[121], best[256] = "";
    int rank = 0; /* 3 the same, 2 but for case, 1 alike */
    *made = 0;
    slsk_safe_name(want, sizeof want, name, strlen(name));
    DIR *d = opendir(dir);
    if (!d) return NULL;
    for (struct dirent *e; (e = readdir(d));) {
        int r = !strcmp(e->d_name, want) ? 3 : !strcasecmp(e->d_name, want) ? 2 : slsk_same(e->d_name, name) ? 1 : 0;
        struct stat st;
        if (e->d_name[0] == '.' || r <= rank || strlen(e->d_name) >= sizeof best) continue;
        if (fstatat(dirfd(d), e->d_name, &st, 0) || !S_ISDIR(st.st_mode)) continue;
        rank = r, strcpy(best, e->d_name);
    }
    closedir(d);
    char *path;
    if (asprintf(&path, "%s/%s", dir, rank ? best : want) < 0) return NULL;
    if (!rank && mkdir(path, 0755)) {
        free(path);
        return NULL;
    }
    *made = !rank;
    return path;
}
struct titles {
    char (*t)[TAG_MAX];
    unsigned n;
};
static void titles_of(const char *dir, struct titles *have) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) && have->n < 1000;) {
        struct slsk_tags t;
        char *path;
        if (e->d_name[0] == '.' || asprintf(&path, "%s/%s", dir, e->d_name) < 0) continue;
        slsk_tags_read(path, &t);
        int ok = t.title[0] != 0; /* a title is enough here */
        free(path);
        char (*g)[TAG_MAX] = ok ? realloc(have->t, (have->n + 1) * sizeof *g) : NULL;
        if (g) have->t = g, memcpy(g[have->n++], t.title, TAG_MAX);
    }
    closedir(d);
}

__attribute__((format(printf, 3, 4))) static void tell(void (*say)(void *, const char *), void *ctx, const char *fmt,
                                                       ...) {
    char b[900];
    va_list ap;
    va_start(ap, fmt), vsnprintf(b, sizeof b, fmt, ap), va_end(ap);
    if (say) say(ctx, b);
}
unsigned slsk_place(const char *library, const struct slsk_album *a, const char *artist,
                    void (*say)(void *ctx, const char *text), void *ctx) {
    unsigned moved = 0;
    int made = 0, made_artist = 0;
    struct titles have = {0};
    if (!a->album[0] || !artist[0]) {
        tell(say, ctx, "not sorted: the files do not name %s", a->album[0] ? "an artist" : "an album");
        return 0;
    }
    if (mkdir(library, 0755) && errno != EEXIST) {
        tell(say, ctx, "not sorted: no folder %s", library);
        return 0;
    }
    char *adir = folder(library, artist, &made_artist), *dir = adir ? folder(adir, a->album, &made) : NULL;
    if (!dir) {
        tell(say, ctx, "not sorted: cannot make the folder: %s", strerror(errno));
        if (adir && made_artist) rmdir(adir);
        free(adir);
        return 0;
    }
    if (!made) titles_of(dir, &have);
    for (unsigned i = 0; i < a->nfiles; i++) {
        const char *b = strrchr(a->files[i], '/');
        char *to, name[256];
        struct slsk_tags t;
        int dup = 0, err = 0;
        slsk_tags_read(a->files[i], &t);
        for (unsigned j = 0; j < have.n && t.title[0]; j++) dup |= slsk_same(have.t[j], t.title);
        if (asprintf(&to, "%s/%s", dir, b ? b + 1 : a->files[i]) < 0) continue;
        dup |= !access(to, F_OK);
        if (!dup && rename(a->files[i], to)) err = errno;
        slsk_clean(name, sizeof name, b ? b + 1 : a->files[i]);
        if (dup) tell(say, ctx, "%s: the album has it already, left where it is", name);
        if (err) tell(say, ctx, "%s: cannot move it: %s", name, strerror(err));
        moved += !dup && !err;
        free(to);
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) fsync(fd), close(fd);
    tell(say, ctx, "%u file%s to %s%s", moved, moved == 1 ? "" : "s", dir,
         made_artist ? " (new artist)"
         : made      ? " (new album)"
                     : "");
    if (made && !moved) rmdir(dir);
    if (made_artist && !moved) rmdir(adir);
    for (unsigned i = 0; i < a->nfiles; i++) { /* the downloads' own folders, once they are empty */
        char *from = strdup(a->files[i]), *s = from ? strrchr(from, '/') : NULL;
        if (s) *s = 0, rmdir(from);
        free(from);
    }
    free(have.t), free(adir), free(dir);
    return moved;
}
