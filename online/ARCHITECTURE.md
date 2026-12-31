# Online Play: the shared design, for other recomps

Notes for bringing Online Play to another recompilation (GoldenEye, Perfect Dark, Aegis Wing, OutRun
Online Arcade) without building a framework first. What is shared lives in `online/`; what is per
game is small and listed here. Status: a local proof of concept. Nothing is deployed.

## The layers

```
the game's own netcode (recompiled, unchanged)
   | its sockets: sendto/recvfrom/select on stand-in addresses (10.x.y.z)
   v
per-game adapter        sdk/runtime/xdk/xnet.cpp + online.cpp, GameInfo hooks, the title's packet checks
   | datagrams of at most 1200 bytes, [src port][dst port][bytes]
   v
recomp_online (shared)  net/session.* (mesh), net/signal_client.*, net/privacy.*
   | WebRTC data channels, encrypted and authenticated (DTLS), straight between the players' PCs
   v
signalling server       signal/: one Worker, a Durable Object per room, each room found by its code
```

The game never sees a real address: its own address and its peers' are stand-ins the server checks
(`limits.ts validStandIn`). Peers' datagrams reach the game's sockets through in-process queues
(`xdk/datagram_queue.h`), never through a host socket, so nothing from the network reaches the game
except what Online Play hands it.

## What each game provides

| Piece | Where | What it is |
| --- | --- | --- |
| `GameInfo::online_compat` | the title's `src/` | Which copies can play together: `<title>-<release>`, e.g. `mechassault-rev1 v0.8.10`: the version is that of the last release that changed the AI, Grinder+ or the lobby. A content change that breaks compatibility (DLC maps, a patch) gets a new id. The server only pairs equal ids. |
| `GameInfo::games_port` | same | The UDP port of the title's game search and announcement (MechAssault: 1001). |
| `GameInfo::answer_search` | same | Fits the announcement of the code's room to one search (copy the search's id and clock, put in the host's stand-in), so the title's own games list shows that one game. Null: the title has no games list and joins by other means. |
| Menus | `src/game/online_menu.cpp` | Where the title's own screens offer Host Game and Join Game, take the code on its own text entry screen and show the host's code. MechAssault reuses its Xbox Live lobby, its name keyboard, System Link's games list and Staging, through hooks; no overlay. |
| `GameInfo::online_build` | same | Raised by every release that fixes a hole in the title's netcode. The server's `MIN_BUILD` turns older builds away. |
| Packet checks | `src/common/datagram_check.*` | Every datagram from the network is checked before the guest sees it: size, the title's own framing, counts and lengths the original code trusts. Written from the title's real traffic and its parsers, one regression test per hole. MechAssault's: `AnnouncementOk`, `SearchOk`, `GameMessageOk`. |
| Topology | the title's traffic | Measure before choosing. MechAssault's System Link is a full mesh (every PC to every other, about 6 datagrams a second per pair, 20 with the smoother-play fix). A title with a host star needs nothing different here. |

## What is shared

* **Session** (`net/session.*`): a full mesh. Every pair gets one unordered, unreliable data
  channel, found by ICE with STUN (no UPnP, no TURN). A pair that cannot reach each other directly
  does not connect: the game says so in its own words. All work happens on the thread that calls
  `Handle` and `Tick`.
* **Privacy checks** (`net/privacy.*`): a peer's candidates must be UDP IP literals of an address a
  peer can be at (no names, no loopback, multicast, broadcast or unspecified addresses). The game
  asks once, before anything is sent, whether the player accepts that the others see their
  address.
* **Signalling server** (`signal/`): rooms found by a seven-character code (an invitation, not a
  password), guest keys instead of accounts (a keyed hash is all the server keeps), stand-in
  addresses, per-address limits, the switches below. No public list, no relay.

The relay designs (TURN, and datagrams sealed end to end over the room's WebSocket) and the public
list are kept, unused, on the local branch `archive/online-public-list-relay`. The client carries
none of the relay's code (taken out 2026-12-11, with the relay patches to libjuice and
libdatachannel, the TURN test server and the relay tools).

## Limits and budgets

| Limit | Value | Where |
| --- | --- | --- |
| A game datagram | 1200 bytes | `session.h kMaxGameMessage` |
| Received from one member | 200 datagrams and 64 KB a second | `online.cpp` |
| Waiting datagrams per guest socket | 256 or 128 KB | `datagram_queue.h` |
| Signals from one member | 600 per 10 minutes | `limits.ts SIGNAL_BUDGET` |
| Hosting, joining, looking up a code | 4, 12 and 10 a minute per address | `wrangler.toml` |
| Callers | per IPv4 address, per IPv6 /64 | `limits.ts limitedAddress` |

**One account, one allowance.** The Workers Free plan's 100,000 requests a day (Worker requests,
and Durable Object requests with WebSocket messages counted at 20 to 1) belong to the account. A
second Worker for another game on the same account shares them: it is not a second allowance. One
Worker can serve every game (the compatibility id keeps their rooms apart), which is simpler to run.

No game traffic goes through the server, so its use grows with games started, not with time played.
An estimate, not a measurement: a game costs a lookup and a join per joiner, a host request, its
announcement every 10 seconds while in the lobby, and some 20 to 40 signals per pair while they
connect, which is a few dozen requests for a four-player game with ten minutes in the lobby. That
puts the Free plan's daily allowance at some thousands of games a day.

## Switches (server variables)

| Variable | Effect |
| --- | --- |
| `ONLINE_SWITCH = "off"` | Emergency stop: nothing is looked up, hosted or joined; running rooms close. |
| `MIN_BUILD` | Builds below it meet nobody (after a security fix). |
| `NOTICE` | One line the games show while paused or too old. |
| `LOCAL_TEST_LOOPBACK = "allow"` | Local tests only (every test player on 127.0.0.1). Never set on a deployed server. |

## What the server is trusted with

The server picks the codes and hands out the stand-ins and the WebRTC fingerprints, so a changed
server could impersonate members of rooms opened after the change. It never sees a guest key (only
a keyed hash), and a member's address is in its memory only while signalling passes through. TLS to it is checked against the system roots
plus Cloudflare's (`trust_store.cpp`).

## Linux and Steam Deck

Not built or tested on Linux yet: this PC has no Linux toolchain (no WSL, no container). What a
read of the code shows:

* `online/` is portable C++20 on libdatachannel and Mbed TLS, both of which build on Linux. The one
  platform branch is the trust store (`net/trust_store.cpp`): Windows reads the system roots, Linux
  reads the distribution's bundle (`/etc/ssl/certs/ca-certificates.crt` first, as on SteamOS).
* The game side (`sdk/runtime/xdk/online.cpp`, `xnet.cpp`, `datagram_queue.h`) uses only the
  runtime's socket shim (`sdk/runtime/platform/linux/include/winsock2.h`) and the C++ library. One
  Windows-only assumption was found and fixed: FIONREAD's value differs between Winsock and Linux,
  so the queue compares the guest's own code, not the host's.
* The game build leaves Online Play out on Linux unless `-DMECHASSAULT_ONLINE_LINUX=ON`, which is
  untested. To try it in the native build's container (`docs/LINUX_PORT.md`): configure with that
  switch, build, run `online_tests`, then two copies against a local `wrangler dev`.

## Bringing up another title

1. Record its System Link traffic (two and three copies), find its search, announcement and game
   ports, and its topology and rates.
2. Write its packet checks from that traffic and its parsers; fuzz host and joiner with them on.
3. Fill in the `GameInfo` hooks; pick its `online_compat` id.
4. Find the screens to reuse for Host Game, Join Game and the code (a title's own lobby, its text
   entry screen, its games list), and hook them; no overlay.
5. Run the server's tests (`npm test` in `signal/`), then two copies of the game against a local
   `wrangler dev`, by code.
