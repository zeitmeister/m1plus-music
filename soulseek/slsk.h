/* A small Soulseek client engine: login, search, download (docs/modules/soulseek.md).
 *
 * MIT licence (see LICENSE). Written from the Nicotine+ project's protocol description (doc/SLSKPROTOCOL.md); no code of it is used.
 *
 * One thread, one poll loop, no output of its own: the caller runs slsk_step and hears about changes through the event function. Needs POSIX sockets only.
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

struct slsk_folder { /* files first .. first + n - 1 of one user's answer: all in one folder */
    const struct slsk_reply *reply;
    unsigned first, n;
    size_t dirlen; /* bytes of the folder in their paths, the last '\\' included */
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
    int cover; /* the folder's cover picture: path ends in '\\' and size is 0 until the owner has listed the folder */
    int unreachable; /* DL_FAILED because no connection could be made */
    uint64_t t_state, t_place, t_retry; /* ms */
    uint64_t t_ms; /* how long the state before this one lasted: at DL_DONE the transfer */
    unsigned unsynced;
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
unsigned slsk_search_end(
    struct slsk *s,
    const struct slsk_folder **
        folders); /* takes no more answers: how many folders, the best to download from first; valid until the next slsk_search */

struct slsk_dl *slsk_get(struct slsk *s, const char *user, const char *path,
                         uint64_t size); /* NULL: the list is full or no memory */
struct slsk_dl *
slsk_get_cover(struct slsk *s, const char *user,
               const char *path); /* the cover in the folder of a song's path, as cover.jpg or .png beside it */
void slsk_forget(
    struct slsk *s,
    struct slsk_dl
        *d); /* ends a download and takes it off the list; an incomplete file is deleted. Not from the event function */
struct slsk_dl *slsk_downloads(struct slsk *s, unsigned i); /* NULL past the last */
const struct slsk_stats *slsk_stats(const struct slsk *s);

void slsk_safe_name(char *out, size_t cap, const char *in,
                    size_t n); /* a name from outside as one path component, for FAT too */
uint8_t *slsk_inflate(const uint8_t *in, size_t n, size_t cap,
                      size_t *out_n); /* NULL: not zlib data, or longer than cap */
void slsk_clean(char *out, size_t cap, const char *in); /* printable UTF-8: control and invalid bytes become '?' */
