/* Artist and album of a finished file, and its place in the music library (docs/modules/soulseek.md "Sorting").
 *
 * MIT licence (see LICENSE).
 */
#pragma once

#include <stddef.h>

#define TAG_MAX 200

struct slsk_tags { /* printable UTF-8; empty: not there */
    char artist[TAG_MAX], albumartist[TAG_MAX], album[TAG_MAX], title[TAG_MAX];
    int compilation;
};
int slsk_tags_read(const char *path,
                   struct slsk_tags *t); /* FLAC, Ogg, MP3 and other ID3v2, MP4, APE; -1: no tags found */

#define ALBUM_FILES 256
#define ALBUM_CHOICES 12

struct slsk_album { /* files of one download that belong to one album */
    char album[TAG_MAX]; /* empty: no file says */
    char artist[TAG_MAX]; /* empty: the files do not agree, or do not say; choices has what they say */
    char choices[ALBUM_CHOICES][TAG_MAX];
    unsigned nchoices, nfiles;
    const char *files[ALBUM_FILES]; /* the caller's strings */
};
unsigned slsk_albums(const char *const *files, unsigned n, struct slsk_album **out); /* how many; free *out */

int slsk_same(const char *a,
              const char *b); /* the names mean the same: without case, accents, punctuation, a leading "The" */

/* Moves the files to library/artist/album/, into folders that are there already when the names match, and never over a file. say hears what happened. Returns how many moved. */
unsigned slsk_place(const char *library, const struct slsk_album *a, const char *artist,
                    void (*say)(void *ctx, const char *text), void *ctx);
