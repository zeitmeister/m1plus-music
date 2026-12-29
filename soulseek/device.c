/* The player's test program: one unattended session from a file on the card, with a log (docs/modules/soulseek.md "On the player").
 *
 * MIT licence (see LICENSE).
 *
 * Settings > Developer starts it as a process of its own (patch/soulseek.c), so nothing it does can take the player's own program down. It gives way to the player: lowest useful priority, and
 * the first to go when memory runs out. It leaves by itself when the downloads are finished, at the latest after LIMIT_S.
 */
#define _GNU_SOURCE
#include "slsk.h"
#include "tags.h"

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PIDFILE "/run/m1plus-slsk.pid" /* patch/soulseek.c looks here */
#define MAX_SEARCHES 8
#define WINDOW_S 15
#define LIMIT_S 3600
#define REPORT_S 30
#define CHOICES 3 /* folders tried for a search before giving up on it */

static struct {
    char user[SLSK_USER_MAX], password[128], format[8], server[128], library[200], search[MAX_SEARCHES][200];
    int searches, files, port, listen, local;
} conf = {.server = "server.slsknet.org", .library = "/mnt/mmc/music", .files = 3, .port = 2242, .listen = 2234};

static const char *log_path;
static double t_start;
static int logged_in, log_failed;
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig, stop = 1; }
static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
/* Opened for each line: the log is complete whenever the card is pulled, and it is no open file on the card in between. */
__attribute__((format(printf, 1, 2))) static void note(const char *fmt, ...) {
    FILE *f = fopen(log_path, "a");
    if (!f) {
        log_failed++;
        return;
    }
    log_failed = 0;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "%7.1f  ", seconds() - t_start);
    vfprintf(f, fmt, ap), fputc('\n', f);
    va_end(ap);
    fclose(f);
}

static void copy(char *out, size_t cap, const char *in) { snprintf(out, cap, "%s", in); }
static int read_conf(const char *path) {
    char line[256];
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *k = line;
        if (!strncmp(k, "\xef\xbb\xbf", 3)) k += 3; /* a Windows editor's mark */
        k[strcspn(k, "\r\n")] = 0;
        char *v = strchr(k, '=');
        if (*k == '#' || !v) continue;
        *v++ = 0;
        if (!strcmp(k, "user"))
            copy(conf.user, sizeof conf.user, v);
        else if (!strcmp(k, "password"))
            copy(conf.password, sizeof conf.password, v);
        else if (!strcmp(k, "format"))
            copy(conf.format, sizeof conf.format, v);
        else if (!strcmp(k, "library"))
            copy(conf.library, sizeof conf.library, v);
        else if (!strcmp(k, "files"))
            conf.files = atoi(v);
        else if (!strcmp(k, "server"))
            copy(conf.server, sizeof conf.server, v);
        else if (!strcmp(k, "port"))
            conf.port = atoi(v);
        else if (!strcmp(k, "listen"))
            conf.listen = atoi(v);
        else if (!strcmp(k, "local"))
            conf.local = atoi(v);
        else if (!strcmp(k, "search") && *v && conf.searches < MAX_SEARCHES)
            copy(conf.search[conf.searches++], sizeof conf.search[0], v);
    }
    fclose(f);
    return 0;
}

static long field(const char *path, const char *name) { /* the number after name in a /proc file, -1 without it */
    char line[256];
    long v = -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    while (v < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, name, strlen(name))) v = strtol(line + strlen(name), NULL, 10);
    fclose(f);
    return v;
}
static void put_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (f) fputs(text, f), fclose(f);
}
static void report(struct slsk *s) {
    static uint64_t last_bytes;
    static double last_t, last_cpu;
    uint64_t bytes = 0;
    unsigned active = 0, waiting = 0;
    struct slsk_dl *d;
    for (unsigned i = 0; (d = slsk_downloads(s, i)); i++) {
        bytes += d->have > d->start ? d->have - d->start : 0;
        active += d->state == DL_ACTIVE, waiting += d->state < DL_ACTIVE;
    }
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    double t = seconds(), cpu = (double)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) +
                                (double)(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
    double span = last_t > 0 ? t - last_t : t - t_start;
    note("status: %u downloading, %u waiting, %.0f KB/s | memory: this %ld KB (most %ld), player free %ld KB | cpu "
         "%.0f%% | battery %ld%%",
         active, waiting, bytes >= last_bytes && span > 0 ? (double)(bytes - last_bytes) / 1000 / span : 0.0,
         field("/proc/self/status", "VmRSS:"), field("/proc/self/status", "VmHWM:"),
         field("/proc/meminfo", "MemAvailable:"), span > 0 ? 100 * (cpu - last_cpu) / span : 0.0,
         field("/sys/class/power_supply/battery/capacity", ""));
    last_bytes = bytes, last_t = t, last_cpu = cpu;
}

static void on_event(void *ctx, enum slsk_event ev, const char *text, struct slsk_dl *d) {
    (void)ctx;
    char name[256];
    if (ev == SLSK_LOGGED_IN) logged_in = 1, note("logged in");
    if (ev == SLSK_LOGIN_FAILED) note("login failed: %s", text);
    if (ev == SLSK_DISCONNECTED) note("disconnected: %s", text);
    if (ev == SLSK_MESSAGE) note("message: %s", text);
    if (ev != SLSK_DOWNLOAD) return;
    const char *b = strrchr(d->path, '\\');
    slsk_clean(name, sizeof name, d->cover ? "cover" : b ? b + 1 : d->path);
    double took = (double)d->t_ms / 1000;
    if (d->state == DL_CONNECTING) note("%s: %s", name, d->tries ? "broke off, trying again" : "connecting");
    if (d->state == DL_QUEUED && d->place) note("%s: number %u in the queue", name, d->place);
    if (d->state == DL_ACTIVE) note("%s: downloading, %.1f MB", name, (double)(d->size - d->start) / 1e6);
    if (d->state == DL_DONE)
        note("%s: done, %.1f s, %.0f KB/s", name, took, took > 0 ? (double)(d->size - d->start) / 1000 / took : 0.0);
    if (d->state == DL_FAILED) note("%s: failed, %s", name, d->why);
}
static int suits(const struct slsk_folder *f) {
    const char *dot = strrchr(f->reply->files[f->first].path, '.');
    return !conf.format[0] || (dot && !strcasecmp(dot + 1, conf.format));
}

/* The downloads of one search: 1 while any is unfinished, 0 when one arrived, -1 when all failed. */
static int outcome(struct slsk *s, unsigned from) {
    struct slsk_dl *d;
    int r = -1;
    for (unsigned i = from; (d = slsk_downloads(s, i)); i++) {
        if (d->state < DL_DONE) return 1;
        if (d->state == DL_DONE && !d->cover) r = 0;
    }
    return r;
}
static void say(void *ctx, const char *text) { (void)ctx, note("%s", text); }
/* The finished files of one search into the library. Nobody can be asked here: an album whose artist is not clear stays where it is. */
static void sort(struct slsk *s, unsigned from) {
    const char *files[SLSK_MAX_DL];
    struct slsk_album *a;
    struct slsk_dl *d;
    unsigned n = 0;
    for (unsigned i = from; (d = slsk_downloads(s, i)); i++)
        if (d->state == DL_DONE && !access(d->dest, F_OK)) files[n++] = d->dest;
    unsigned na = conf.library[0] ? slsk_albums(files, n, &a) : 0;
    for (unsigned i = 0; i < na; i++) {
        slsk_place(conf.library, &a[i], a[i].artist, say, NULL);
        for (unsigned j = 0; j < a[i].nchoices && !a[i].artist[0]; j++) note("  could be: %s", a[i].choices[j]);
    }
    if (conf.library[0]) free(a);
}
static unsigned ndownloads(struct slsk *s) {
    unsigned n = 0;
    while (slsk_downloads(s, n)) n++;
    return n;
}

int main(int argc, char **argv) {
    const char *conf_path = argc > 1 ? argv[1] : "/mnt/mmc/soulseek.txt",
               *outdir = argc > 3 ? argv[3] : "/mnt/mmc/Soulseek";
    const char *pidfile = argc > 4 ? argv[4] : PIDFILE;
    char err[256], pid[16];
    log_path = argc > 2 ? argv[2] : "/mnt/mmc/soulseek-log.txt";
    for (int fd = 3; fd < 1024; fd++) close(fd); /* the player's own files and sound device, inherited from it */
    setsid();
    nice(10);
    put_file("/proc/self/oom_score_adj", "1000");
    signal(SIGHUP, SIG_IGN), signal(SIGPIPE, SIG_IGN), signal(SIGTERM, on_signal), signal(SIGINT, on_signal);
    snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    put_file(pidfile, pid);
    t_start = seconds();
    int rc = 1;
    struct slsk *s = NULL;
    note("---- start ----");
    if (read_conf(conf_path) || !conf.user[0] || !conf.password[0] || !conf.searches) {
        note("needs a file soulseek.txt on the card with the lines user=, password= and search=");
        goto out;
    }
    if (conf.files < 1) conf.files = 1;
    struct slsk_config cfg = {.host = conf.server,
                              .port = conf.port,
                              .listen_port = conf.listen,
                              .user = conf.user,
                              .password = conf.password,
                              .outdir = outdir,
                              .allow_private = conf.local,
                              .event = on_event};
    s = slsk_open(&cfg, err, sizeof err);
    memset(conf.password, 0, sizeof conf.password);
    if (!s) {
        note("%s", err);
        goto out;
    }
    double window = conf.local ? 3 : WINDOW_S, search_end = 0, next = 0, t_report = seconds() + REPORT_S;
    int at = -1, tried = 0, running = 0;
    unsigned nf = 0, pick = 0, from = 0;
    const struct slsk_folder *folders = NULL;
    while (!stop && log_failed < 5) {
        if (slsk_step(s, 250, -1) < 0) goto out;
        double t = seconds();
        if (t - t_start > LIMIT_S || (!logged_in && t - t_start > 30)) {
            note(logged_in ? "the time is up" : "login failed: no answer from the server");
            goto out;
        }
        if (t >= t_report) report(s), t_report = t + REPORT_S;
        if (!logged_in) continue;
        if (search_end) {
            if (t < search_end) continue;
            search_end = 0, pick = 0, tried = 0;
            nf = slsk_search_end(s, &folders);
            const struct slsk_stats *st = slsk_stats(s);
            note("%u folders | users reached so far %u of %u, not tried %u, connected to us %u, answers %u", nf,
                 st->reached, st->reached + st->unreached, st->skipped, st->direct_in, st->replies);
        }
        if (running) {
            int o = outcome(s, from);
            if (o > 0) continue;
            running = 0;
            if (o == 0) sort(s, from), nf = 0; /* this search has its music */
        }
        while (pick < nf && !suits(&folders[pick])) pick++;
        if (pick < nf && tried < CHOICES) {
            const struct slsk_folder *f = &folders[pick++];
            const struct slsk_file *file = &f->reply->files[f->first];
            char name[300], user[80], dir[300];
            snprintf(dir, sizeof dir, "%.*s", (int)(f->dirlen < 299 ? f->dirlen : 299), file->path);
            slsk_clean(name, sizeof name, dir), slsk_clean(user, sizeof user, f->reply->user);
            note("taking %u of %u files from %s: %s", f->n < (unsigned)conf.files ? f->n : (unsigned)conf.files, f->n,
                 user, name);
            from = ndownloads(s), tried++, running = 1;
            for (unsigned i = 0; i < f->n && i < (unsigned)conf.files; i++)
                slsk_get(s, f->reply->user, file[i].path, file[i].size);
            slsk_get_cover(s, f->reply->user, file->path);
            continue;
        }
        if (t < next) continue;
        if (++at == conf.searches) break;
        note("search: %s", conf.search[at]);
        nf = 0, next = t + 6; /* the engine wants a pause between searches */
        if (slsk_search(s, conf.search[at]))
            note("the search was refused");
        else
            search_end = t + window;
    }
    rc = 0;
out:
    if (s) report(s);
    if (stop) note("stopped");
    note("---- end ----");
    slsk_close(s);
    unlink(pidfile);
    return rc;
}
