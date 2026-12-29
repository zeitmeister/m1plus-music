/* The Soulseek page (patch/soulseek.c): the numbers tools/pod_ui.py and test/pod/soulseek.py read too.
 *
 * MIT licence (see LICENSE).
 */
#pragma once

int soulseek_open(void); /* 0 once the page is up */

#define SK_DIR "/run/m1plus-slsk" /* soulseek/device.c's */
#define SK_NONBLOCK 0x80 /* O_NONBLOCK on MIPS */
#define SK_CHECK 5 /* s between looks at the process */
#define SK_TICK_MS 500
#define SK_BEAT 8 /* ticks between two "here" (the program waits 20 s for one) */
#define SK_RETRY 2 /* ticks between two tries of a search */
#define SK_SLOW 20 /* ticks without a connection before the page asks for the Wi-Fi */
#define SK_ROWS 100
#define SK_JOBS 12
#define SK_TILES 16
#define SK_FILE 49152
#define SK_STATE 16384
#define SK_REF_RESULTS 0x7fffffff
#define SK_X 16
#define SK_PILL_Y 400
#define SK_PILL_H 40
#define SK_PILL_W 140
#define SK_FOOT 68 /* air under the rows where the pills are */
#define SK_BAR_BG 0xff3a3838u
#define SK_BAR_FG 0xffffffffu

enum { SK_HOME, SK_RESULTS, SK_ALBUM, SK_JOB, SK_ARTIST };
enum { SKJ_WAIT, SKJ_QUEUE, SKJ_LOAD, SKJ_DONE, SKJ_FAILED, SKJ_ASK }; /* soulseek/device.c enum jstate */
