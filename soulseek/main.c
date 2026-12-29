/* The command-line front of the Soulseek engine, for trying it on a PC (docs/modules/soulseek.md).
 *
 * MIT licence (see LICENSE).
 */
#define _GNU_SOURCE
#include "slsk.h"
#include "tags.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define PAGE 20

static const struct slsk_folder *folders;
static unsigned nfolders, shown;
static int logged_in;
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig, stop = 1; }
static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static const char *base(const char *path) {
    const char *b = strrchr(path, '\\');
    return b ? b + 1 : path;
}
static void prompt(void) { printf("> "), fflush(stdout); }

static void on_event(void *ctx, enum slsk_event ev, const char *text, struct slsk_dl *d) {
    (void)ctx;
    char name[256];
    if (ev == SLSK_LOGGED_IN) logged_in = 1, printf("Logged in.\n");
    if (ev == SLSK_LOGIN_FAILED) printf("Login failed: %s\n", text);
    if (ev == SLSK_DISCONNECTED) printf("\nDisconnected: %s\n", text);
    if (ev == SLSK_MESSAGE) printf("\n[message] %s\n", text);
    if (ev != SLSK_DOWNLOAD) return;
    slsk_clean(name, sizeof name, d->cover ? "cover" : base(d->path));
    if (d->cover && (d->state == DL_CONNECTING || (d->state == DL_QUEUED && !d->place))) return;
    if (d->cover && d->state == DL_FAILED) {
        printf("  no cover: %s\n", d->why);
        return;
    }
    switch (d->state) {
    case DL_CONNECTING:
        printf("  %s: %s\n", name, d->tries ? "broke off, trying again" : "connecting");
        break;
    case DL_QUEUED:
        if (d->place)
            printf("  %s: number %u in the queue\n", name, d->place);
        else
            printf("  %s: waiting for the other user\n", name);
        break;
    case DL_READY:
        break;
    case DL_ACTIVE:
        printf("  %s: downloading%s\n", name, d->start ? " (continuing)" : "");
        break;
    case DL_DONE:
        printf("  %s: done -> %s\n", name, d->dest);
        break;
    case DL_FAILED:
        printf("  %s: FAILED, %s\n", name, d->why);
        break;
    }
    fflush(stdout);
}

static void quality(char *out, size_t cap, const struct slsk_file *f) {
    const char *dot = strrchr(f->path, '.');
    const char *ext = dot ? dot + 1 : ""; /* one of the engine's audio extensions: safe to print */
    if (f->bits && f->hz)
        snprintf(out, cap, "%.7s %u/%g", ext, f->bits, f->hz / 1000.0);
    else if (f->kbps)
        snprintf(out, cap, "%.7s %u kbps", ext, f->kbps);
    else
        snprintf(out, cap, "%.7s", ext);
}
static void list(void) {
    unsigned end = shown + PAGE < nfolders ? shown + PAGE : nfolders;
    for (; shown < end; shown++) {
        const struct slsk_folder *f = &folders[shown];
        const struct slsk_file *file = &f->reply->files[f->first];
        char dir[1100], name[400], user[80], q[40];
        size_t len = f->dirlen ? f->dirlen - 1 : 0;
        const char *d = file->path + len;
        for (int seps = 0; d > file->path && (d[-1] != '\\' || ++seps < 2);)
            d--; /* the last two folders say artist and album */
        snprintf(dir, sizeof dir, "%.*s", (int)(file->path + len - d), d);
        slsk_clean(name, sizeof name, dir), slsk_clean(user, sizeof user, f->reply->user);
        uint64_t size = 0;
        for (unsigned i = 0; i < f->n; i++) size += file[i].size;
        quality(q, sizeof q, file);
        char wait[40] = "free";
        if (!f->reply->slot_free) snprintf(wait, sizeof wait, "queue %u", f->reply->queued);
        printf("%3u  %s\n     %u file%s, %.1f MB, %s, %s, from %s\n", shown + 1, name[0] ? name : "(no folder)", f->n,
               f->n == 1 ? "" : "s", (double)size / 1e6, q, wait, user);
    }
    if (shown < nfolders) printf("%u more folders: type 'more'\n", nfolders - shown);
}
static const struct slsk_folder *pick(const char *arg, unsigned *file) {
    unsigned n = 0;
    *file = 0;
    char extra;
    int got = sscanf(arg, "%u.%u%c", &n, file, &extra);
    if (got < 1 || got > 2 || !n || n > nfolders || (got == 2 && !*file) || *file > folders[n - 1].n) {
        printf("No such number. Use a folder number from the list, like 3, or one file of it, like 3.1\n");
        return NULL;
    }
    return &folders[n - 1];
}
static void show(const char *arg) {
    unsigned one;
    const struct slsk_folder *f = pick(arg, &one);
    if (!f) return;
    for (unsigned i = 0; i < f->n; i++) {
        const struct slsk_file *file = &f->reply->files[f->first + i];
        char name[400], q[40];
        slsk_clean(name, sizeof name, base(file->path));
        quality(q, sizeof q, file);
        printf("%s.%u  %s  (%.1f MB, %s, %u:%02u)\n", arg, i + 1, name, (double)file->size / 1e6, q, file->secs / 60,
               file->secs % 60);
    }
}
/* Sorting (-m): when every file of a "get" is finished, its albums go to the library; one whose artist is not clear waits for the user's "artist N". */
struct batch {
    struct batch *next;
    unsigned n;
    struct slsk_dl *d[];
};
static struct batch *batches;
static struct slsk_album *ask[16];
static unsigned nask;
static const char *library;

static void say(void *ctx, const char *text) { (void)ctx, printf("  %s\n", text); }
static void ask_artist(void) {
    if (!nask) return;
    char name[TAG_MAX];
    slsk_clean(name, sizeof name, ask[0]->album);
    printf("Which artist folder for \"%s\"?\n", name);
    for (unsigned i = 0; i < ask[0]->nchoices; i++) printf("  artist %u   %s\n", i + 1, ask[0]->choices[i]);
}
static void answer_artist(const char *arg) {
    int n = atoi(arg);
    if (!nask || n < 1 || (unsigned)n > ask[0]->nchoices) {
        printf(nask ? "No such number.\n" : "Nothing to choose.\n");
        return;
    }
    slsk_place(library, ask[0], ask[0]->choices[n - 1], say, NULL);
    free(ask[0]);
    memmove(ask, ask + 1, --nask * sizeof *ask);
    ask_artist();
}
static void sort_finished(void) {
    for (struct batch **p = &batches; *p;) {
        struct batch *b = *p;
        const char *files[SLSK_MAX_DL];
        unsigned n = 0, open = 0;
        for (unsigned i = 0; i < b->n; i++) {
            open += b->d[i]->state < DL_DONE;
            if (b->d[i]->state == DL_DONE && !access(b->d[i]->dest, F_OK)) files[n++] = b->d[i]->dest;
        }
        if (open) {
            p = &b->next;
            continue;
        }
        *p = b->next, free(b);
        struct slsk_album *a;
        unsigned na = slsk_albums(files, n, &a);
        for (unsigned i = 0; i < na; i++) {
            struct slsk_album *keep;
            if (a[i].artist[0] || !a[i].album[0] || !a[i].nchoices || nask == 16 || !(keep = malloc(sizeof *keep))) {
                slsk_place(library, &a[i], a[i].artist, say, NULL);
                continue;
            }
            *keep = a[i], ask[nask++] = keep;
            if (nask == 1) ask_artist();
        }
        free(a);
    }
}
static void get(struct slsk *s, const char *arg) {
    unsigned one;
    const struct slsk_folder *f = pick(arg, &one);
    if (!f) return;
    struct batch *b = library ? malloc(sizeof *b + (f->n + 1) * sizeof *b->d) : NULL;
    if (b) b->n = 0, b->next = batches, batches = b;
    for (unsigned i = one ? one - 1 : 0; i < (one ? one : f->n); i++) {
        const struct slsk_file *file = &f->reply->files[f->first + i];
        struct slsk_dl *d = slsk_get(s, f->reply->user, file->path, file->size);
        if (d && b && b->n < SLSK_MAX_DL) b->d[b->n++] = d;
        if (!d) printf("The download list is full (%d).\n", SLSK_MAX_DL);
    }
    struct slsk_dl *d = slsk_get_cover(s, f->reply->user, f->reply->files[f->first].path);
    if (d && b) b->d[b->n++] = d;
}
static int busy(struct slsk *s) {
    struct slsk_dl *d;
    for (unsigned i = 0; (d = slsk_downloads(s, i)); i++)
        if (d->state < DL_DONE) return 1;
    return 0;
}
static void downloads(struct slsk *s) {
    static const char *const WORD[] = {"connecting", "waiting", "starting", "downloading", "done", "failed"};
    struct slsk_dl *d;
    for (unsigned i = 0; (d = slsk_downloads(s, i)); i++) {
        char name[256];
        slsk_clean(name, sizeof name, d->cover ? "cover" : base(d->path));
        printf("  %-11s %3.0f%%  %s %s\n", WORD[d->state], d->size ? 100.0 * (double)d->have / (double)d->size : 0.0,
               name, d->state == DL_FAILED ? d->why : "");
    }
}
static void stats(struct slsk *s) {
    const struct slsk_stats *t = slsk_stats(s);
    unsigned tried = t->reached + t->unreached, done = 0, unreachable = 0, other = 0;
    struct slsk_dl *d;
    for (unsigned i = 0; (d = slsk_downloads(s, i)); i++) {
        if (d->cover) continue;
        done += d->state == DL_DONE;
        if (d->state == DL_FAILED) d->unreachable ? unreachable++ : other++;
    }
    printf("Port open from outside:  %s (%u users connected to us)\n", t->direct_in ? "yes" : "no sign of it",
           t->direct_in);
    printf("Users we connected to:   %u of %u", t->reached, tried);
    if (tried) printf(" (%u%% lost)", 100 * t->unreached / tried);
    printf("\nNot tried in time:       %u\n", t->skipped);
    printf("Search answers:          %u kept, %u cut short or broken\n", t->replies, t->dropped);
    printf("Downloads:               %u done, %u user not reachable, %u failed otherwise\n", done, unreachable, other);
}
static void help(void) {
    printf("  search WORDS   search (takes about 15 seconds)\n"
           "  more           next folders\n"
           "  show 3         the files in folder 3\n"
           "  get 3          download folder 3;  get 3.1  only its first file\n"
           "  artist 2       choose the artist folder, when asked (with -m)\n"
           "  dl             downloads\n"
           "  stats          how many users could be reached\n"
           "  quit\n");
}

static int read_line(const char *label, char *out, size_t cap, int secret) {
    struct termios old, quiet;
    int tty = secret && !tcgetattr(STDIN_FILENO, &old);
    printf("%s", label), fflush(stdout);
    if (tty) quiet = old, quiet.c_lflag &= ~(tcflag_t)ECHO, tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
    size_t n = 0;
    char c;
    ssize_t got;
    while ((got = read(STDIN_FILENO, &c, 1)) == 1 &&
           c != '\n') /* unbuffered: the commands after it are read with read() too */
        if (n + 1 < cap) out[n++] = c;
    out[n] = 0;
    if (tty) tcsetattr(STDIN_FILENO, TCSAFLUSH, &old), printf("\n");
    return got == 1 && n ? 0 : -1;
}
static int number(const char *s, int lo, int hi) {
    char *end;
    long v = strtol(s, &end, 10);
    if (!*s || *end || v < lo || v > hi) {
        fprintf(stderr, "bad number: %s\n", s);
        exit(2);
    }
    return (int)v;
}

int main(int argc, char **argv) {
    struct slsk_config cfg = {
        .host = "server.slsknet.org", .port = 2242, .listen_port = 2234, .outdir = "out/soulseek", .event = on_event};
    double window = 15, search_end = 0;
    int opt;
    setvbuf(stdout, NULL, _IOLBF, 0);
    while ((opt = getopt(argc, argv, "o:m:l:s:p:w:Th")) != -1) {
        if (opt == 'o')
            cfg.outdir = optarg;
        else if (opt == 'm')
            library = optarg;
        else if (opt == 'l')
            cfg.listen_port = number(optarg, 1, 65535);
        else if (opt == 's')
            cfg.host = optarg;
        else if (opt == 'p')
            cfg.port = number(optarg, 1, 65535);
        else if (opt == 'w')
            window = number(optarg, 1, 120);
        else if (opt == 'T')
            cfg.allow_private = 1;
        else {
            printf("usage: slsk [-o FOLDER] [-m MUSIC_LIBRARY (sort into ARTIST/ALBUM)] [-l LISTEN_PORT] [-w "
                   "SEARCH_SECONDS] [-s SERVER] [-p SERVER_PORT] [-T "
                   "(tests: allow local addresses)]\n");
            return opt == 'h' ? 0 : 2;
        }
    }
    struct sigaction sa = {.sa_handler = on_signal};
    char user[SLSK_USER_MAX], password[128], err[256], line[512];
    printf("A name that is not taken yet becomes a new account. The password is sent unencrypted: use one you use "
           "nowhere else.\n");
    if (read_line("Soulseek user: ", user, sizeof user, 0) || read_line("Password: ", password, sizeof password, 1))
        return 1;
    sigaction(SIGINT, &sa, NULL), sigaction(SIGTERM, &sa, NULL);
    cfg.user = user, cfg.password = password;
    struct slsk *s = slsk_open(&cfg, err, sizeof err);
    memset(password, 0, sizeof password);
    if (!s) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    size_t have = 0;
    int eof = 0, ready, was_in = 0, failed = 0;
    double start = seconds();
    while (!stop) {
        ready = slsk_step(s, 250, logged_in && !search_end && !eof ? STDIN_FILENO : -1);
        if (ready < 0) {
            failed = 1;
            break;
        }
        if (!logged_in && seconds() - start > 30) {
            printf("Login failed: no answer from the server\n");
            failed = 1;
            break;
        }
        if (logged_in && !was_in) was_in = 1, help(), prompt();
        if (search_end && seconds() >= search_end) {
            search_end = 0;
            nfolders = slsk_search_end(s, &folders), shown = 0;
            printf("%u folders\n", nfolders);
            list(), prompt();
        }
        sort_finished();
        if (eof && !search_end && !busy(s)) break;
        if (ready > 0) {
            ssize_t n =
                read(STDIN_FILENO, line + have, 1); /* a byte at a time: a search holds back the lines after it */
            if (n <= 0) {
                eof = 1;
                continue;
            }
            if (line[have] != '\n') {
                if (have + 2 < sizeof line) have++;
                continue;
            }
            line[have] = 0, have = 0;
            char *arg = strchr(line, ' ');
            if (arg) *arg++ = 0;
            while (arg && *arg == ' ') arg++;
            if (!strcmp(line, "quit"))
                break;
            else if (!strcmp(line, "search") && arg && *arg) {
                nfolders = shown = 0; /* they point into the old results */
                if (slsk_search(s, arg))
                    printf("Wait a few seconds between searches.\n");
                else
                    search_end = seconds() + window, printf("Searching...\n"), fflush(stdout);
            } else if (!strcmp(line, "more"))
                list();
            else if (!strcmp(line, "show") && arg)
                show(arg);
            else if (!strcmp(line, "get") && arg)
                get(s, arg);
            else if (!strcmp(line, "artist") && arg)
                answer_artist(arg);
            else if (!strcmp(line, "dl"))
                downloads(s);
            else if (!strcmp(line, "stats"))
                stats(s);
            else if (line[0])
                help();
            if (!search_end) prompt();
        }
    }
    printf("\n");
    if (was_in) stats(s);
    while (nask) free(ask[--nask]);
    while (batches) {
        struct batch *b = batches;
        batches = b->next, free(b);
    }
    slsk_close(s);
    return failed;
}
