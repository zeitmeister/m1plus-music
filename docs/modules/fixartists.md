# Fix Artists

Settings > Developer > **Fix Artists** gives all songs of an album one artist, so that guests and split names leave
the Artists list. FLAC only.

| File | Contents |
|---|---|
| `patch/fixartist.c`, `fixartist.h` | The page, the database update, the 1 s tick |
| `patch/rowlist.c`, `rowlist.h` | The painted list, shared with [Soulseek](soulseek.md) |
| `tagfix/tagfix.c` | `/usr/bin/m1plus-tagfix`: reads and writes the files; a static program built by `tools/mod_slsk.py` |
| `test/pod/fixartist.py` | The page; its SQL runs in a real SQLite with stock's table |
| `test/tagfix.py` | The program (`make tagfix-test`) |

## The page

- **Albums:** those with FLAC songs, the newest first, with a search. One row for an album name in a folder; folders
  named CD 1, Disc 2 and so on count as one. The number of artists is the database's.
- **Names:** what the songs carry, the album artist first, or one typed in.
- **Preview:** the titles that change. A guest goes into the title, "Song (feat. X)", unless the title already names one;
  Keep Titles leaves them out.
- **Merge**, then the result, with every song that was left alone and why. Back waits until it is finished.
- **Undo last merge** puts back the tags of the last merge only.
- Refused: an album with the playing song, a CUE album, more than 300 songs.

The page's own texts are English in every language.

## The files

`ARTIST` and `ALBUMARTIST` are set; the sort, credit and plural variants are set where they exist, one of each. Every
other field, picture and block stays, and the audio is copied as bytes. Padding becomes 8 KB.

A song is never written in place: a copy beside it (`.m1plus-tagfix.tmp`) is synced, read back and compared, then renamed over
the song, which keeps its date. This needs free space for one song and 32 MB. The old comment blocks are in
`.m1plus/tagfix-undo` before the first song is touched. The program ends when USB storage begins or the card is pulled,
as the Soulseek program does (`soulseek/card.h`).

## The database

Update Library skips a song whose file name and path it knows (`toolsCheckItemExist`), so changed tags never reach
the library that way. The page therefore updates `songer`, `albumsonger` and `name` by `fileurl` in `songtable`,
`myfav`, `recentplay`, `oftenplay` and `playlist`, through stock's `toolsQueryDbTable`, one transaction a table.
The cached cover is renamed to the new name's key.

The program's report stays in `.m1plus/tagfix-result` until that is done. When the page is gone the status bar's tick
does it, and after a power cut the next opening of the page. A song renamed after the last report of a cut-off run
keeps its old name in the library until the merge is run again.

## Validation

Unit tests: files killed at any moment are whole, old or new; damaged files are refused. On the player (V2.1zREKRAAAT,
2026-12-29) the owner used it and reports that it works; Undo, the time a merge takes and a power cut were not reported on.
