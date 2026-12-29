/* zlib data (RFC 1950 / 1951) unpacked into memory, so that the client needs no library on the player.
 *
 * MIT licence (see LICENSE). The shape is that of Mark Adler's puff.c (zlib licence): canonical Huffman codes decoded from the count of codes of each length. The data is untrusted: every
 * read and copy is bounded, the output stops at cap, and the checksum at the end must match.
 */
#include "slsk.h"

#include <stdlib.h>
#include <string.h>

struct in {
    const uint8_t *p;
    size_t n, at;
    uint32_t bits;
    unsigned nbits;
    int bad;
    uint8_t *out;
    size_t len, size, cap;
};
struct code {
    uint16_t count[16], sym[288];
};

static unsigned bits(struct in *s, unsigned n) { /* n <= 13 */
    while (s->nbits < n) {
        if (s->at == s->n) {
            s->bad = 1;
            return 0;
        }
        s->bits |= (uint32_t)s->p[s->at++] << s->nbits, s->nbits += 8;
    }
    unsigned v = s->bits & ((1u << n) - 1);
    s->bits >>= n, s->nbits -= n;
    return v;
}
static int room(struct in *s, size_t n) {
    if (n > s->cap - s->len) return s->bad = 1, 0;
    if (s->len + n <= s->size) return 1;
    size_t size = s->size;
    while (size < s->len + n) size *= 2;
    uint8_t *p = realloc(s->out, size);
    if (!p) return s->bad = 1, 0;
    s->out = p, s->size = size;
    return 1;
}
static int build(struct code *c, const uint8_t *lens, unsigned n) { /* 0 complete, > 0 incomplete, < 0 impossible */
    uint16_t at[16];
    int left = 1;
    memset(c->count, 0, sizeof c->count);
    for (unsigned i = 0; i < n; i++) c->count[lens[i]]++;
    if (c->count[0] == n) return 0; /* no codes at all: any use of them fails */
    for (int l = 1; l < 16; l++) {
        left = left * 2 - c->count[l];
        if (left < 0) return left;
    }
    at[1] = 0;
    for (int l = 1; l < 15; l++) at[l + 1] = (uint16_t)(at[l] + c->count[l]);
    for (unsigned i = 0; i < n; i++)
        if (lens[i]) c->sym[at[lens[i]]++] = (uint16_t)i;
    return left;
}
static int sym(struct in *s, const struct code *c) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= (int)bits(s, 1);
        if (s->bad) return -1;
        int count = c->count[l];
        if (code - count < first) return c->sym[index + (code - first)];
        index += count, first = (first + count) << 1, code <<= 1;
    }
    s->bad = 1;
    return -1;
}
static void codes(struct in *s, const struct code *lit, const struct code *dist) {
    static const uint16_t LBASE[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                       31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                     2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t DBASE[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                       33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                     6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int v = sym(s, lit);
        if (s->bad || v == 256) return;
        if (v < 256) {
            if (!room(s, 1)) return;
            s->out[s->len++] = (uint8_t)v;
            continue;
        }
        if (v > 285) break;
        size_t len = LBASE[v - 257] + bits(s, LEXT[v - 257]);
        int d = sym(s, dist);
        if (s->bad || d > 29) break;
        size_t back = DBASE[d] + bits(s, DEXT[d]);
        if (s->bad || back > s->len || !room(s, len)) break;
        for (; len; len--, s->len++) s->out[s->len] = s->out[s->len - back];
    }
    s->bad = 1;
}
static void block(struct in *s, unsigned type) {
    struct code lit, dist;
    uint8_t lens[320];
    if (type == 0) {
        s->bits = 0, s->nbits = 0;
        if (s->n - s->at < 4) {
            s->bad = 1;
            return;
        }
        const uint8_t *p = s->p + s->at;
        size_t len = p[0] | (size_t)p[1] << 8;
        if ((p[0] ^ p[2]) != 255 || (p[1] ^ p[3]) != 255 || s->n - s->at - 4 < len) s->bad = 1;
        if (s->bad || !room(s, len)) return;
        memcpy(s->out + s->len, p + 4, len);
        s->len += len, s->at += 4 + len;
        return;
    }
    if (type == 1) {
        memset(lens, 8, 144), memset(lens + 144, 9, 112), memset(lens + 256, 7, 24), memset(lens + 280, 8, 8);
        build(&lit, lens, 288);
        memset(lens, 5, 30);
        build(&dist, lens, 30);
        codes(s, &lit, &dist);
        return;
    }
    static const uint8_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    unsigned nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4, i;
    s->bad |= type == 3 || nlen > 286 || ndist > 30;
    memset(lens, 0, sizeof lens);
    for (i = 0; i < ncode && !s->bad; i++) lens[ORDER[i]] = (uint8_t)bits(s, 3);
    if (s->bad || build(&lit, lens, 19)) {
        s->bad = 1;
        return;
    }
    for (i = 0; i < nlen + ndist && !s->bad;) {
        int v = sym(s, &lit);
        if (v < 16) {
            if (v >= 0) lens[i++] = (uint8_t)v;
            continue;
        }
        unsigned val = 0, rep;
        if (v == 16) {
            if (!i)
                s->bad = 1;
            else
                val = lens[i - 1];
            rep = 3 + bits(s, 2);
        } else {
            rep = v == 17 ? 3 + bits(s, 3) : 11 + bits(s, 7);
        }
        if (i + rep > nlen + ndist) s->bad = 1;
        while (!s->bad && rep--) lens[i++] = (uint8_t)val;
    }
    if (s->bad || !lens[256]) {
        s->bad = 1;
        return;
    }
    int e = build(&lit, lens, nlen);
    if (e < 0 || (e > 0 && nlen - lit.count[0] != 1)) s->bad = 1;
    e = build(&dist, lens + nlen, ndist);
    if (e < 0 || (e > 0 && ndist - dist.count[0] != 1)) s->bad = 1;
    if (!s->bad) codes(s, &lit, &dist);
}

uint8_t *slsk_inflate(const uint8_t *in, size_t n, size_t cap, size_t *out_n) {
    struct in s = {.p = in, .n = n, .at = 2, .size = 4096, .cap = cap};
    if (n < 6 || (in[0] & 15) != 8 || in[0] >> 4 > 7 || (in[0] << 8 | in[1]) % 31 || in[1] & 32) return NULL;
    if (!(s.out = malloc(s.size))) return NULL;
    for (int last = 0; !last && !s.bad;) {
        last = (int)bits(&s, 1);
        unsigned type = bits(&s, 2);
        if (!s.bad) block(&s, type);
    }
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < s.len; i++) a = (a + s.out[i]) % 65521, b = (b + a) % 65521;
    const uint8_t *t = in + s.at;
    if (s.bad || n - s.at < 4 ||
        ((uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | t[3]) != (b << 16 | a)) {
        free(s.out);
        return NULL;
    }
    *out_n = s.len;
    return s.out;
}
