/* The sorting calls for test/soulseek.py: "tags FILE..." prints what is read, "sort LIBRARY ARTIST|- FILE..." places the files (ARTIST only where the files are not clear). */
#include "../soulseek/slsk.h"
#include "../soulseek/tags.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void say(void *ctx, const char *text) { (void)ctx, printf("%s\n", text); }
int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "tags")) {
        for (int i = 2; i < argc; i++) {
            struct slsk_tags t;
            int r = slsk_tags_read(argv[i], &t);
            printf("%d\t%s\t%s\t%s\t%s\t%d\n", r, t.artist, t.albumartist, t.album, t.title, t.compilation);
        }
        return 0;
    }
    if (argc < 5) return 2;
    struct slsk_album *a;
    unsigned n = slsk_albums((const char *const *)argv + 4, (unsigned)argc - 4, &a);
    for (unsigned i = 0; i < n; i++) {
        printf("album\t%s\t%s\t%u", a[i].album, a[i].artist, a[i].nfiles);
        for (unsigned j = 0; j < a[i].nchoices; j++) printf("\t%s", a[i].choices[j]);
        printf("\n");
        slsk_place(argv[2], &a[i], a[i].artist[0] || !strcmp(argv[3], "-") ? a[i].artist : argv[3], say, NULL);
    }
    free(a);
    return 0;
}
