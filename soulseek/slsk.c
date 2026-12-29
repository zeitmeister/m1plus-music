/* The Soulseek client engine; see slsk.h.
 *
 * MIT licence (see LICENSE).
 *
 * Everything that arrives is untrusted: messages are read through the bounded reader (struct rd), lengths are capped before memory is asked for, and names from the network never choose a
 * folder outside outdir.
 */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE
#include "slsk.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MAX_CONN 96
#define MAX_REPLY_CONN 48 /* of them, connections made only because a user wants to answer a search */
#define MAX_ASKS 256 /* users waiting for such a connection */
#define MAX_WANTS 32
#define SERVER_MSG_CAP 65536u /* a longer server message (the room list) is skipped unread */
#define PEER_MSG_CAP 262144u
#define PEER_BUF_TOTAL 4194304u /* unfinished messages of all users together */
#define INFLATE_CAP 2097152u
#define SYNC_BYTES 524288u /* written to the card this often: one long write would hold it from the music */
#define CHUNK 65536
#define FREE_MARGIN (32ull << 20) /* the disk keeps this much free */
#define VERSION_MAJOR 177 /* the number set aside for experimental clients */
#define VERSION_MINOR 1101
#define SEARCH_GAP_MS 5000
#define CONNECT_MS 10000
#define ASK_MS 20000
#define WANT_MS 30000
#define STALL_MS 60000
#define IDLE_MS 120000
#define REPLY_CONNECT_MS 4000 /* many users and few places: one that is dead or silent must not hold a place for long */
#define REPLY_SILENT_MS 4000
#define REPLY_IDLE_MS 500
#define REQUEUE_MS 300000
#define MAX_TRIES 3
#define LIST_MS 20000 /* for the list of a folder */
#define COVER_MIN 2048u
#define COVER_MAX 3145728u /* the player has to decode it */

/* ---- bytes ---- */

struct buf {
    uint8_t *p;
    size_t n, cap;
    int bad;
};

static void put(struct buf *b, const void *d, size_t n) {
    if (b->bad || !n) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) {
            b->bad = 1;
            return;
        }
        b->p = p, b->cap = cap;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void put8(struct buf *b, unsigned v) {
    uint8_t c = (uint8_t)v;
    put(b, &c, 1);
}
static void put32(struct buf *b, uint32_t v) {
    uint8_t c[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    put(b, c, 4);
}
static void put64(struct buf *b, uint64_t v) { put32(b, (uint32_t)v), put32(b, (uint32_t)(v >> 32)); }
static void putstr(struct buf *b, const char *s) { put32(b, (uint32_t)strlen(s)), put(b, s, strlen(s)); }
static void drop(struct buf *b, size_t n) {
    if (n) memmove(b->p, b->p + n, b->n - n), b->n -= n;
}
static void buf_free(struct buf *b) { free(b->p), memset(b, 0, sizeof *b); }

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

struct rd { /* reads fail softly: bad is set and zeros are returned */
    const uint8_t *p;
    size_t n;
    int bad;
};
static const uint8_t *take(struct rd *r, size_t n) {
    if (r->bad || n > r->n) {
        r->bad = 1;
        return NULL;
    }
    const uint8_t *p = r->p;
    r->p += n, r->n -= n;
    return p;
}
static unsigned get8(struct rd *r) {
    const uint8_t *p = take(r, 1);
    return p ? *p : 0;
}
static uint32_t get32(struct rd *r) {
    const uint8_t *p = take(r, 4);
    return p ? le32(p) : 0;
}
static uint64_t get64(struct rd *r) {
    uint64_t lo = get32(r);
    return lo | (uint64_t)get32(r) << 32;
}
static const char *getstr(struct rd *r, uint32_t *n) {
    *n = get32(r);
    const uint8_t *p = take(r, *n);
    if (!p) *n = 0;
    return p ? (const char *)p : "";
}
/* A string into a fixed buffer. One that does not fit or holds a NUL is malformed for us. */
static void getfix(struct rd *r, char *out, size_t cap) {
    uint32_t n;
    const char *s = getstr(r, &n);
    if (n >= cap || memchr(s, 0, n)) r->bad = 1, n = 0;
    memcpy(out, s, n), out[n] = 0;
}
static char *getdup(struct rd *r, uint32_t max) {
    uint32_t n;
    const char *s = getstr(r, &n);
    if (r->bad || n > max || memchr(s, 0, n)) {
        r->bad = 1;
        return NULL;
    }
    char *d = malloc(n + 1);
    if (!d) {
        r->bad = 1;
        return NULL;
    }
    memcpy(d, s, n), d[n] = 0;
    return d;
}

/* ---- MD5 (RFC 1321): the login checksum and the names of incomplete files ---- */

static void md5_block(uint32_t h[4], const uint8_t *p) {
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const uint8_t S[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16)
            f = (b & c) | (~b & d), g = i;
        else if (i < 32)
            f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
        else if (i < 48)
            f = b ^ c ^ d, g = (3 * i + 5) & 15;
        else
            f = c ^ (b | ~d), g = (7 * i) & 15;
        f += a + K[i] + le32(p + 4 * g);
        int s = S[i / 16][i & 3];
        a = d, d = c, c = b, b += f << s | f >> (32 - s);
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d;
}
static void md5_hex(const void *data, size_t n, char out[33]) {
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    const uint8_t *p = data;
    size_t left = n;
    for (; left >= 64; left -= 64, p += 64) md5_block(h, p);
    uint8_t t[128] = {0};
    memcpy(t, p, left), t[left] = 0x80;
    size_t end = left < 56 ? 64 : 128;
    for (int i = 0; i < 8; i++) t[end - 8 + i] = (uint8_t)((uint64_t)n * 8 >> (8 * i));
    md5_block(h, t);
    if (end == 128) md5_block(h, t + 64);
    for (int i = 0; i < 16; i++) sprintf(out + 2 * i, "%02x", (unsigned)(h[i / 4] >> (8 * (i & 3)) & 255));
}

/* ---- the engine ---- */

enum cstate { S_CONNECTING, S_INIT, S_OPEN, S_TOKEN, S_DATA };

struct conn {
    int fd, dead, server, asked,
        answered; /* asked: made because the server told us to; answered: it brought a search answer */
    enum cstate st;
    char type; /* 'P' messages, 'F' a file */
    char user[SLSK_USER_MAX];
    uint32_t token;
    struct buf in, out;
    size_t skip; /* bytes of a too long server message still to pass over */
    uint64_t t0, t;
    struct slsk_dl *dl;
};
struct ask { /* the server: this user wants us to connect */
    char user[SLSK_USER_MAX], type;
    uint32_t ip, port, token;
    uint64_t t;
};
struct want { /* we want a message connection to this user */
    char user[SLSK_USER_MAX];
    uint32_t token;
    int used, direct_failed, indirect_failed;
    uint64_t t;
};
struct slsk {
    struct slsk_config cfg;
    char *user, *password, *outdir;
    int lfd, logged_in, over;
    uint64_t now, t_ping, t_search;
    uint32_t next_token, search_token;
    struct conn *srv, *conns[MAX_CONN];
    unsigned nconn;
    struct ask asks[MAX_ASKS];
    unsigned nasks;
    struct want wants[MAX_WANTS];
    struct slsk_reply *replies;
    unsigned nreplies, nfiles;
    struct slsk_folder *folders;
    size_t text;
    struct slsk_dl *dls[SLSK_MAX_DL];
    unsigned ndl;
    struct slsk_stats stats;
    uint8_t chunk[CHUNK];
};

static void dl_start(struct slsk *s, struct slsk_dl *d);

static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
static void emit(struct slsk *s, enum slsk_event ev, const char *text, struct slsk_dl *d) {
    if (s->cfg.event) s->cfg.event(s->cfg.ctx, ev, text ? text : "", d);
}
static void finish(struct slsk *s, enum slsk_event ev, const char *why) {
    if (s->over) return;
    s->over = 1;
    emit(s, ev, why, NULL);
}

void slsk_clean(char *out, size_t cap, const char *in) {
    size_t o = 0;
    const uint8_t *p = (const uint8_t *)in;
    while (*p && o + 5 < cap) {
        int n = *p < 0x80                 ? 1
                : *p >= 0xc2 && *p < 0xe0 ? 2
                : *p >= 0xe0 && *p < 0xf0 ? 3
                : *p >= 0xf0 && *p < 0xf5 ? 4
                                          : 0;
        int ok = n > 0;
        for (int i = 1; i < n && ok; i++) ok = (p[i] & 0xc0) == 0x80;
        if (ok && n == 1) ok = *p >= 0x20 && *p != 0x7f;
        if (ok && n == 2) ok = !(*p == 0xc2 && p[1] < 0xa0); /* C1 controls */
        if (ok && n == 3) {
            unsigned v = (*p & 15u) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u);
            ok = v >= 0x800 && !(v >= 0xd800 && v < 0xe000) && !(v >= 0x202a && v <= 0x202e) &&
                 !(v >= 0x2066 && v <= 0x2069);
        }
        if (ok && n == 4) {
            unsigned v = (*p & 7u) << 18 | (p[1] & 63u) << 12 | (p[2] & 63u) << 6 | (p[3] & 63u);
            ok = v >= 0x10000 && v <= 0x10ffff;
        }
        if (!ok) {
            out[o++] = '?', p++;
            continue;
        }
        while (n--) out[o++] = (char)*p++;
    }
    out[o] = 0;
}

/* ---- connections ---- */

static struct conn *conn_new(struct slsk *s, int fd, enum cstate st) {
    struct conn *c = s->nconn < MAX_CONN ? calloc(1, sizeof *c) : NULL;
    if (!c) {
        close(fd);
        return NULL;
    }
    c->fd = fd, c->st = st, c->t0 = c->t = s->now;
    s->conns[s->nconn++] = c;
    return c;
}
static struct conn *dial(struct slsk *s, uint32_t ip, uint32_t port) {
    unsigned a = ip >> 24, b = ip >> 16 & 255;
    if (!ip || !port || port > 65535 || a == 0 || a >= 224) return NULL;
    if (!s->cfg.allow_private &&
        (a == 127 || a == 10 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b < 32) || (a == 169 && b == 254)))
        return NULL; /* nobody on the internet gets to point us at the home network */
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return NULL;
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(ip)};
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) && errno != EINPROGRESS) {
        close(fd);
        return NULL;
    }
    return conn_new(s, fd, S_CONNECTING);
}
static size_t msg_begin(struct buf *b, uint32_t code) {
    size_t at = b->n;
    put32(b, 0), put32(b, code);
    return at;
}
static void msg_end(struct buf *b, size_t at) {
    if (b->bad) return;
    uint32_t n = (uint32_t)(b->n - at - 4);
    for (int i = 0; i < 4; i++) b->p[at + (size_t)i] = (uint8_t)(n >> (8 * i));
}
static void send_cant_connect(struct slsk *s, uint32_t token, const char *user) {
    struct buf *b = &s->srv->out;
    size_t m = msg_begin(b, 1001);
    put32(b, token), putstr(b, user);
    msg_end(b, m);
}
static struct conn *peer_conn(struct slsk *s, const char *user) {
    for (unsigned i = s->nconn; i-- > 0;) {
        struct conn *c = s->conns[i];
        if (!c->dead && !c->server && c->type == 'P' && c->st == S_OPEN && !strcmp(c->user, user)) return c;
    }
    return NULL;
}

/* ---- downloads ---- */

static void dl_state(struct slsk *s, struct slsk_dl *d, enum slsk_state st) {
    d->t_ms = s->now - d->t_state, d->state = st, d->t_state = s->now;
    emit(s, SLSK_DOWNLOAD, NULL, d);
}
static void dl_detach(struct slsk_dl *d) {
    if (d->file) fclose(d->file);
    d->file = NULL;
    if (d->conn) ((struct conn *)d->conn)->dl = NULL, ((struct conn *)d->conn)->dead = 1;
    d->conn = NULL;
}
static void dl_fail(struct slsk *s, struct slsk_dl *d, const char *why) {
    dl_detach(d);
    snprintf(d->why, sizeof d->why, "%s", why);
    dl_state(s, d, DL_FAILED);
}
/* A transfer that broke off: again after a pause, from where it stopped. */
static void dl_retry(struct slsk *s, struct slsk_dl *d, const char *why) {
    int moved = d->state == DL_ACTIVE && d->have > d->start;
    dl_detach(d);
    if (moved) d->tries = 0;
    if (++d->tries > MAX_TRIES) {
        dl_fail(s, d, why);
        return;
    }
    d->t_retry = s->now + (uint64_t)d->tries * 5000;
    dl_state(s, d, DL_CONNECTING);
}
static void dl_queue(struct slsk *s, struct conn *c, struct slsk_dl *d) {
    int list = d->cover && !d->size; /* first: what is in the folder */
    size_t m = msg_begin(&c->out, list ? 36 : 43);
    if (list)
        put32(&c->out, s->next_token++), put32(&c->out, (uint32_t)strlen(d->path) - 1),
            put(&c->out, d->path, strlen(d->path) - 1);
    else
        putstr(&c->out, d->path);
    msg_end(&c->out, m);
    d->t_place = s->now, d->place = 0;
    dl_state(s, d, DL_QUEUED);
}
static void dl_queue_all(struct slsk *s, struct conn *c) {
    for (unsigned i = 0; i < s->ndl; i++)
        if (s->dls[i]->state == DL_CONNECTING && !s->dls[i]->t_retry && !strcmp(s->dls[i]->user, c->user))
            dl_queue(s, c, s->dls[i]);
}
static void want_failed(struct slsk *s, struct want *w, const char *why) {
    w->used = 0;
    for (unsigned i = 0; i < s->ndl; i++) {
        struct slsk_dl *d = s->dls[i];
        if (d->state == DL_CONNECTING && !d->t_retry && !strcmp(d->user, w->user))
            d->unreachable = 1, dl_fail(s, d, why);
    }
}
static void dl_start(struct slsk *s, struct slsk_dl *d) {
    d->t_retry = 0;
    struct conn *c = peer_conn(s, d->user);
    if (c) {
        dl_queue(s, c, d);
        return;
    }
    struct want *w = NULL;
    for (int i = 0; i < MAX_WANTS; i++) {
        if (s->wants[i].used && !strcmp(s->wants[i].user, d->user)) return;
        if (!s->wants[i].used && !w) w = &s->wants[i];
    }
    if (!w) { /* every place is taken: come back later */
        d->t_retry = s->now + 5000;
        return;
    }
    memset(w, 0, sizeof *w);
    w->used = 1, w->t = s->now, w->token = s->next_token++;
    memcpy(w->user, d->user, sizeof w->user);
    struct buf *b = &s->srv->out;
    size_t m = msg_begin(b, 18); /* ask the user to connect to us ... */
    put32(b, w->token), putstr(b, w->user), putstr(b, "P");
    msg_end(b, m);
    m = msg_begin(b, 3); /* ... while we find out where to connect to them */
    putstr(b, w->user);
    msg_end(b, m);
}
static struct slsk_dl *dl_find(struct slsk *s, const char *user, const char *path) {
    for (unsigned i = s->ndl; i-- > 0;)
        if (!strcmp(s->dls[i]->user, user) && !strcmp(s->dls[i]->path, path)) return s->dls[i];
    return NULL;
}

/* One path component from a name off the network: valid on FAT and exFAT, never "..", never hidden. */
void slsk_safe_name(char *out, size_t cap, const char *in, size_t n) {
    char raw[512], tmp[600];
    if (n >= sizeof raw) in += n - (sizeof raw - 1), n = sizeof raw - 1; /* keep the end: the extension is there */
    memcpy(raw, in, n), raw[n] = 0;
    slsk_clean(tmp, sizeof tmp, raw);
    for (char *p = tmp; *p; p++)
        if (strchr("<>:\"/\\|?*", *p)) *p = '_';
    size_t len = strlen(tmp);
    while (len && (tmp[len - 1] == '.' || tmp[len - 1] == ' ')) tmp[--len] = 0;
    char *b = tmp;
    while (*b == '.' || *b == ' ') b++;
    len = strlen(b);
    if (len >= cap) {
        const char *dot = strrchr(b, '.');
        size_t ext = dot && strlen(dot) <= 8 ? strlen(dot) : 0, keep = cap - 1 - ext;
        while (keep && ((unsigned char)b[keep] & 0xc0) == 0x80) keep--;
        memmove(b + keep, b + len - ext, ext + 1);
    }
    snprintf(out, cap, "%s", *b ? b : "unnamed");
}

/* Where a download goes on our side; as: its name there, NULL the owner's. */
static int dl_paths(struct slsk *s, struct slsk_dl *d, const char *as) {
    const char *base = strrchr(d->path, '\\'), *dir = d->path;
    size_t dirlen = 0;
    if (base) {
        for (const char *p = d->path; p < base; p++)
            if (*p == '\\') dir = p + 1;
        dirlen = (size_t)(base - dir);
    }
    base = as ? as : base ? base + 1 : d->path;
    char folder[121], name[161], key[33] = "";
    slsk_safe_name(folder, sizeof folder, dir, dirlen);
    slsk_safe_name(name, sizeof name, base, strlen(base));
    struct buf k = {
        0}; /* two owners' files are never joined into one: the name of the part holds who, what and how long */
    putstr(&k, d->user), putstr(&k, d->path), put64(&k, d->size);
    if (!k.bad) md5_hex(k.p, k.n, key);
    if (asprintf(&d->dest, "%s/%s/%s", s->outdir, folder, name) < 0) d->dest = NULL;
    if (k.bad || asprintf(&d->part, "%s/%s/.%.16s.part", s->outdir, folder, key) < 0) d->part = NULL;
    buf_free(&k);
    return d->dest && d->part ? 0 : -1;
}
static struct slsk_dl *dl_new(struct slsk *s, const char *user, const char *path, size_t pathlen, uint64_t size) {
    if (s->ndl == SLSK_MAX_DL || strlen(user) >= SLSK_USER_MAX) return NULL;
    struct slsk_dl *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    strcpy(d->user, user), d->path = strndup(path, pathlen), d->size = size;
    if (!d->path || (size && dl_paths(s, d, NULL))) {
        free(d->path), free(d->dest), free(d->part), free(d);
        return NULL;
    }
    return s->dls[s->ndl++] = d;
}
static int dl_have(struct slsk *s, struct slsk_dl *d) { /* here already, from an earlier session */
    struct stat st;
    if (stat(d->dest, &st) || (uint64_t)st.st_size != d->size) return 0;
    d->have = d->size;
    dl_state(s, d, DL_DONE);
    return 1;
}
struct slsk_dl *slsk_get(struct slsk *s, const char *user, const char *path, uint64_t size) {
    struct slsk_dl *d = dl_find(s, user, path);
    if (d && d->state != DL_FAILED) return d;
    if (!d && (!size || !(d = dl_new(s, user, path, strlen(path), size)))) return NULL;
    d->tries = 0, d->unreachable = 0, d->why[0] = 0;
    if (dl_have(s, d)) return d;
    dl_state(s, d, DL_CONNECTING);
    dl_start(s, d);
    return d;
}
struct slsk_dl *slsk_get_cover(struct slsk *s, const char *user, const char *path) {
    const char *base = strrchr(path, '\\');
    struct slsk_dl *d = base ? dl_new(s, user, path, (size_t)(base - path) + 1, 0) : NULL;
    if (!d) return NULL;
    d->cover = 1;
    dl_state(s, d, DL_CONNECTING);
    dl_start(s, d);
    return d;
}

static int has_word(const char *s, size_t n, const char *w) { /* w in s, with no letter beside it */
    size_t k = strlen(w);
    for (size_t i = 0; i + k <= n; i++)
        if (!strncasecmp(s + i, w, k) && !(i && isalpha((unsigned char)s[i - 1])) &&
            !(i + k < n && isalpha((unsigned char)s[i + k])))
            return 1;
    return 0;
}
static int cover_rank(const char *name, uint32_t n, uint64_t size) { /* 0: not a front cover */
    static const char *const NOT[] = {"back", "cd",     "disc",  "disk", "booklet",  "inlay",    "inside",
                                      "tray", "matrix", "label", "obi",  "spectrum", "spectrals"};
    static const char *const FRONT[] = {"cover", "folder", "front"};
    uint32_t e = n;
    while (e && name[e - 1] != '.') e--;
    if (!e || size < COVER_MIN || size > COVER_MAX) return 0;
    if (!(n - e == 3 && (!strncasecmp(name + e, "jpg", 3) || !strncasecmp(name + e, "png", 3))) &&
        !(n - e == 4 && !strncasecmp(name + e, "jpeg", 4)))
        return 0;
    for (size_t i = 0; i < sizeof NOT / sizeof *NOT; i++)
        if (has_word(name, e - 1, NOT[i])) return 0;
    for (size_t i = 0; i < sizeof FRONT / sizeof *FRONT; i++)
        if (has_word(name, e - 1, FRONT[i])) return strlen(FRONT[i]) == e - 1 ? 3 : 2;
    return 1;
}
/* A folder's list: the cover asked for becomes a download like any other. */
static void folder_list(struct slsk *s, struct conn *c, const uint8_t *p, size_t n) {
    size_t len;
    uint8_t *raw = slsk_inflate(p, n, INFLATE_CAP, &len);
    if (!raw) return;
    struct rd r = {raw, len, 0};
    uint32_t dlen, best_len = 0;
    get32(&r), getstr(&r, &dlen);
    struct slsk_dl *d = NULL;
    const char *best = NULL;
    uint64_t best_size = 0;
    int rank = 0;
    for (uint32_t i = get32(&r); i && !r.bad; i--) {
        const char *dir = getstr(&r, &dlen);
        struct slsk_dl *here = NULL;
        if (dlen && dir[dlen - 1] == '\\') dlen--;
        for (unsigned j = 0; j < s->ndl; j++) {
            struct slsk_dl *x = s->dls[j];
            if (x->cover && !x->size && x->state == DL_QUEUED && !strcmp(x->user, c->user) &&
                strlen(x->path) == dlen + 1 && !memcmp(x->path, dir, dlen))
                here = x;
        }
        if (here) d = here;
        for (uint32_t k = get32(&r); k && !r.bad; k--) {
            uint32_t nlen, elen;
            get8(&r);
            const char *name = getstr(&r, &nlen);
            uint64_t size = get64(&r);
            getstr(&r, &elen);
            for (uint32_t a = get32(&r); a && !r.bad; a--) get64(&r);
            if (!here || r.bad || nlen > 255 || memchr(name, 0, nlen) || memchr(name, '\\', nlen)) continue;
            int q = cover_rank(name, nlen, size);
            if (q > rank || (q && q == rank && size > best_size))
                rank = q, best = name, best_len = nlen, best_size = size;
        }
    }
    char *path = NULL;
    if (d && best && asprintf(&path, "%s%.*s", d->path, (int)best_len, best) < 0) path = NULL;
    if (d && !path) {
        dl_fail(s, d, "no cover in the folder");
    } else if (d) {
        free(d->path), d->path = path, d->size = best_size;
        if (dl_paths(s, d, strcasecmp(path + strlen(path) - 3, "png") ? "cover.jpg" : "cover.png"))
            dl_fail(s, d, "no memory");
        else if (!dl_have(s, d))
            dl_queue(s, c, d);
    }
    free(raw);
}

static int dl_open(struct slsk_dl *d, char *why, size_t whylen) {
    for (char *p = d->part + 1; (p = strchr(p, '/')); p++)
        *p = 0, mkdir(d->part, 0755), *p = '/'; /* what is missing shows below */
    char *slash = strrchr(d->part, '/');
    *slash = 0;
    struct statvfs v;
    int nov = statvfs(d->part, &v);
    *slash = '/';
    int fd = open(d->part, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        snprintf(why, whylen, "cannot write the file: %s", strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    uint64_t have = (uint64_t)st.st_size;
    if (have >= d->size) have = 0;
    if (!nov && (uint64_t)v.f_bavail * v.f_frsize < d->size - have + FREE_MARGIN) {
        snprintf(why, whylen, "not enough free space");
        close(fd);
        return -1;
    }
    if ((!have && ftruncate(fd, 0)) || lseek(fd, (off_t)have, SEEK_SET) < 0 || !(d->file = fdopen(fd, "wb"))) {
        snprintf(why, whylen, "cannot write the file: %s", strerror(errno));
        close(fd);
        return -1;
    }
    d->have = d->start = have, d->unsynced = 0;
    return 0;
}
static void dl_done(struct slsk *s, struct slsk_dl *d) {
    int bad = fflush(d->file) || fsync(fileno(d->file));
    bad |= fclose(d->file) != 0;
    d->file = NULL;
    if (bad) {
        dl_fail(s, d, "cannot write the file");
        return;
    }
    for (int i = 2; !access(d->dest, F_OK) && i < 100; i++) { /* a different file of that name is kept */
        const char *slash = strrchr(d->dest, '/'), *dot = strrchr(d->dest, '.');
        size_t stem = dot && dot > slash ? (size_t)(dot - d->dest) : strlen(d->dest);
        if (i > 2) stem -= i > 10 ? 5 : 4; /* the " (n)" of the round before */
        char *n;
        if (asprintf(&n, "%.*s (%d)%s", (int)stem, d->dest, i, dot && dot > slash ? dot : "") < 0) break;
        free(d->dest), d->dest = n;
    }
    if (!access(d->dest, F_OK) || rename(d->part, d->dest)) {
        dl_fail(s, d, "cannot name the finished file");
        return;
    }
    dl_detach(d);
    dl_state(s, d, DL_DONE);
}
static void file_data(struct slsk *s, struct conn *c, const uint8_t *p, size_t n) {
    struct slsk_dl *d = c->dl;
    if (!d || !n) return;
    if (n > d->size - d->have) n = (size_t)(d->size - d->have);
    if (fwrite(p, 1, n, d->file) != n) {
        dl_fail(s, d, "cannot write the file");
        return;
    }
    d->have += n, d->unsynced += (unsigned)n;
    if (d->have == d->size)
        dl_done(s, d);
    else if (d->unsynced >= SYNC_BYTES) {
        d->unsynced = 0;
        if (fflush(d->file) || fdatasync(fileno(d->file))) dl_fail(s, d, "cannot write the file");
    }
}
/* The first four bytes of a file connection: which transfer it is. */
static void file_begin(struct slsk *s, struct conn *c, uint32_t token) {
    for (unsigned i = 0; i < s->ndl; i++) {
        struct slsk_dl *d = s->dls[i];
        if (d->state != DL_READY || d->token != token || strcmp(d->user, c->user)) continue;
        char why[96];
        if (dl_open(d, why, sizeof why)) {
            dl_fail(s, d, why);
            break;
        }
        c->dl = d, d->conn = c, c->st = S_DATA;
        put64(&c->out, d->have);
        dl_state(s, d, DL_ACTIVE);
        return;
    }
    c->dead = 1;
}

/* ---- search answers ---- */

static void replies_free(struct slsk *s) {
    for (unsigned i = 0; i < s->nreplies; i++) {
        for (unsigned j = 0; j < s->replies[i].nfiles; j++) free(s->replies[i].files[j].path);
        free(s->replies[i].files);
    }
    free(s->replies), free(s->folders);
    s->replies = NULL, s->folders = NULL, s->nreplies = s->nfiles = 0, s->text = 0;
}
static int is_audio(const char *p, uint32_t n) {
    static const char *const EXT[] = {"mp3", "flac", "m4a",  "ogg", "opus", "wav", "ape", "wv",
                                      "aac", "aif",  "aiff", "dsf", "dff",  "wma", "alac"};
    uint32_t e = n;
    while (e && p[e - 1] != '.' && p[e - 1] != '\\') e--;
    if (!e || p[e - 1] != '.') return 0;
    for (size_t i = 0; i < sizeof EXT / sizeof *EXT; i++)
        if (strlen(EXT[i]) == n - e && !strncasecmp(EXT[i], p + e, n - e)) return 1;
    return 0;
}
static void search_answer(struct slsk *s, const uint8_t *p, size_t n) {
    size_t len;
    uint8_t *raw = slsk_inflate(p, n, INFLATE_CAP, &len);
    if (!raw) {
        s->stats.dropped++;
        return;
    }
    struct rd r = {raw, len, 0};
    struct slsk_reply a = {0};
    getfix(&r, a.user, sizeof a.user);
    uint32_t token = get32(&r), count = get32(&r);
    if (r.bad || token != s->search_token || !s->search_token) {
        free(raw);
        return;
    }
    unsigned cap = 0;
    int full = 0;
    for (uint32_t i = 0; i < count && !r.bad; i++) {
        struct slsk_file f = {0};
        uint32_t plen, elen;
        get8(&r);
        const char *path = getstr(&r, &plen);
        f.size = get64(&r);
        getstr(&r, &elen);
        uint32_t attrs = get32(&r);
        for (uint32_t j = 0; j < attrs && !r.bad; j++) {
            uint32_t code = get32(&r), v = get32(&r);
            if (code == 0) f.kbps = v;
            if (code == 1) f.secs = v;
            if (code == 4) f.hz = v;
            if (code == 5) f.bits = v;
        }
        if (r.bad || !f.size || plen > 1024 || memchr(path, 0, plen) || !is_audio(path, plen)) continue;
        if (a.nfiles == SLSK_MAX_USER_FILES || s->nfiles + a.nfiles >= SLSK_MAX_FILES ||
            s->text + plen + 1 > SLSK_MAX_TEXT) {
            full = 1;
            continue;
        }
        if (a.nfiles == cap) {
            struct slsk_file *g = realloc(a.files, (cap = cap ? cap * 2 : 16) * sizeof *g);
            if (!g) break;
            a.files = g;
        }
        if (!(f.path = strndup(path, plen))) break;
        s->text += plen + 1;
        a.files[a.nfiles++] = f;
    }
    a.slot_free = get8(&r) != 0, a.speed = get32(&r), a.queued = get32(&r);
    int bad = r.bad;
    free(raw);
    struct slsk_reply *g = bad || !a.nfiles ? NULL : realloc(s->replies, (s->nreplies + 1) * sizeof *g);
    if (!g) {
        for (unsigned i = 0; i < a.nfiles; i++) s->text -= strlen(a.files[i].path) + 1, free(a.files[i].path);
        free(a.files);
        s->stats.dropped += bad || full;
        return;
    }
    s->replies = g, g[s->nreplies++] = a, s->nfiles += a.nfiles;
    s->stats.replies++, s->stats.dropped += full;
}

int slsk_search(struct slsk *s, const char *words) {
    s->now = now_ms();
    if (!s->logged_in || s->over || (s->t_search && s->now - s->t_search < SEARCH_GAP_MS)) return -1;
    replies_free(s);
    s->nasks = 0;
    s->t_search = s->now, s->search_token = s->next_token++;
    size_t m = msg_begin(&s->srv->out, 26);
    put32(&s->srv->out, s->search_token), putstr(&s->srv->out, words);
    msg_end(&s->srv->out, m);
    return 0;
}
static size_t dir_len(const char *path) {
    const char *b = strrchr(path, '\\');
    return b ? (size_t)(b - path) + 1 : 0;
}
static int better(const void *a, const void *b) {
    const struct slsk_folder *x = a, *y = b;
    if (x->reply->slot_free != y->reply->slot_free) return y->reply->slot_free - x->reply->slot_free;
    if (x->reply->queued != y->reply->queued) return x->reply->queued < y->reply->queued ? -1 : 1;
    if (x->reply->speed != y->reply->speed) return x->reply->speed > y->reply->speed ? -1 : 1;
    if (x->reply != y->reply) return x->reply < y->reply ? -1 : 1;
    return x->first < y->first ? -1 : x->first > y->first;
}
unsigned slsk_search_end(struct slsk *s, const struct slsk_folder **folders) {
    unsigned n = 0;
    s->search_token = 0;
    free(s->folders);
    s->folders = s->nfiles ? malloc(s->nfiles * sizeof *s->folders) : NULL;
    for (unsigned i = 0; i < s->nreplies && s->folders; i++) {
        const struct slsk_reply *r = &s->replies[i];
        for (unsigned j = 0; j < r->nfiles; j++) {
            size_t len = dir_len(r->files[j].path);
            struct slsk_folder *f = j ? &s->folders[n - 1] : NULL;
            if (f && f->dirlen == len && !memcmp(r->files[j].path, r->files[f->first].path, len))
                f->n++;
            else
                s->folders[n++] = (struct slsk_folder){r, j, 1, len};
        }
    }
    if (n) qsort(s->folders, n, sizeof *s->folders, better);
    *folders = s->folders;
    return n;
}

/* ---- messages from users ---- */

static void refuse(struct conn *c, const char *path) {
    size_t m = msg_begin(&c->out, 50);
    putstr(&c->out, path), putstr(&c->out, "File not shared.");
    msg_end(&c->out, m);
}
static void peer_msg(struct slsk *s, struct conn *c, uint32_t code, struct rd r) {
    struct buf *b = &c->out;
    size_t m;
    if (code == 9) {
        c->answered = 1;
        search_answer(s, r.p, r.n);
    } else if (code == 37) {
        folder_list(s, c, r.p, r.n);
    } else if (code == 4) { /* what do you share: an empty list */
        static const uint8_t NONE[23] = {0x78, 1,        1,  12, 0, 0xf3,
                                         0xff, [19] = 0, 12, 0,  1}; /* twelve zero bytes as zlib data: no folders */
        m = msg_begin(b, 5), put(b, NONE, sizeof NONE), msg_end(b, m);
    } else if (code == 15) { /* who are you */
        m = msg_begin(b, 16);
        putstr(b, "Experimental download client on a portable music player. Shares nothing yet.");
        put8(b, 0), put32(b, 0), put32(b, 0), put8(b, 0), put32(b, 0);
        msg_end(b, m);
    } else if (code == 40) {
        uint32_t dir = get32(&r), token = get32(&r);
        char *path = getdup(&r, 4096);
        uint64_t size = dir == 1 ? get64(&r) : 0;
        if (path && !r.bad) {
            struct slsk_dl *d = dir == 1 ? dl_find(s, c->user, path) : NULL;
            int ok = d && d->size && d->state <= DL_READY;
            m = msg_begin(b, 41);
            put32(b, token), put8(b, (unsigned)ok);
            if (!ok) putstr(b, dir != 1 ? "File not shared." : d && d->state == DL_DONE ? "Complete" : "Cancelled");
            msg_end(b, m);
            if (ok) {
                if (size && size != d->size)
                    unlink(d->part), d->size = size; /* another file by now: what we have does not fit it */
                d->token = token, d->t_retry = 0;
                dl_state(s, d, DL_READY);
            }
        }
        free(path);
    } else if (code == 43 || code == 51) {
        char *path = getdup(&r, 4096);
        if (path) refuse(c, path);
        free(path);
    } else if (code == 44 || code == 46 || code == 50) {
        char *path = getdup(&r, 4096), why[80] = "", shown[96], text[96];
        struct slsk_dl *d = path ? dl_find(s, c->user, path) : NULL;
        free(path);
        if (!d || (d->state != DL_QUEUED && d->state != DL_READY)) return;
        if (code == 44) {
            uint32_t place = get32(&r);
            if (!r.bad && place != d->place) d->place = place, emit(s, SLSK_DOWNLOAD, NULL, d);
        } else if (code == 46) {
            dl_retry(s, d, "the other user's upload failed");
        } else {
            getfix(&r, why, sizeof why);
            slsk_clean(shown, sizeof shown, why);
            snprintf(text, sizeof text, "refused: %.80s", shown[0] ? shown : "no reason given");
            dl_fail(s, d, text);
        }
    }
}
static void conn_open(struct slsk *s, struct conn *c) {
    c->t = s->now;
    if (c->type == 'F') {
        c->st = S_TOKEN;
        return;
    }
    c->st = S_OPEN;
    for (int i = 0; i < MAX_WANTS; i++)
        if (s->wants[i].used && !strcmp(s->wants[i].user, c->user)) s->wants[i].used = 0;
    dl_queue_all(s, c);
}
static void peer_init(struct slsk *s, struct conn *c, struct rd r) {
    unsigned code = get8(&r);
    if (code == 0) {
        uint32_t token = get32(&r);
        for (int i = 0; i < MAX_WANTS && !r.bad; i++) {
            struct want *w = &s->wants[i];
            if (!w->used || w->token != token) continue;
            memcpy(c->user, w->user, sizeof c->user), c->type = 'P';
            for (unsigned j = 0; j < s->nconn; j++) /* our own attempt is not needed any more */
                if (s->conns[j]->st == S_CONNECTING && !s->conns[j]->asked && !strcmp(s->conns[j]->user, w->user))
                    s->conns[j]->dead = 1;
            s->stats.direct_in++;
            conn_open(s, c);
            return;
        }
    } else if (code == 1) {
        char type[8];
        getfix(&r, c->user, sizeof c->user), getfix(&r, type, sizeof type);
        if (!r.bad && c->user[0] && (!strcmp(type, "P") || !strcmp(type, "F"))) {
            c->type = type[0];
            s->stats.direct_in++;
            conn_open(s, c);
            return;
        }
    }
    c->dead = 1;
}

/* ---- messages from the server ---- */

static void server_msg(struct slsk *s, uint32_t code, struct rd r) {
    struct buf *b = &s->srv->out;
    char user[SLSK_USER_MAX], text[1024], shown[1024], type[8];
    size_t m;
    if (code == 1 && !s->logged_in) {
        int ok = get8(&r) != 0;
        getfix(&r, text, sizeof text);
        slsk_clean(shown, sizeof shown, text);
        if (!ok) {
            finish(s, SLSK_LOGIN_FAILED, shown[0] ? shown : "no reason given");
            return;
        }
        s->logged_in = 1;
        m = msg_begin(b, 2), put32(b, (uint32_t)s->cfg.listen_port), msg_end(b, m);
        m = msg_begin(b, 28), put32(b, 2), msg_end(b, m); /* online */
        m = msg_begin(b, 35), put32(b, 0), put32(b, 0), msg_end(b, m); /* shares: none, and we say so */
        m = msg_begin(b, 71), put8(b, 0), msg_end(b, m); /* no parent wanted: we do not pass on others' searches */
        s->t_ping = s->now;
        emit(s, SLSK_LOGGED_IN, shown, NULL);
    } else if (code == 3) {
        getfix(&r, user, sizeof user);
        uint32_t ip = get32(&r), port = get32(&r);
        for (int i = 0; i < MAX_WANTS && !r.bad; i++) {
            struct want *w = &s->wants[i];
            if (!w->used || strcmp(w->user, user)) continue;
            if (!ip) {
                want_failed(s, w, "the user is offline");
                return;
            }
            struct conn *c = dial(s, ip, port);
            if (c)
                memcpy(c->user, user, sizeof c->user), c->type = 'P';
            else
                w->direct_failed = 1;
        }
    } else if (code == 18) {
        struct ask a = {.t = s->now};
        getfix(&r, a.user, sizeof a.user), getfix(&r, type, sizeof type);
        a.type = type[0], a.ip = get32(&r), a.port = get32(&r), a.token = get32(&r);
        if (r.bad || (strcmp(type, "P") && strcmp(type, "F"))) return;
        s->stats.asked++;
        if (s->nasks == MAX_ASKS) {
            s->stats.skipped++;
            return;
        }
        s->asks[s->nasks++] = a;
        if (a.type == 'F')
            memmove(s->asks + 1, s->asks, (s->nasks - 1) * sizeof a),
                s->asks[0] = a; /* a file we wait for goes first */
    } else if (code == 22) {
        uint32_t id = get32(&r);
        get32(&r);
        getfix(&r, user, sizeof user);
        uint32_t n;
        const char *t = getstr(&r, &n);
        if (r.bad) return;
        m = msg_begin(b, 23), put32(b, id), msg_end(b, m);
        snprintf(text, sizeof text, "%s: %.*s", user, (int)(n < 900 ? n : 900), t);
        slsk_clean(shown, sizeof shown, text);
        emit(s, SLSK_MESSAGE, shown, NULL);
    } else if (code == 41) {
        finish(s, SLSK_DISCONNECTED, "this account logged in somewhere else");
    } else if (code == 66) {
        uint32_t n;
        const char *t = getstr(&r, &n);
        snprintf(text, sizeof text, "%.*s", (int)(n < 1000 ? n : 1000), t);
        slsk_clean(shown, sizeof shown, text);
        emit(s, SLSK_MESSAGE, shown, NULL);
    } else if (code == 1001) {
        uint32_t token = get32(&r);
        for (int i = 0; i < MAX_WANTS && !r.bad; i++)
            if (s->wants[i].used && s->wants[i].token == token) s->wants[i].indirect_failed = 1;
    }
}

/* ---- the loop ---- */

static void conn_input(struct slsk *s, struct conn *c) {
    while (!c->dead && !s->over) {
        if (c->skip) {
            size_t n = c->skip < c->in.n ? c->skip : c->in.n;
            drop(&c->in, n), c->skip -= n;
            if (c->skip) return;
        }
        if (c->st == S_DATA) {
            size_t n = c->in.n;
            c->in.n = 0;
            file_data(s, c, c->in.p, n);
            return;
        }
        if (c->in.n < 4) return;
        uint32_t len = le32(c->in.p);
        if (c->st == S_TOKEN) {
            drop(&c->in, 4);
            file_begin(s, c, len);
            continue;
        }
        size_t code_size = c->st == S_INIT ? 1 : 4, cap = c->server         ? SERVER_MSG_CAP
                                                          : c->st == S_INIT ? 1024
                                                                            : PEER_MSG_CAP;
        if (len < code_size || (len > cap && !c->server)) {
            c->dead = 1;
            return;
        }
        if (len > cap) {
            c->skip = (size_t)len + 4;
            continue;
        }
        if (c->in.n - 4 < len) return;
        struct buf msg = c->in; /* the handlers may add to c->out, never to c->in */
        struct rd r = {msg.p + 4, len, 0};
        if (c->st == S_INIT) {
            peer_init(s, c, r);
        } else {
            uint32_t code = get32(&r);
            if (c->server)
                server_msg(s, code, r);
            else
                peer_msg(s, c, code, r);
        }
        drop(&c->in, (size_t)len + 4);
    }
}
static void conn_readable(struct slsk *s, struct conn *c) {
    for (int i = 0; i < 8 && !c->dead && !s->over; i++) {
        ssize_t n = recv(c->fd, s->chunk, sizeof s->chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n <= 0) {
            c->dead = 1;
            return;
        }
        c->t = s->now;
        if (c->st == S_DATA && !c->in.n) {
            file_data(s, c, s->chunk, (size_t)n);
            continue;
        }
        put(&c->in, s->chunk, (size_t)n);
        size_t held = 0;
        for (unsigned j = 0; j < s->nconn; j++) held += s->conns[j]->server ? 0 : s->conns[j]->in.cap;
        if (c->in.bad || (!c->server && held > PEER_BUF_TOTAL))
            c->dead = 1;
        else
            conn_input(s, c);
    }
}
static void conn_connected(struct slsk *s, struct conn *c) {
    int err = 0;
    socklen_t n = sizeof err;
    if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &n) || err) {
        c->dead = 1;
        return;
    }
    size_t at = c->out.n;
    put32(&c->out, 0);
    if (c->asked) {
        s->stats.reached++;
        put8(&c->out, 0), put32(&c->out, c->token);
    } else {
        put8(&c->out, 1), putstr(&c->out, s->user), putstr(&c->out, "P"), put32(&c->out, 0);
    }
    msg_end(&c->out, at);
    conn_open(s, c);
}
static void conn_flush(struct conn *c) {
    if (c->out.bad) c->dead = 1;
    while (!c->dead && c->out.n) {
        ssize_t n = send(c->fd, c->out.p, c->out.n, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n < 0)
            c->dead = 1;
        else
            drop(&c->out, (size_t)n);
    }
}
static int has_downloads(const struct slsk *s, const char *user) {
    for (unsigned i = 0; i < s->ndl; i++)
        if (s->dls[i]->state < DL_DONE && !strcmp(s->dls[i]->user, user)) return 1;
    return 0;
}
static void timers(struct slsk *s) {
    for (unsigned i = 0; i < s->nconn; i++) {
        struct conn *c = s->conns[i];
        if (c->server) continue;
        int extra =
            c->type == 'P' && (c->asked || c->answered) && !has_downloads(s, c->user); /* here for a search only */
        uint64_t since = c->st == S_CONNECTING || c->st == S_INIT ? c->t0 : c->t, limit = STALL_MS;
        if (c->st == S_CONNECTING) limit = extra ? REPLY_CONNECT_MS : CONNECT_MS;
        if (c->st == S_INIT) limit = CONNECT_MS;
        if (c->st == S_OPEN) limit = !extra ? IDLE_MS : c->answered ? REPLY_IDLE_MS : REPLY_SILENT_MS;
        if (s->now - since > limit) c->dead = 1;
    }
    for (int i = 0; i < MAX_WANTS; i++) {
        struct want *w = &s->wants[i];
        if (w->used && ((w->direct_failed && w->indirect_failed) || s->now - w->t > WANT_MS))
            want_failed(s, w, "cannot reach the user");
    }
    for (unsigned i = 0; i < s->ndl; i++) {
        struct slsk_dl *d = s->dls[i];
        if (d->state == DL_CONNECTING && d->t_retry && s->now >= d->t_retry)
            dl_start(s, d);
        else if (d->state == DL_READY && s->now - d->t_state > STALL_MS)
            dl_retry(s, d, "the file connection never came");
        else if (d->state == DL_QUEUED && !d->size && s->now - d->t_state > LIST_MS)
            dl_fail(s, d, "the folder was not listed");
        else if (d->state == DL_QUEUED && s->now - d->t_place > 60000) {
            struct conn *c = peer_conn(s, d->user);
            d->t_place = s->now;
            if (!c) { /* they forget their queue when they restart: ask again now and then */
                if (s->now - d->t_state > REQUEUE_MS) dl_state(s, d, DL_CONNECTING), dl_start(s, d);
                continue;
            }
            size_t m = msg_begin(&c->out, 51);
            putstr(&c->out, d->path);
            msg_end(&c->out, m);
        }
    }
    unsigned busy = 0, left = 0;
    for (unsigned i = 0; i < s->nconn; i++) busy += s->conns[i]->asked && s->conns[i]->type == 'P';
    for (unsigned i = 0; i < s->nasks; i++) {
        struct ask *a = &s->asks[i];
        int extra = a->type == 'P' && !has_downloads(s, a->user);
        if (extra && !s->search_token) continue; /* the search is over */
        if (s->now - a->t > ASK_MS) {
            s->stats.skipped++;
            continue;
        }
        if (s->nconn >= MAX_CONN - 8 || (extra && busy >= MAX_REPLY_CONN)) {
            s->asks[left++] = *a;
            continue;
        }
        struct conn *c = dial(s, a->ip, a->port);
        if (!c) {
            s->stats.unreached++;
            send_cant_connect(s, a->token, a->user);
            continue;
        }
        memcpy(c->user, a->user, sizeof c->user), c->type = a->type, c->token = a->token, c->asked = 1;
        busy += a->type == 'P';
    }
    s->nasks = left;
    if (s->logged_in && s->now - s->t_ping > 120000) {
        size_t m = msg_begin(&s->srv->out, 32);
        msg_end(&s->srv->out, m);
        s->t_ping = s->now;
    }
}
static void conn_free(struct conn *c) { close(c->fd), buf_free(&c->in), buf_free(&c->out), free(c); }
static void reap(struct slsk *s) {
    for (unsigned i = 0; i < s->nconn;) {
        struct conn *c = s->conns[i];
        if (!c->dead) {
            i++;
            continue;
        }
        if (c->server) {
            finish(s, s->logged_in ? SLSK_DISCONNECTED : SLSK_LOGIN_FAILED, "the server closed the connection");
            return;
        }
        if (c->st == S_CONNECTING && c->asked) s->stats.unreached++, send_cant_connect(s, c->token, c->user);
        if (c->st == S_CONNECTING && !c->asked)
            for (int j = 0; j < MAX_WANTS; j++)
                if (s->wants[j].used && !strcmp(s->wants[j].user, c->user)) s->wants[j].direct_failed = 1;
        struct slsk_dl *d = c->dl;
        memmove(s->conns + i, s->conns + i + 1, (--s->nconn - i) * sizeof *s->conns);
        if (d) d->conn = NULL, dl_retry(s, d, "the transfer broke off");
        conn_free(c);
    }
}

int slsk_step(struct slsk *s, int timeout_ms, int extra_fd) {
    struct pollfd p[MAX_CONN + 2];
    struct conn *who[MAX_CONN];
    if (s->over) return -1;
    s->now = now_ms();
    timers(s);
    unsigned n = s->nconn;
    for (unsigned i = 0; i < n; i++) {
        struct conn *c = who[i] = s->conns[i];
        p[i] = (struct pollfd){c->fd, (short)(c->st == S_CONNECTING ? POLLOUT : POLLIN | (c->out.n ? POLLOUT : 0)), 0};
    }
    p[n] = (struct pollfd){s->lfd, POLLIN, 0};
    p[n + 1] = (struct pollfd){extra_fd, POLLIN, 0}; /* poll passes over -1 */
    int rc = poll(p, n + 2, timeout_ms);
    s->now = now_ms();
    if (rc > 0) {
        for (unsigned i = 0; i < n && !s->over; i++) {
            if (who[i]->dead || !p[i].revents) continue;
            if (who[i]->st == S_CONNECTING)
                conn_connected(s, who[i]);
            else if (p[i].revents & (POLLIN | POLLHUP | POLLERR))
                conn_readable(s, who[i]);
        }
        for (int i = 0; i < 16 && p[n].revents; i++) {
            int fd = accept4(s->lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd < 0) break;
            conn_new(s, fd, S_INIT);
        }
    }
    for (unsigned i = 0; i < s->nconn; i++)
        if (s->conns[i]->st != S_CONNECTING) conn_flush(s->conns[i]);
    if (!s->over) reap(s);
    if (s->over) return -1;
    return rc > 0 && p[n + 1].revents;
}

struct slsk *slsk_open(const struct slsk_config *cfg, char *err, size_t errlen) {
    struct slsk *s = calloc(1, sizeof *s);
    struct addrinfo *ai = NULL;
    int fd = -1, one = 1, rc;
    if (!s) {
        snprintf(err, errlen, "no memory");
        return NULL;
    }
    s->cfg = *cfg, s->now = now_ms(), s->lfd = -1;
    s->next_token = (uint32_t)time(NULL) << 8 | 1;
    s->user = strdup(cfg->user), s->password = strdup(cfg->password), s->outdir = strdup(cfg->outdir);
    if (!s->user || !s->password || !s->outdir) {
        snprintf(err, errlen, "no memory");
        goto fail;
    }
    s->lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)cfg->listen_port)};
    if (s->lfd >= 0) setsockopt(s->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (s->lfd < 0 || bind(s->lfd, (struct sockaddr *)&sa, sizeof sa) || listen(s->lfd, 64)) {
        snprintf(err, errlen, "cannot listen on port %d: %s", cfg->listen_port, strerror(errno));
        goto fail;
    }
    char port[12];
    snprintf(port, sizeof port, "%d", cfg->port);
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    if ((rc = getaddrinfo(cfg->host, port, &hint, &ai))) {
        snprintf(err, errlen, "cannot find %s: %s", cfg->host, gai_strerror(rc));
        goto fail;
    }
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {15, 0}; /* bounds the connect */
    if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (fd < 0 || connect(fd, ai->ai_addr, ai->ai_addrlen) || fcntl(fd, F_SETFL, O_NONBLOCK)) {
        snprintf(err, errlen, "cannot connect to %s: %s", cfg->host, strerror(errno));
        goto fail;
    }
    freeaddrinfo(ai), ai = NULL;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    s->srv = conn_new(s, fd, S_OPEN), fd = -1;
    if (!s->srv) {
        snprintf(err, errlen, "no memory");
        goto fail;
    }
    s->srv->server = 1;
    struct buf k = {0}, *b = &s->srv->out;
    char sum[33] = "";
    put(&k, s->user, strlen(s->user)), put(&k, s->password, strlen(s->password));
    if (!k.bad) md5_hex(k.p ? k.p : (uint8_t *)"", k.n, sum);
    buf_free(&k);
    size_t m = msg_begin(b, 1);
    putstr(b, s->user), putstr(b, s->password), put32(b, VERSION_MAJOR), putstr(b, sum), put32(b, VERSION_MINOR);
    msg_end(b, m);
    return s;
fail:
    if (ai) freeaddrinfo(ai);
    if (fd >= 0) close(fd);
    slsk_close(s);
    return NULL;
}
void slsk_close(struct slsk *s) {
    if (!s) return;
    for (unsigned i = 0; i < s->ndl; i++) {
        struct slsk_dl *d = s->dls[i];
        if (d->file) fclose(d->file);
        free(d->path), free(d->dest), free(d->part), free(d);
    }
    for (unsigned i = 0; i < s->nconn; i++) conn_free(s->conns[i]);
    replies_free(s);
    if (s->lfd >= 0) close(s->lfd);
    free(s->user), free(s->password), free(s->outdir), free(s);
}
void slsk_forget(struct slsk *s, struct slsk_dl *d) {
    unsigned i = 0;
    while (i < s->ndl && s->dls[i] != d) i++;
    if (i == s->ndl) return;
    memmove(s->dls + i, s->dls + i + 1, (--s->ndl - i) * sizeof *s->dls);
    dl_detach(d);
    if (d->state != DL_DONE && d->part) {
        char *slash = strrchr(d->part, '/');
        unlink(d->part);
        *slash = 0, rmdir(d->part); /* its folder, when nothing else is in it */
    }
    free(d->path), free(d->dest), free(d->part), free(d);
}
struct slsk_dl *slsk_downloads(struct slsk *s, unsigned i) { return i < s->ndl ? s->dls[i] : NULL; }
const struct slsk_stats *slsk_stats(const struct slsk *s) { return &s->stats; }
