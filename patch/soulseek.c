/* The Soulseek test program's switch: Settings > Developer > Soulseek Test (docs/modules/soulseek.md "On the player").
 *
 * The program is /usr/bin/m1plus-slsk (soulseek/device.c), a process of its own: a tap starts it through the shell in the background, a second tap ends it with killall (SIGTERM: it closes
 * its files). The state shown is the process, as for Wi-Fi Transfer. Nothing is saved and nothing starts at boot.
 *
 * Stock standby stops the Wi-Fi and the CPU, so while the program runs the status bar's 1 s tick (patch/battery.c bp_capacity) sets the standby and auto power-off countdowns again, as a
 * podcast download does; the screen goes off as usual. Until the first tap the tick is one word read.
 */
#include "offsets.inc"
#include "stock.h"
#include "home.h"

#define SK_PIDFILE "/run/m1plus-slsk.pid"
#define SK_CHECK 5 /* ticks between looks at the process */

static struct {
    int on, wait;
} sk __attribute__((section(".scratch")));

int slsk_setting(void) {
    int on = proc_running(SK_PIDFILE, "m1plus-slsk");
    if (on) sk.on = 1;
    return on;
}

int slsk_toggle(void) {
    if (slsk_setting()) {
        system("killall m1plus-slsk");
        sk.on = 0;
        return 0;
    }
    system("/usr/bin/m1plus-slsk >/dev/null 2>&1 </dev/null &");
    sk.on = 1, sk.wait = SK_CHECK; /* it writes its pid file in a moment */
    return 1;
}

void slsk_tick(void) {
    if (!sk.on) return;
    if (--sk.wait <= 0) {
        sk.wait = SK_CHECK;
        if (!proc_running(SK_PIDFILE, "m1plus-slsk")) {
            sk.on = 0;
            return;
        }
    }
    reset_poweroptions_timer(1, 1, 0);
}
