/* When the card is needed elsewhere: shared by the background programs (soulseek/device.c, tagfix/tagfix.c).
 *
 * MIT licence (see LICENSE).
 */
#pragma once
#include <sys/mount.h>
#include <unistd.h>

#define CARD_USB "/sys/kernel/config/usb_gadget/storage_demo"

/* USB storage mode began (storage_config.sh makes this directory) or the card was pulled (add_removesd.sh removes the mark). */
static inline int card_taken(const char *usb_dir) {
    static int marked;
    if (!access(usb_dir, F_OK)) return 1;
    if (!access("/tmp/mmc_add", F_OK))
        marked = 1;
    else if (marked)
        return 1;
    return 0;
}
/* After the last file is closed. Stock's own umount failed if one was open: two systems must never write to one card. */
static inline void card_release(void) {
    sync();
    umount("/mnt/mmc");
}
