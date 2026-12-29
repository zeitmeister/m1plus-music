/* Tags of a finished file; see tags.h.
 *
 * MIT licence (see LICENSE).
 *
 * The files come from strangers: every length is checked against what is left of the part it lies in, and nothing longer than a name is ever held in memory (a cover picture is skipped).
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include "tags.h"
#include "slsk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TEXT 1024 /* bytes read of a value */

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}
static uint32_t sync32(const uint8_t *p) {
    return (uint32_t)(p[0] & 127) << 21 | (uint32_t)(p[1] & 127) << 14 | (uint32_t)(p[2] & 127) << 7 | (p[3] & 127);
}
static int at(FILE *f, uint64_t pos, void *b, size_t n) {
    return !fseeko(f, (off_t)pos, SEEK_SET) && fread(b, 1, n, f) == n;
}

/* The first value wins: a file may name several artists, the main one first. */
static void set(char out[TAG_MAX], const char *s) {
    char b[TAG_MAX];
    if (out[0]) return;
    while (*s == ' ' || *s == '\t') s++;
    slsk_clean(b, sizeof b, s);
    size_t n = strlen(b);
    while (n && b[n - 1] == ' ') n--;
    b[n] = 0;
    memcpy(out, b, sizeof b);
}
static void named(struct slsk_tags *t, const char *key, const char *v) {
    if (!strcasecmp(key, "ARTIST"))
        set(t->artist, v);
    else if (!strcasecmp(key, "ALBUMARTIST") || !strcasecmp(key, "ALBUM ARTIST") || !strcasecmp(key, "ALBUM_ARTIST"))
        set(t->albumartist, v);
    else if (!strcasecmp(key, "ALBUM"))
        set(t->album, v);
    else if (!strcasecmp(key, "TITLE"))
        set(t->title, v);
    else if (!strcasecmp(key, "COMPILATION"))
        t->compilation |= *v == '1';
}

/* ---- Vorbis comments, in a FLAC block or in the second packet of an Ogg stream ---- */

struct src { /* bytes in order: left of them in all, or the packets of an Ogg stream */
    FILE *f;
    uint64_t left;
    int ogg, seg, nseg, ended; /* ended: the packet is over */
    unsigned pages;
    uint8_t lace[255];
};
static int ogg_page(struct src *s) {
    uint8_t h[27];
    if (s->pages++ > 4096 || fread(h, 1, 27, s->f) != 27 || memcmp(h, "OggS", 4) ||
        fread(s->lace, 1, h[26], s->f) != h[26])
        return -1;
    s->seg = 0, s->nseg = h[26];
    return 0;
}
static int get(struct src *s, uint8_t *out, uint64_t n) { /* out NULL: pass over */
    while (n) {
        uint64_t k = n;
        if (s->ogg && !s->left) {
            if (s->ended) return -1;
            while (s->seg == s->nseg)
                if (ogg_page(s)) return -1;
            s->left = s->lace[s->seg++], s->ended = s->left < 255;
            continue;
        }
        if (k > s->left) k = s->left;
        if (!k) return -1;
        if (out ? fread(out, 1, k, s->f) != k : fseeko(s->f, (off_t)k, SEEK_CUR) != 0) return -1;
        if (out) out += k;
        s->left -= k, n -= k;
    }
    return 0;
}
static int comments(struct src *s, struct slsk_tags *t) {
    uint8_t b[TEXT + 1];
    if (get(s, b, 4) || get(s, NULL, le32(b)) || get(s, b, 4)) return -1;
    for (uint32_t i = le32(b); i; i--) {
        if (get(s, b, 4)) return -1;
        uint32_t n = le32(b), k = n < TEXT ? n : TEXT;
        if (get(s, b, k)) return -1;
        b[k] = 0;
        char *v = strchr((char *)b, '=');
        if (v) *v = 0, named(t, (char *)b, v + 1);
        if (get(s, NULL, n - k)) return -1;
    }
    return 0;
}
static int flac(FILE *f, uint64_t pos, struct slsk_tags *t) {
    uint8_t h[4];
    pos += 4;
    for (int i = 0; i < 128 && at(f, pos, h, 4); i++) {
        uint32_t n = be32(h) & 0xffffff;
        if ((h[0] & 127) == 4) {
            struct src s = {.f = f, .left = n};
            return comments(&s, t);
        }
        if (h[0] & 128) break;
        pos += 4 + n;
    }
    return -1;
}
static int ogg(FILE *f, struct slsk_tags *t) {
    struct src s = {.f = f, .ogg = 1};
    uint8_t b[8];
    rewind(f);
    while (!get(&s, b, 1)) {
    } /* the first packet */
    s.ended = 0;
    if (get(&s, b, 7)) return -1;
    if (!memcmp(b, "\3vorbis", 7)) return comments(&s, t);
    if (memcmp(b, "OpusTag", 7) || get(&s, b, 1)) return -1;
    return comments(&s, t);
}

/* ---- ID3v2 ---- */

struct id3 {
    FILE *f;
    uint32_t left;
    int unsync, ff; /* unsync: a zero after 0xff was put in by the writer */
};
static int id3_get(struct id3 *s, uint8_t *out, uint32_t n) {
    if (!s->unsync) {
        if (n > s->left || (out ? fread(out, 1, n, s->f) != n : fseeko(s->f, n, SEEK_CUR) != 0)) return -1;
        s->left -= n;
        return 0;
    }
    while (n) {
        int c = s->left ? (s->left--, getc(s->f)) : EOF;
        if (c == EOF) return -1;
        if (s->ff && !c) {
            s->ff = 0;
            continue;
        }
        s->ff = c == 255;
        if (out) *out++ = (uint8_t)c;
        n--;
    }
    return 0;
}
static size_t utf8(char *o, unsigned v) {
    if (v < 0x80) return o[0] = (char)v, 1;
    if (v < 0x800) return o[0] = (char)(0xc0 | v >> 6), o[1] = (char)(0x80 | (v & 63)), 2;
    if (v < 0x10000)
        return o[0] = (char)(0xe0 | v >> 12), o[1] = (char)(0x80 | (v >> 6 & 63)), o[2] = (char)(0x80 | (v & 63)), 3;
    return o[0] = (char)(0xf0 | v >> 18), o[1] = (char)(0x80 | (v >> 12 & 63)), o[2] = (char)(0x80 | (v >> 6 & 63)),
           o[3] = (char)(0x80 | (v & 63)), 4;
}
static void id3_text(const uint8_t *b, size_t n, char *out) { /* out: 3 * TEXT + 4 */
    size_t o = 0;
    int enc = b[0], big = enc == 2;
    b++, n--;
    if (enc == 0 || enc == 3) {
        for (; n && *b; b++, n--)
            if (enc == 3)
                out[o++] = (char)*b;
            else
                o += utf8(out + o, *b);
    } else if (enc < 3) {
        for (; n > 1; b += 2, n -= 2) {
            unsigned v = big ? (unsigned)b[0] << 8 | b[1] : (unsigned)b[1] << 8 | b[0];
            if (!v) break;
            if (v == 0xfeff) continue;
            if (v == 0xfffe) {
                big = !big;
                continue;
            }
            if (v >= 0xd800 && v < 0xdc00 && n > 3) {
                unsigned w = big ? (unsigned)b[2] << 8 | b[3] : (unsigned)b[3] << 8 | b[2];
                if (w >= 0xdc00 && w < 0xe000) v = 0x10000 + ((v & 1023) << 10) + (w & 1023), b += 2, n -= 2;
            }
            o += utf8(out + o, v);
        }
    }
    out[o] = 0;
}
static int id3(FILE *f, uint64_t pos, struct slsk_tags *t) {
    static const struct {
        char id[5], old[4];
        const char *key;
    } F[] = {{"TPE1", "TP1", "ARTIST"},
             {"TPE2", "TP2", "ALBUMARTIST"},
             {"TALB", "TAL", "ALBUM"},
             {"TIT2", "TT2", "TITLE"},
             {"TCMP", "TCP", "COMPILATION"}};
    uint8_t h[10], b[TEXT];
    char text[3 * TEXT + 4];
    if (!at(f, pos, h, 10) || memcmp(h, "ID3", 3) || h[3] < 2 || h[3] > 4) return -1;
    int v = h[3], all = h[5] & 128;
    struct id3 s = {.f = f, .left = sync32(h + 6), .unsync = all && v < 4};
    if (h[5] & 64 && v > 2) { /* the extended header */
        if (id3_get(&s, b, 4)) return -1;
        uint32_t n = v == 4 ? sync32(b) : be32(b);
        if (v == 4 && n < 4) return -1;
        if (id3_get(&s, NULL, v == 4 ? n - 4 : n)) return -1;
    }
    for (;;) {
        uint32_t hl = v == 2 ? 6 : 10, n;
        if (id3_get(&s, h, hl) || !h[0]) break;
        n = v == 2 ? (uint32_t)h[3] << 16 | (uint32_t)h[4] << 8 | h[5] : v == 3 ? be32(h + 4) : sync32(h + 4);
        const char *key = NULL;
        for (size_t i = 0; i < sizeof F / sizeof *F; i++)
            if (v == 2 ? !memcmp(h, F[i].old, 3) : !memcmp(h, F[i].id, 4)) key = F[i].key;
        int flags = v == 2 ? 0 : h[9], packed = v == 3 ? flags & 0xc0 : flags & 0x0c;
        if (!key || packed || n < 2) {
            if (id3_get(&s, NULL, n)) break;
            continue;
        }
        uint32_t k = n < TEXT ? n : TEXT, from = 0;
        if (id3_get(&s, b, k) || id3_get(&s, NULL, n - k)) break;
        if (v == 4 && flags & 1) from = 4; /* a length in front */
        if (v == 4 && (all || flags & 2)) {
            uint32_t o = from;
            for (uint32_t i = from; i < k; i++)
                if (!(i > from && b[i - 1] == 255 && !b[i])) b[o++] = b[i];
            k = o;
        }
        if (v == 3 && flags & 0x20) from = 1; /* a group number in front */
        if (v == 4 && flags & 0x40) from++;
        if (k <= from + 1) continue;
        id3_text(b + from, k - from, text);
        named(t, key, text);
    }
    return 0;
}

/* ---- MP4 ---- */

static int mp4(FILE *f, uint64_t pos, uint64_t end, int depth, struct slsk_tags *t) {
    static const char *const PATH[] = {"moov", "udta", "meta", "ilst"};
    static const struct {
        char id[5];
        const char *key;
    } A[] = {{"\251ART", "ARTIST"}, {"aART", "ALBUMARTIST"}, {"\251alb", "ALBUM"}, {"\251nam", "TITLE"}, {"cpil", ""}};
    uint8_t h[16], b[TEXT + 1];
    for (int i = 0; i < 4096 && pos + 8 <= end && at(f, pos, h, 8); i++) {
        uint64_t n = be32(h), hl = 8;
        if (n == 1) {
            if (!at(f, pos + 8, h + 8, 8)) return -1;
            n = (uint64_t)be32(h + 8) << 32 | be32(h + 12), hl = 16;
        }
        if (!n) n = end - pos;
        if (n < hl || n > end - pos) return -1;
        if (depth < 4) {
            if (!memcmp(h + 4, PATH[depth], 4)) return mp4(f, pos + hl + (depth == 2 ? 4 : 0), pos + n, depth + 1, t);
        } else {
            for (size_t j = 0; j < sizeof A / sizeof *A; j++) {
                uint8_t d[16];
                if (memcmp(h + 4, A[j].id, 4) || n < hl + 17 || !at(f, pos + hl, d, 16) || memcmp(d + 4, "data", 4))
                    continue;
                uint64_t len = be32(d);
                if (len < 17 || len > n - hl) continue;
                size_t k = len - 16 < TEXT ? (size_t)(len - 16) : TEXT;
                if (!at(f, pos + hl + 16, b, k)) return -1;
                b[k] = 0;
                if (!A[j].key[0])
                    t->compilation |= b[0] != 0;
                else
                    named(t, A[j].key, (char *)b);
            }
        }
        pos += n;
    }
    return depth == 4 ? 0 : -1;
}

/* ---- the others ---- */

static int ape(FILE *f, uint64_t size, struct slsk_tags *t) { /* APEv2, at the end of APE and WavPack files */
    uint8_t h[32], b[TEXT + 1], c;
    if (size < 32 || !at(f, size - 32, h, 32) || memcmp(h, "APETAGEX", 8)) return -1;
    uint32_t len = le32(h + 12), count = le32(h + 16);
    if (len < 32 || len > size) return -1;
    uint64_t pos = size - len, end = size - 32;
    for (; count && pos + 8 < end && at(f, pos, h, 8); count--) {
        uint32_t n = le32(h);
        char key[32];
        size_t k = 0;
        for (pos += 8; pos < end && fread(&c, 1, 1, f) == 1 && c; pos++)
            if (k + 1 < sizeof key) key[k++] = (char)c;
        key[k] = 0, pos++;
        if (n > end - pos) return -1;
        size_t m = n < TEXT ? n : TEXT;
        if (!at(f, pos, b, m)) return -1;
        b[m] = 0;
        if (!(h[4] & 6)) named(t, key, (char *)b);
        pos += n;
    }
    return 0;
}
static int chunks(FILE *f, uint64_t size, int big, struct slsk_tags *t) { /* WAV and AIFF: ID3 in a chunk */
    uint8_t h[8];
    uint64_t pos = 12;
    for (int i = 0; i < 1024 && pos + 8 < size && at(f, pos, h, 8); i++) {
        if (!strncasecmp((char *)h, "ID3 ", 4)) return id3(f, pos + 8, t);
        uint64_t n = big ? be32(h + 4) : le32(h + 4);
        pos += 8 + n + (n & 1);
    }
    return -1;
}

int slsk_tags_read(const char *path, struct slsk_tags *t) {
    uint8_t h[28];
    memset(t, 0, sizeof *t);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int r = -1;
    off_t end = fseeko(f, 0, SEEK_END) ? -1 : ftello(f);
    uint64_t size = end > 0 ? (uint64_t)end : 0, pos = 0;
    if (size > 128 && at(f, 0, h, 28)) {
        if (!memcmp(h, "ID3", 3)) {
            uint64_t skip = 10 + (uint64_t)sync32(h + 6);
            if (at(f, skip, h, 4) && !memcmp(h, "fLaC", 4))
                pos = skip; /* some programs put ID3 in front of a FLAC file */
            else
                r = id3(f, 0, t);
        }
        if (!memcmp(h, "fLaC", 4))
            r = flac(f, pos, t);
        else if (!memcmp(h, "OggS", 4))
            r = ogg(f, t);
        else if (!memcmp(h + 4, "ftyp", 4))
            r = mp4(f, 0, size, 0, t);
        else if (!memcmp(h, "RIFF", 4))
            r = chunks(f, size, 0, t);
        else if (!memcmp(h, "FORM", 4))
            r = chunks(f, size, 1, t);
        else if (!memcmp(h, "DSD ", 4))
            r = id3(f, (uint64_t)le32(h + 24) << 32 | le32(h + 20), t);
        if (r) r = ape(f, size, t);
    }
    fclose(f);
    return r || !(t->artist[0] || t->albumartist[0] || t->album[0]) ? -1 : 0;
}
