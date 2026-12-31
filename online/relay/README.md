# Online Play through a relay server

From Nikguy321's Android port of this game (issue #20), MIT (LICENSE.txt), commit 840cd75: the messages, the player's
side of them and the server's rules. PC and Android copies are meant to meet, so **wire.h stays byte for byte as it is
there**, but for what was agreed since (issue #20, 2026-12-31): `kRemove` with `Removed`, and direct play. A change to it
has to be made on both sides and on the server. **Still to be told to him:** `kDirect` has two more bytes than what was
agreed, the number of the newest player list its sender has. A yes counts only for the players on that list, so each new
list needs a new yes; without it a player just blocked could be told the host's address before the host knew of him.

| File | What it is | Changed here |
|---|---|---|
| `wire.h`, `client.*`, `relay.*`, `siphash.h`, `tests/rules.cpp` | messages, player's side, server's rules and their checks | `kRemove` and `Removed`: the host sends a player out; `kDirect` and `kDirectPeer`: the server tells two players who both want it where the other is |
| `direct.*`, `tests/direct.cpp` | direct play: what those two then say to each other (`kReach`, `kDirectPlay`), and when the server is used again | ours |
| `session.*` | the thread and the socket round the player's side | Windows sockets, by `sockets.h`; `HandOver`, because a restart here runs both copies for a while; whom a host lets in; the game's messages go through `secret.*` |
| `sockets.h` | what `session.cpp` needs of the system, on Windows and elsewhere | ours |
| `secret.*`, `tests/secrets.cpp` | the game's messages locked between players; its bytes are described in `secret.h` | ours |
| `monocypher/` | Monocypher 4.0.3 (BSD 2-clause or CC0), the release's `src/monocypher.*`, for the above | no |
| `tests/local_relay.cpp` | the server's rules on 127.0.0.1 only, for tests on Windows | ours |

`sdk/runtime/xdk/online_relay.cpp` is what the game calls. Built with `-DMECHASSAULT_RELAY=ON` only (off by default):
players have no Online Play until there is a public server. A host removes a player with X in Staging
(`src/game/online_menu.cpp`); those blocked for good are in the settings folder's `online_blocked.txt`, each by the lasting
key `secret.h` describes. **Direct play** (F1 > Game > Online play) is off by default and behind a warning: a player who
turns it on is seen by the others who have it on, with his IP address, and nobody else's address goes anywhere. No server
is named here; `MA_ONLINE_SERVER=address:port` in the environment names one for a test.
