/* The Fix Artists page (patch/fixartist.c).
 *
 * MIT licence (see LICENSE).
 */
#pragma once

int fixart_open(void); /* 0 once the page is up */

#define FA_DIR "/run/m1plus-tagfix" /* in: the song list; out: the answer of list and plan; pid */
#define FA_OUT FA_DIR "/out"
#define FA_RESULT CARD_DIR "/tagfix-result" /* the report of a merge or an undo, until the database has it */
#define FA_UNDO CARD_DIR "/tagfix-undo" /* the comments as they were before the last merge */
#define FA_CHECK 3 /* s */
#define FA_TICK_MS 300
#define FA_PATIENCE 10 /* ticks for the program to start */
#define FA_MAX 3000 /* albums */
#define FA_NAMES_MAX 40 /* tagfix.c lists no more */
#define FA_SONGS 300 /* tagfix.c MAX_SONGS */
#define FA_FILE 131072
#define FA_REF_UNDO 0x7ffffffe
#define FA_REF_TYPE 0x7ffffffd

enum { FA_ALBUMS, FA_NAMES, FA_PLAN, FA_RUN };
