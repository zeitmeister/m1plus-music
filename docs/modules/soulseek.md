# Soulseek test client

A command-line Soulseek client for the PC: login, search and download. It is not part of the
firmware; the build does not read `soulseek/`.

| File | Contents |
|---|---|
| `soulseek/slsk.c`, `slsk.h` | The engine: one thread, one poll loop, no output of its own; POSIX sockets and zlib |
| `soulseek/main.c` | The command line |
| `test/soulseek.py` | A fake server and fake users on loopback; hostile and random input under ASan/UBSan |

`make soulseek` builds `work/soulseek/slsk`; `make soulseek-test` runs the tests. Downloads go to
`out/soulseek/<album folder>/` (`-o` changes it), as `.part` files until they are complete.

## Behaviour

- Login sends client version 177, the number set aside for experiments. The protocol sends the
  password unencrypted, and an unused name becomes a new account.
- It shares nothing and tells the server so. Requests for files are refused.
- It takes no part in passing on other users' searches.
- A download goes on from its `.part` only for the same user, path and size. A break is retried three
  times without progress; an existing different file is kept and the new one gets a number.
- 32 MB stay free on the disk.
- `stats` counts how many users could be reached. "Users we connected to" are those who asked, through
  the server, that we connect to them. "Port open" needs at least one user who connected to us.

## Limits

One search holds 4000 audio files (500 of one user) and 1 MiB of paths; 96 connections, 48 of them for search answers;
a message from a user is at most 1 MiB, 4 MiB unpacked. Longer server messages (the room list) are
skipped unread. Private and loopback addresses are never dialled (`-T` allows them for the tests).

## Source and validation

Written from the Nicotine+ project's
[protocol description](https://github.com/nicotine-plus/nicotine-plus/blob/master/doc/SLSKPROTOCOL.md);
no code of it is used. Tested against the fake network, and on the real one from a PC without a
forwarded port (2026-12-29): 12 of 12 downloads finished; 131 of the 305 users dialled could be reached
and 290 were not tried in time. The waits for dead and silent users were shortened after that run. Not
yet tested on the player.
