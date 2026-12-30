# The LAN / Virtual LAN games list and Staging

How the game's own System Link screens work in the Rev 1 build, and what the recomp adds to them. Everything is
drawn by the game's own widgets; nothing here is an overlay. Addresses are Rev 1 guest addresses. "Confirmed" means
read from the code and seen in a test; "likely" means read from the code only.

Code: `src/game/lan_menu.cpp` (the additions), `src/game/online_menu.cpp` (the hooks that call it),
`sdk/runtime/xdk/lan_ping.h` (ping and most players, tested by `tests/lan_ping_test.cpp`), hooks in
`config/mechassault.toml` (0x95170, 0x92EE0, 0xAFA80). Tests: `scripts/lan_tests.py` (`profile`, `browser`).

## What a player sees now

| Where | Before | Now |
|---|---|---|
| Multiplayer > LAN / Virtual LAN | the profile screen every time | straight to the games list with the profile picked last anywhere: Campaign's profile select, Player Setup's Edit Profile or this profile screen (per copy: `lan_profile.txt`, `lan_profile-N.txt` for `--instance N`, next to `settings.toml`), on the controller that pressed A; the profile screen only when no profile was picked yet (2026-12-30) |
| Games list, B | back to the Multiplayer menu | back to the Multiplayer menu (the profile screen it leads to natively answers with its own B at once); Back / View opens the profile screen instead, for a second player on this PC (2026-12-30) |
| Games list, columns | Game, Type, Players | Game, Map, Mode (the game's Type), Players, Ping (2026-12-28, j's layout A): the map on each row, the game's ping in a column of its own |
| Games list, order | as the lobby's slots | best ping first, in 10 ms steps (no ping yet: last); the highlighted game stays highlighted as rows move |
| Games list, a full game | as any other | greyed (the list's own dimmed row) |
| Pings (games list and Staging) | white | green up to 80 ms, yellow up to 150 ms, red above |
| Profile screen, one controller | Player 1 and Player 2 boxes | Player 1's box alone, in the middle; both boxes again once a second controller is connected or player 2 has joined |
| Games list, X | nothing | searches again at once and clears the list (games come back as they answer) |
| Games list, nothing found | "No games currently available." | "No games found yet. Still searching your networks. . ." (DE, FR too) |
| Staging, the free line under Time Limit | blank | `2 / 6 players`, and for the host `2 / 6 players - you are the host` (DE, FR too) |
| Staging, last column | blank (the team's name in a team game) | each other PC's players' ping, `4 ms` (after the team's name in a team game); this PC's own players none |

The search still runs once a second and a game not heard from for 2 seconds still drops off the list: the recomp
checks the game's own settings (lobby +0x5254 = 1000 ms, +0x5258 = 2000 ms) before touching them and changes neither.

## The games list (MAMenuNetLanList; layout `menus\multi\multi_lanlist.ggf`; activate 0x92EF0, update 0x93130)

- Columns: Game (string 32022, the host's profile name, announcement field 1), Type (32023, field 5, the game type),
  Players (32290, `%d/%d` = players in the game / field 6, the game's most players). Widths 200 + 200 + 100 of the
  list's 512 px, so there is no room for a fourth column: the ping goes after the players' figure in the same cell.
- Rows are rebuilt every frame (0x92CD0) from the lobby's 30 game slots (lobby 0x3B5F88, slots at 0x3B5FC0, 0x268
  bytes each, session key at +0x2C; the row's +0xC is the slot). A hook at the filler's end (0x92EE0) lays every row
  out again as five cells: the map from 0x1C74A0 (the session's mission text of a game key, as the Mission line below
  uses), the game's Type and Players moved along, the ping from `LanPing`. The list draws its cells by the widths
  vector at its +0x130: the hook gives it a five-entry vector from the game's own operator new (0x13380) once, widths
  120, 110, 110, 85, 75, and the header row (the list's +0xA0) Map and Ping. Then whole 32-byte rows are reordered by
  ping and the selection put back on its slot (0xAFD70). A full game sets the row's +0x14 bit 1 (the list dims it).
- Ping colour: the list's cell drawing (0xAFA80, thiscall (x, y, width, cell, colour, selected), ret 0x14) is hooked
  for the games list and Staging; a cell ending in "N ms" gets a colour of its own (4 floats: alpha, red, green, blue).
  A cell with text before the ping (a team's name in Staging) is drawn twice: the text in the list's colour, then the
  ping at the cell's right edge (the list's font +0x38 = 2, right aligned).
- Status line (widget 700): "Joining. . ." while joining, the missing-DLC text, or the no-games text. The recomp
  replaces only the no-games text, and only on LAN when not joining.
- Buttons: A / Start join, Y New Game, B back. The game reads no X, Black or White here and the layout has no X
  widget, so X is free; the recomp reads it from the title's own pad read for every port (keyboard `1` is X).
- Search timing: a search every 1000 ms (lobby +0x5250 last search); each slot's last-heard time at +0x525C[i]. X
  zeroes both so the next lobby pump searches at once and times every listed game out. On one PC the games answer
  within the same frame, so the clear is not visible there; across a real network the list empties and refills.

## Ping

The game works out (now - the echoed search clock) / 2 when an announcement arrives (0x1DD580) and then never reads
it. The recomp times it in its own network layer instead (`xnet.cpp`): every search this PC sends on port 1001
(17 bytes: title magic 88E164C8, 0x2A, an 8-byte search id, a 32-bit clock at byte 13) is noted with its send time;
an answer (0x2B, the search id at bytes 5-12, the echoed clock at 14-17, the session key at 70-77) that matches one
of this copy's own searches gives the round trip. Only searches this copy sent count, so another copy's search on
the same network cannot fake a ping. A game not heard from for 10 s has no ping; at most 32 games are kept.

## Ping in Staging (2026-12-19)

The game measures every other PC's round trip itself, with no help: once a second each PC sends each other PC an
8-byte datagram on port 1000 (kind 1: its 16-bit millisecond clock, then the last clock it heard from that PC), and
the other answers at once with that clock echoed; the answer's arrival less the echoed clock is the round trip
(0x1D67AD), which the network layer (0x3B5948; peers at +0x128, 0x7C8 bytes each, address at +0x28) keeps per peer,
the last 64 (the peer's +0x2C8: milliseconds as u16 at +0xD0 + 16 i, the next i at +0x4C8; 0x1D6D20). Nothing new is
sent. Staging shows the mean of each peer's last 3.

Staging's list is filled again every frame by 0x1C5980 with 0xA5BF0 per row: every lobby peer's playing controllers
(the controller's +0x20 set and its slot +0x22 equal to the lobby peer's +6), sorted by slot, +0x71 and controller
(0x1C40D0). The recomp makes the same walk once a second to pair each row with its lobby peer i; the lobby's peer
layer (0x3C9BE8, the lobby's +0x24) holds the network peer of slot i at its +0x24 (this PC's own: -5). After each of
Staging's updates the row's column 4 gets the ping (`4 ms`), only while the row's name is the walk's. The 'Player
column (and its name) is too narrow for a name and a ping, so the ping goes in the last column; two players on one PC
show the same ping. Tested with 2 and 4 copies, one sending everything 60 ms late (`XBE_NETSIM=60`): 4 ms between the
others, 66 to 67 ms to and from the late one, on every copy (`scripts/lan_tests.py ... pings --count 4 --delay 60`).

## Most players

Announcement fields start at byte 94: each is a 16-bit tag and a 16-bit type, then a 7-bit-per-byte number (type 0)
or a 32-bit byte count and UTF-16 text (type 0x10). Field 6 is the game's most players (6 for Destruction in the
tests). `LanPing::MaxPlayersOf` reads it from the host's own announcements (sent) and from those it hears, kept by
session key; Staging asks for the key of the game this PC hosts (XNetCreateKey) or joined (XNetRegisterKey). If none
was seen the line shows the player count alone.

Fields: 1 name, 2 mission, 3 points, 4 rseed, 5 game, 6 players, 7 timelimit, 8 version, 9 display (map title),
10 exever, 11 user1 (DLC mask), 12 user2.

## Lobby / in-progress

Not possible without changing the game's protocol: a host answers searches only while its lobby is advertised
(lobby state 3). StartGame 0x1C7980 calls Advertise(0) and closes the port-1001 socket when the match launches, so a
game in progress is never listed, and no announcement field could carry the state. Every game in the list is in its
lobby (Staging or its 6 s countdown). Confirmed from the code.

## Staging (MAMenuNetLanLobby; layout `menus\multi\multi_staging.ggf`; activate 0xA6960, update 0xA6360)

- Widget 201 already reads "host name - game type": that is the game's own host marker. The rows have no host mark
  (host first in the list: likely).
- Widget 306 is a free line under Time Limit: blank in the lobby, "Leaving game. . ." while leaving, "Waiting for
  other players. . ." in the countdown. The recomp writes the players line there only while panel 1000 is shown and
  the screen is not leaving, so the game's own texts are untouched.
- Host controls are Launch only: no kick (only the kick of unready players on Launch), no map or mode change.
- Player B leaves after 2 s; host B ends the game and goes back to New Game; the players get "The host Xbox has left
  the game." and (since this branch) are put back into a lobby with the same settings (`docs/multiplayer.md`).

## The profile screen (0x95170)

Two slots (+0x148, +0x15C: port, name, chosen). Leaving it: 0x1C4150(pad mask) stores the local players' mask,
0x8B510(profiles folder, name, player) loads a profile, the names go to 0x3AEDC8 (player 1) and 0x3AED48 (player 2),
session +0x368 / +0x36C are the pads (-1 none). The recomp's hook at the screen's update (0x95170) does the same with
the remembered name on the first frame after LAN / Virtual LAN is chosen, then returns the games list's screen. It
remembers only a one-player choice made on pad 1; a two-player choice (pad 2 joined) is not remembered, so the screen
shows again next time. Local (splitscreen) never skips it.

## One box on the profile screen (2026-12-28)

Each player's box is a widget group (Player 1's holds widgets 1, 3, 10, 20, 22 and 30; Player 2's 2, 4, 11, 21, 23,
31); widgets keep their parent at +0x14, next sibling at +0x18, first child at +0x1C and place at +0x58 (x, y, width,
height in 640 x 480). After each update of the screen on LAN with no controller on ports 2 to 4 and nobody in the
second slot, Player 2's group is hidden (+0x70 bit 2 cleared) and Player 1's group and everything under it moved 140
to the right, to the middle; it all goes back once a second controller is connected. Local (split screen) is left
alone. Tested with the PC's controllers hidden from the copy (SDL's ignore list) and with two controllers connected.

## Not determined

- Where the 8 slot bytes and the peer byte sit in the announcement header.
- Whether a full game is hidden or refused when joined (no check seen in the row building; the session refuses).
