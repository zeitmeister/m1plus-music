# Wi-Fi Transfer while playing

Stock Wi-Fi Transfer (Settings > Wi-Fi > Wi-Fi Transfer, `systemset/wifitransport_page`) stops
playback before it starts its web server. The mod keeps playback going on that page, and adds a
switch in our Settings that keeps the same server running in the background.

## Stock behaviour

| Piece | What it does |
|---|---|
| `systemset_wifitransport_page_init` `0x4b1664` | `networkGetIPAddr`, then `stop_player` (`0x4e08c4`, call at `0x4b1720`), then `switch_wifitransport(1)`; shows `http://<ip>:8888` in `label_ip` |
| `switch_wifitransport` `0x5075e4` | 1: `toolsSystemd("thttpd -C /etc/thttpd.conf")`, `wifitransport_flag = 1`. 0: `killall -9 thttpd`, removes `/tmp/thttpd.log` and `/tmp/thttpd.pid`, flag 0 |
| handler `0x4b14f8` (beside `systemset_wifiset_page_init`) | `switch_wifitransport(0)`: leaving the page stops the server |
| `wifitransport_flag` `0xa05abc` | read by `to_poweroptions` (no standby while set), `on_wm_tsmove_fun` (no swipe gestures) and the DLNA status calls; nothing in playback reads it |
| `thttpd` | port 8888, root `/usr/share/web`, CGIs `upload`, `list`, `delete`, `create`, `download` on `/mnt/mmc`; `upload.cgi` (cgic) writes a `cgicXXXXXX` temp file, then `mv -f` to the destination |

## The change

One pinned word, `WIFITS_SITE` in `tools/pod.py`: the `jalr stop_player` at `0x4b1720`
(`0x0320f809`) becomes a `nop`. Its delay slot is already a `nop` and the `lw gp` after it stays,
so the init goes straight on to `switch_wifitransport(1)`. `WIFITS_PINS` pin the prologue, the
GOT loads of `stop_player` and `switch_wifitransport`, both calls and their delay slots.
No hook, no payload code, no kill-switch check (like the updater compare, `version.md`).
Not reachable at boot (`tools/reach.py`: only through the navigator's page dispatcher).

Leaving the page still stops the server. While the page is open standby stays blocked, as in stock.

## Background server

Settings > **Wi-Fi Transfer** (`patch/wifits.c`, `ACT_WIFITS` 44), a switch row in the Wi-Fi card,
keeps the same server running while you use the rest of the player. Its note (`pod_note0`, the
page's first) reads "Add music from a browser", or `http://<ip>:8888` while the server runs and
`networkGetConnectStatus` says connected.

- **On:** `switch_wifitransport(1)`, then `wifitransport_flag` is cleared at once, so standby and
  the pull-down swipe work as usual. Standby stops the Wi-Fi when nothing plays; the server is
  unreachable until the player wakes. Playback is never stopped.
- **Off:** `switch_wifitransport(0)` (`killall -9 thttpd`).
- **State:** the process itself, read on page open, back in front and after a tap: the pid in
  `/run/thttpd.pid` whose `/proc/<pid>/comm` is `thttpd` (killall leaves the pid file). Nothing is
  saved; a restart ends the server, and nothing starts at boot. Leaving stock's own page also stops it.
- **Access:** as in stock, no password: anyone on the network can list, add and delete files on
  the card while it is on.

Pinned: `switch_wifitransport` (`FUNCTIONS`, and its prologue, branch, flag stores and command
strings in `WIFITS_PINS`) and `WIFITS_FLAG` (`DATA`). No hook, no timer, UI thread only.

## Validation

`test/demo_diff.py` checks the word changes from `jalr` to `nop` with the delay slot untouched and
that nothing else in `.text` changed; `test/pod/rows.py` allows the word. `test/pod/settings.py`
`wifits_tests` runs the switch under Unicorn: the row's place and note, start and stop, the flag
cleared, the note's address or text, and the process check (stale pid file, another process).

Device (V2.1zREKRAAAM, 2026-11-23): Wi-Fi Transfer opened while a track played; playback continued,
music uploaded from a browser landed on the card, no dropouts heard during the uploads. Not yet
checked: a hi-res track during a large upload, Back stopping the server. New files appear after Update Library, as in stock. A file deleted
through the web page while it plays keeps playing (the open descriptor) and its library row stays
until Update Library.
