/* M1+ Music Wi-Fi Transfer in the background: Settings > Wi-Fi > Wi-Fi Transfer (docs/modules/wifitransfer.md "Background server").
 *
 * Stock's web upload server is thttpd (port 8888, /etc/thttpd.conf, pid file /run/thttpd.pid), started and stopped by switch_wifitransport (0x5075e4): 1 runs
 * toolsSystemd("thttpd -C /etc/thttpd.conf") (fork, sh -c, no wait; thttpd puts itself in the background) and sets wifitransport_flag (0xa05abc); 0 runs
 * killall -9 thttpd and clears the flag. Stock sets the flag only while its own page is open: it blocks standby (to_poweroptions) and the pull-down swipe
 * (on_wm_tsmove_fun). The switch here starts the same server and clears the flag again at once, so the server keeps running on every page while standby and the
 * pull-down behave as usual (standby stops the Wi-Fi when nothing plays: the server is unreachable until the player wakes). Nothing is saved: the server lasts
 * until the switch is turned off, stock's own page is left (its Back runs switch_wifitransport(0)), or the player restarts. Nothing runs at boot.
 *
 * The state shown is the process itself: the pid in /run/thttpd.pid whose /proc/<pid>/comm is "thttpd" (killall -9 leaves the pid file behind). Every call is
 * on the UI thread, from the switch's tap or the Settings page's refresh.
 */
#include "offsets.inc"
#include "stock.h"
#include "home.h"

#define WT_PIDFILE "/run/thttpd.pid"
#define WT_NOTE "Add music from a browser" /* the note's tr key (tools/pod_i18n.py; tools/pod_pages.py SETTINGS_PAGE) */

/* The first line of a small file into b (at most n - 1 bytes, the newline dropped): its length, or -1. */
static int wt_line(const char *path, char *b, int n) {
    int fd = open(path, O_RDONLY, 0), len, i;
    if (fd < 0) return -1;
    len = read(fd, b, n - 1);
    close(fd);
    if (len < 1) return -1;
    b[len] = 0;
    for (i = 0; i < len; i++)
        if (b[i] == '\n') b[i] = 0, len = i;
    return len;
}

/* 1 while the process whose pid is in pidfile runs under the name comm. */
int proc_running(const char *pidfile, const char *comm) {
    char b[24], path[32];
    int i, pid = 0;
    if (wt_line(pidfile, b, sizeof b) < 1) return 0;
    for (i = 0; b[i]; i++) {
        if (b[i] < '0' || b[i] > '9' || i > 7) return 0;
        pid = pid * 10 + (b[i] - '0');
    }
    if (pid <= 1) return 0;
    snprintf(path, sizeof path, "/proc/%d/comm", pid);
    return wt_line(path, b, sizeof b) > 0 && strcmp(b, comm) == 0;
}

/* 1 while thttpd runs. */
int wifits_setting(void) { return proc_running(WT_PIDFILE, "thttpd"); }

/* Start or stop the server: the new state. */
int wifits_toggle(void) {
    if (wifits_setting()) {
        switch_wifitransport(0);
        return 0;
    }
    switch_wifitransport(1);
    *(volatile unsigned char *)WIFITS_FLAG =
        0; /* standby and the pull-down as usual (stock sets it only for its own page) */
    return 1;
}

/* The note under the switch: the address while the server runs and the Wi-Fi is connected, else the description. */
void wifits_note(void *note, int on) {
    char ip[64], url[96];
    if (!note) return;
    memset(ip, 0, sizeof ip);
    if (on && networkGetConnectStatus() > 0) networkGetIPAddr(0, ip);
    ip[sizeof ip - 1] = 0;
    if (ip[0]) {
        snprintf(url, sizeof url, "http://%s:8888", ip);
        widget_set_text_utf8(note, url);
    } else
        widget_set_tr_text(note, WT_NOTE);
}
