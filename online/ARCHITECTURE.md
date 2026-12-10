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
recomp_online (shared)  net/session.* (mesh), net/signal_client.*, net/privacy.*, net/relay_seal.*
   | WebRTC data channels (Direct) or sealed frames over the room's WebSocket (Private, room relay)
   v
signalling server       signal/: one Worker, a Durable Object per room, one for the public list
```

The game never sees a real address: its own address and its peers' are stand-ins the server checks
(`limits.ts validStandIn`). Peers' datagrams reach the game's sockets through in-process queues
(`xdk/datagram_queue.h`), never through a host socket, so nothing from the network reaches the game
except what Online Play hands it.

## What each game provides

| Piece | Where | What it is |
| --- | --- | --- |
| `GameInfo::online_compat` | the title's `src/` | Which copies can play together: `<title>-<release>`, e.g. `mechassault-rev1`. A content change that breaks compatibility (DLC maps, a patch) gets a new id. The server only pairs equal ids. |
| `GameInfo::games_port` | same | The UDP port of the title's game search and announcement (MechAssault: 1001). |
| `GameInfo::answer_search` | same | Fits a listed announcement to one search (copy the search's id and clock, put in the host's stand-in). Null: the title has no server browser and joins by other means. |
| `GameInfo::online_build` | same | Raised by every release that fixes a hole in the title's netcode. The server's `MIN_BUILD` turns older builds away. |
| Packet checks | `src/common/datagram_check.*` | Every datagram from the network is checked before the guest sees it: size, the title's own framing, counts and lengths the original code trusts. Written from the title's real traffic and its parsers, one regression test per hole. MechAssault's: `AnnouncementOk`, `SearchOk`, `GameMessageOk`. |
| Topology | the title's traffic | Measure before choosing. MechAssault's System Link is a full mesh (every PC to every other, about 6 datagrams a second per pair, 20 with the smoother-play fix). A title with a host star needs nothing different here, but its relay budget is lower. |

## What is shared

* **Session** (`net/session.*`): a full mesh. Direct pairs get one unordered, unreliable data
  channel each. A pair with a Private member goes through the room (below) when the server offers
  it, else through TURN (kept, switched off). All work happens on the thread that calls `Handle`
  and `Tick`.
* **Privacy checks** (`net/privacy.*`): a peer's candidates must be UDP IP literals of an address a
  peer can be at (no names, no loopback, multicast, broadcast or unspecified addresses). Private
  members never send an address.
* **The room relay** (proof of concept, `signal/src/wsrelay.ts`, `net/relay_seal.*`): Private
  members' datagrams go as binary frames over the room's WebSocket, sealed end to end
  (X25519, HKDF-SHA-256, ChaCha20-Poly1305). A Private member runs no ICE, so it has no address to
  leak. It is off unless the server sets `WS_RELAY = "on"`.
* **Signalling server** (`signal/`): guest keys instead of accounts (a keyed hash is all the server
  keeps), stand-in addresses, the public list, per-address limits, the switches below.

## Limits and budgets

| Limit | Value | Where |
| --- | --- | --- |
| A game datagram | 1200 bytes | `session.h kMaxGameMessage` |
| Received from one member | 200 datagrams and 64 KB a second | `online.cpp` |
| Waiting datagrams per guest socket | 256 or 128 KB | `datagram_queue.h` |
| Signals from one member | 600 per 10 minutes | `limits.ts SIGNAL_BUDGET` |
| Relay, per member and second | 200 frames, 1,400 datagrams, 448 KB; 400 frames cuts it off | `wsrelay.ts` |
| Relay, all rooms, per UTC day | 1,200,000 frames (60% of the Free plan's requests) | `WS_RELAY_DAILY_FRAMES` |
| Callers | per IPv4 address, per IPv6 /64 | `limits.ts limitedAddress` |

**One account, one allowance.** The Workers Free plan's 100,000 requests a day (Durable Object
requests, WebSocket messages at 20 to 1) belong to the account. A second Worker for another game on
the same account shares them: it is not a second allowance. One Worker can serve every game (the
compatibility id keeps their lists apart), which is simpler to run; separate accounts would be
separate allowances, but each needs its own owner and upkeep.

Room relay capacity on the Free plan (estimates from published limits, `tools/relay_capacity.py
--reserve 0.4`; all pairs relayed, 20 updates a second, the server's default budget of 60% of the
requests, so 40% stay for matchmaking):

| Players | Frames a second (batched) | Relayed match-hours a day, batched | Unbatched |
| --- | --- | --- | --- |
| 2 | 40 | 8.3 | 8.3 |
| 4 | 80 | 4.2 | 1.4 |
| 8 | 160 | 2.1 | 0.3 (over one room's soft limit of 1,000 requests a second) |

Batching (one frame per update, one entry per other member) is what makes 4 and 8 players
possible; the session batches by itself.

## Switches (server variables)

| Variable | Effect |
| --- | --- |
| `ONLINE_SWITCH = "off"` | Emergency stop: nothing is listed, hosted or joined; running rooms close. |
| `MIN_BUILD` | Builds below it meet nobody (after a security fix). |
| `NOTICE` | One line the games show while paused or too old. |
| `RELAY_SWITCH` | TURN credentials (Cloudflare Realtime). Off; needs a payment method, which is not wanted. |
| `WS_RELAY`, `WS_RELAY_DAILY_FRAMES` | The room relay and its daily budget. Off. |
| `LOCAL_TEST_LOOPBACK = "allow"` | Local tests only (every test player on 127.0.0.1). Never set on a deployed server. |

## What the server is trusted with

The server hands out the stand-ins, the relay keys and (Direct) the WebRTC fingerprints, so a
changed server could impersonate members of rooms opened after the change. It never sees a guest
key (only a keyed hash), a Direct member's address is in its memory only while signalling passes
through, and sealed relay datagrams are opaque to it. TLS to it is checked against the system roots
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
  switch, build, run `online_tests` and `relay_seal_tests`, then two copies against a local
  `wrangler dev`.

## Bringing up another title

1. Record its System Link traffic (two and three copies), find its search, announcement and game
   ports, and its topology and rates.
2. Write its packet checks from that traffic and its parsers; fuzz host and joiner with them on.
3. Fill in the `GameInfo` hooks; pick its `online_compat` id.
4. Run the local tests: `tools/poc_tests.py`, `tools/wsrelay_peers.py`, then two copies of the game.
5. Work out its relay budget from its rate and topology before turning the relay on for it.
