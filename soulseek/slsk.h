/* A small Soulseek client engine: login, search, download (docs/modules/soulseek.md).
 *
 * MIT licence (see LICENSE). Written from the Nicotine+ project's protocol description (doc/SLSKPROTOCOL.md); no code of it is used.
 *
 * One thread, one poll loop, no output of its own: the caller runs slsk_step and hears about changes through the event function. Needs POSIX sockets and zlib only.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define SLSK_USER_MAX 64 /* a user name with its NUL (the server allows 30 characters) */
#define SLSK_MAX_FILES 4000 /* audio files kept of one search */
#define SLSK_MAX_USER_FILES 500 /* of them, from one user: nobody fills the list alone */
#define SLSK_MAX_TEXT 1048576u /* bytes of paths kept of one search */
#define SLSK_MAX_DL 256 /* downloads remembered in a session */

enum slsk_event {
    SLSK_LOGGED_IN, /* text: the server's greeting */
    SLSK_LOGIN_FAILED, /* text: the reason */
    SLSK_DISCONNECTED, /* text: why; the engine is finished */
    SLSK_MESSAGE, /* text: a message from the server or a user */
    SLSK_DOWNLOAD /* a download changed state; dl is set */
};

struct slsk_file {
    char *path; /* the owner's path, raw bytes, '\\' separators: sent back unchanged */
    uint64_t size;
    uint32_t kbps, secs, hz, bits; /* 0: not told */
};

struct slsk_reply { /* one user's answer to the search */
    char user[SLSK_USER_MAX];
    int slot_free;
    uint32_t speed, queued;
    struct slsk_file *files;
    unsigned nfiles;
};

enum slsk_state { DL_CONNECTING, DL_QUEUED, DL_READY, DL_ACTIVE, DL_DONE, DL_FAILED };

struct slsk_dl {
    char user[SLSK_USER_MAX];
    char *path; /* the owner's path */
    char *dest, *part; /* on our side: the finished file, and the file while it is incomplete */
    uint64_t size, have, start; /* start: bytes already there when this transfer began */
    enum slsk_state state;
    uint32_t token, place; /* place: in the owner's queue, 0 not told */
    int tries;
    char why[96]; /* DL_FAILED: the reason */
    int unreachable; /* DL_FAILED because no connection could be made */
    uint64_t t_state, t_place, t_retry; /* ms */
    void *file, *conn;
};

struct slsk_stats {
    unsigned direct_in; /* users who connected straight to us: only possible with an open port */
    unsigned asked, reached, unreached, skipped; /* users the server asked us to connect to */
    unsigned replies, dropped; /* search answers read; answers left out by the caps or malformed */
};

struct slsk_config {
    const char *host; /* the server */
    int port, listen_port;
    const char *user, *password, *outdir;
    int allow_private; /* tests: connect to loopback and private addresses too */
    void (*event)(void *ctx, enum slsk_event ev, const char *text, struct slsk_dl *dl);
    void *ctx;
};

struct slsk;

struct slsk *slsk_open(const struct slsk_config *cfg, char *err, size_t errlen); /* NULL: err says why */
void slsk_close(struct slsk *s);
int slsk_step(struct slsk *s, int timeout_ms, int extra_fd); /* 1: extra_fd is readable, 0: not, -1: disconnected */

int slsk_search(struct slsk *s,
                const char *words); /* drops the earlier results; -1: not logged in, or too soon after the last */
const struct slsk_reply *
slsk_search_end(struct slsk *s,
                unsigned *n); /* takes no more answers; the results stay valid until the next slsk_search */

struct slsk_dl *slsk_get(struct slsk *s, const char *user, const char *path,
                         uint64_t size); /* NULL: the list is full or no memory */
struct slsk_dl *slsk_downloads(struct slsk *s, unsigned i); /* NULL past the last */
const struct slsk_stats *slsk_stats(const struct slsk *s);

void slsk_clean(char *out, size_t cap, const char *in); /* printable UTF-8: control and invalid bytes become '?' */
