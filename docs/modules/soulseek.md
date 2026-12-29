# Soulseek

Search and download music on the player: a page, and a background program that does the network work. The same
engine has a command line for the PC.

| File | Contents |
|---|---|
| `soulseek/slsk.c`, `slsk.h` | The engine: login, search, download; one thread, one poll loop, no output of its own; POSIX sockets |
| `soulseek/inflate.c` | zlib data unpacked, bounded |
| `soulseek/tags.c`, `tags.h` | Artist, album and title of FLAC, Ogg, ID3v2 (MP3, WAV, AIFF, DSF), MP4 and APE tags |
| `soulseek/sort.c` | Finished files into `ARTIST/ALBUM/` |
| `soulseek/main.c` | The PC command line |
| `soulseek/device.c` | The player's background program |
| `patch/soulseek.c`, `soulseek.h` | The page and the standby tick; its list is `patch/rowlist.c` |
| `tools/pod_ui.py` `build_rowlist_page` | The page's asset, `m1plus_soulseek` |
| `tools/mod_slsk.py` | Compiles the player's program into the rootfs |
| `test/soulseek.py`, `test/soulseek_inflate.c`, `test/soulseek_sort.c` | A fake server and fake users on loopback; hostile and random input under ASan/UBSan |
| `test/pod/soulseek.py` | The page and the tick |

`make soulseek` builds `work/soulseek/slsk`; `make soulseek-test` runs the tests. PC downloads go to
`out/soulseek/<album folder>/` (`-o` changes it), as `.part` files until they are complete.

## Behaviour

- Login sends client version 177, the number set aside for experiments. The protocol sends the
  password unencrypted, and an unused name becomes a new account.
- It shares nothing and tells the server so. Requests for files are refused.
- It takes no part in passing on other users' searches.
- A download goes on from its `.part` only for the same user, path and size. A break is retried three
  times without progress; an existing different file is kept and the new one gets a number.
- **Cover:** with a folder's songs its cover is asked for (`slsk_get_cover`): the owner lists the folder, and the
  best `.jpg` / `.png` of 2 KB to 3 MB is saved as `cover.jpg` or `cover.png`, a name stock looks for. Names with
  cover, folder or front come first; back, disc, booklet and the like are left out. No cover never
  fails the songs.
- 32 MB stay free on the disk. Files are synced every 512 KB.
- "Users reached" are those who asked, through the server, that we connect to them. Users "connected to
  us" need an open port.

## Sorting

Tags can be read only from a finished file, so a download lands in its own folder first and is moved
(renamed, on the same file system) when all its files are finished. `slsk_albums` groups the files by album
tag; files without one, the cover among them, join the only album there is.

- **Artist:** the album artist where the files that have one agree; without any, the artist when all
  agree ("X feat. Y" counts as X) and no file is marked as a compilation. Otherwise it is not clear: the
  names found and "Various Artists" are the choices.
- **Folders:** one that exists is used when its name is the same, else the same but for case, else alike:
  without accents, punctuation and a leading "The", and with "&" as "and". Otherwise it is made.
- **Files:** never overwritten. A song whose file name or title the album already has stays in the download
  folder. So does an album without an artist, a choice or an album tag. ID3v1 is not read (it cuts names).

On the PC `-m LIBRARY` turns it on and `artist N` answers the question. On the player the page asks; the library is
`/mnt/mmc/music` (`library=` changes it, empty turns sorting off). Unanswered albums stay in `Soulseek/` and are
offered again when the program next starts.

## The page

Menu item 22 (`n`), hidden from the menu by default and in Extras > Library. Back goes one level up. The page's own
texts are English in every language.

- **Downloads:** the search button, the way back to the last results, and every download with its progress, queue place or result.
- **Results:** one row per album. The same album (songs, lengths, format, quality) of several users is one row; a
  free slot comes first, then queue and speed, the format of `format=` before the others. At most 60.
- **Album:** its songs. The pill takes all of them with the cover, a tap on a song that one.
- **Download:** its figures; Cancel or Remove, Other User or Try Again.
- **Which artist?:** the choices of an album whose artist is not clear.

## The background program

The program has to be built for `mips32r2+nan2008`: the kernel does not start one whose ELF header lacks the
mark (V2.1zREKRAAAP: no process, no log). QEMU shows it only with `QEMU_CPU=P5600`; `mod_slsk.py` checks the header.

The page starts `/usr/bin/m1plus-slsk`, a static program and a process of its own. It never starts by itself. It reads
`soulseek.txt` in the card's root:

```
user=NAME
password=PASSWORD
library=/mnt/mmc/music
format=flac
```

`library` and `format` are optional; other lines are ignored. The password is plain text on the card and never in the log
(`/mnt/mmc/soulseek-log.txt`). Page and program talk through files in `/run/m1plus-slsk`: `cmd` is a FIFO of
command lines, `state`, `results` and `files` are renamed into place; `device.c` describes the lines. The page
never waits for the program.

- **End:** 20 s after the page's last sign of life when nothing is left to download, or ten minutes after that when the
  connection stays away.
- **Another user:** taken by itself when one refuses, fails or sends nothing for `stall` (180 s); slow is not a
  reason. A lost server connection is made again and the downloads go on.
- **USB storage and card removal:** it closes its files and ends within a second, and unmounts the card, because
  stock's own `umount` fails while a file is open. The unfinished files stay as `.part`; asking the same user for them again goes on from there.
- It runs at nice 10 and is the kernel's first choice when memory runs out.
- While it runs the status bar's tick (`bp_capacity`) sets the standby and auto power-off countdowns
  again; the screen goes off as usual.
- New files show in the library after Update Library.

## Limits

One search holds 4000 audio files (500 of one user) and 1 MiB of paths; 96 connections, 48 of them for
search answers; a message from a user is at most 256 KiB, 2 MiB unpacked, and all unfinished ones together
4 MiB. Longer server messages (the room list) are skipped unread. Private and loopback addresses are never
dialled (`-T`, `local=1` allow them for the tests). Twelve downloads are shown at a time.

## Source and validation

Written from the Nicotine+ project's
[protocol description](https://github.com/nicotine-plus/nicotine-plus/blob/master/doc/SLSKPROTOCOL.md);
no code of it is used. The tests also run against the player's binaries under QEMU
(`RUNNER=qemu-mipsel test/soulseek.py ...`). On the real network from a PC without a forwarded port
(2026-12-29): 12 of 12 downloads finished; 131 of the 305 users dialled could be reached and 290 were not
tried in time. The waits for dead and silent users were shortened after that run. Search, download and
sorting of two albums of one artist worked on the real network. On the player (V2.1zREKRAAAQ, music playing):
26 of 26 files of two albums, sorted, one with its cover; up to 3 MB/s, under 1 MB of memory, 6% CPU at most, no
dropouts heard. That was the program before the page. The page (V2.1zREKRAAAS): search, download and sorting worked on the player; a USB handover during a download is not checked there. Battery use is not measured.
