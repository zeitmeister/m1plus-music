# Soulseek test client

A small Soulseek client: a command line for the PC, and an unattended test program on the player.

| File | Contents |
|---|---|
| `soulseek/slsk.c`, `slsk.h` | The engine: login, search, download; one thread, one poll loop, no output of its own; POSIX sockets |
| `soulseek/inflate.c` | zlib data unpacked, bounded |
| `soulseek/tags.c`, `tags.h` | Artist, album and title of FLAC, Ogg, ID3v2 (MP3, WAV, AIFF, DSF), MP4 and APE tags |
| `soulseek/sort.c` | Finished files into `ARTIST/ALBUM/` |
| `soulseek/main.c` | The PC command line |
| `soulseek/device.c` | The player's program |
| `patch/soulseek.c` | The switch and the standby tick |
| `tools/mod_slsk.py` | Compiles the player's program into the rootfs |
| `test/soulseek.py`, `test/soulseek_inflate.c`, `test/soulseek_sort.c` | A fake server and fake users on loopback; hostile and random input under ASan/UBSan |
| `test/pod/soulseek.py` | The switch and the tick |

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

On the PC `-m LIBRARY` turns it on and `artist N` answers the question. On the player it runs by itself, into
`/mnt/mmc/music` (`library=` changes it, empty turns it off); nobody is asked, unclear albums stay in
`Soulseek/` and the log lists the choices.

## On the player

The program has to be built for `mips32r2+nan2008`: the kernel does not start one whose ELF header lacks the
mark (V2.1zREKRAAAP: no process, no log). QEMU shows it only with `QEMU_CPU=P5600`; `mod_slsk.py` checks the header.

Settings > Developer > **Soulseek Test** starts `/usr/bin/m1plus-slsk`, a static program and a process of its
own; a second tap ends it. It never starts by itself. It reads `soulseek.txt` in the card's root:

```
user=NAME
password=PASSWORD
search=artist album
search=another one
format=flac
files=3
```

Up to 8 `search` lines. `format` (optional) takes only folders of that type; `files` (3) is the most taken of
a folder; `library` is explained above. For each search it takes the best folder: free slot first, then queue and speed. When every
file of a folder fails it takes the next, three at most. Files go to `/mnt/mmc/Soulseek/` and from there into the library, the log to
`/mnt/mmc/soulseek-log.txt`, with memory, CPU, speed and battery every 30 s. The password is plain text on the
card and never in the log. It ends by itself when done, after an hour, or when the card is gone.

- It runs at nice 10 and is the kernel's first choice when memory runs out.
- While it runs the status bar's tick (`bp_capacity`) sets the standby and auto power-off countdowns
  again; the screen goes off as usual.
- Switch it off before USB storage mode: an unfinished file is open on the card.
- New files show in the library after Update Library.

## Limits

One search holds 4000 audio files (500 of one user) and 1 MiB of paths; 96 connections, 48 of them for
search answers; a message from a user is at most 256 KiB, 2 MiB unpacked, and all unfinished ones together
4 MiB. Longer server messages (the room list) are skipped unread. Private and loopback addresses are never
dialled (`-T`, `local=1` allow them for the tests).

## Source and validation

Written from the Nicotine+ project's
[protocol description](https://github.com/nicotine-plus/nicotine-plus/blob/master/doc/SLSKPROTOCOL.md);
no code of it is used. The tests also run against the player's binaries under QEMU
(`RUNNER=qemu-mipsel test/soulseek.py ...`). On the real network from a PC without a forwarded port
(2026-12-29): 12 of 12 downloads finished; 131 of the 305 users dialled could be reached and 290 were not
tried in time. The waits for dead and silent users were shortened after that run. Search, download and
sorting of two albums of one artist worked on the real network. On the player (V2.1zREKRAAAQ, music playing):
26 of 26 files of two albums, sorted, one with its cover; up to 3 MB/s, under 1 MB of memory, 6% CPU at most, no
dropouts heard. Battery use is not measured.
