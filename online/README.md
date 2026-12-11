# Online Play: shared networking

Online Play replaces the original Xbox Live service for the game's own multiplayer menus. A host
gets a seven-character pass code from a small signalling server and shares it however they like; a
player who types it joins that game, and the players then connect to each other directly with
WebRTC data channels (encrypted with DTLS). Nothing here is deployed: it runs on one PC against a
local copy of the server.

This folder is meant to be reusable by the other recompilation projects. It knows nothing about
MechAssault: a game hands it datagrams of up to 1200 bytes and gets its peers' datagrams back.

## What is in it

| Path | What it is |
| --- | --- |
| `net/session.*` | One game's connections: a full mesh of unordered, unreliable data channels (one per peer) |
| `net/privacy.*` | The checks of what a peer may send this PC to connect to (UDP IP addresses only, never names) |
| `net/signal_client.*` | The WebSocket client for the signalling server, with its certificate checked |
| `net/trust_store.*` | The roots a wss:// server's certificate is checked against (`tools/cloudflare_roots.mjs` refreshes them) |
| `signal/` | The signalling server, a Cloudflare Worker with Durable Objects, adapted from DW Engine's (see `signal/README.md` for its attribution, protocol and limits) |
| `patches/` | libdatachannel: check the server's certificate on Windows too |
| `tests/privacy_test.cpp` | Unit tests for the candidate checks |
| `ARCHITECTURE.md` | The shared design for other recomps: what each game provides, limits, budgets, switches |

## How players connect

Directly, the way System Link does: each pair connects to each other's own addresses (public, LAN
and IPv6), found by ICE with STUN. Nothing is sent until the player accepts a one-time warning that
the other players will see their IP address. A pair that cannot reach each other does not connect,
and the game says so in its own words; in Online Play it also suggests System Link over a virtual
LAN. There is no relay (j, 2026-12-10). The research into relays (TURN, and datagrams sealed end
to end over the room's WebSocket), with its patches, tools and tests, is kept on the local branch
`archive/online-public-list-relay`.

A peer's candidates must be UDP IP addresses (at most 16 per connection). A name would make
libdatachannel look it up, and a peer's DNS server would then learn about the player.

## Building and running the tests

Needs CMake 3.25+, Ninja, LLVM (clang-cl, lld-link) and Node 22.

```powershell
cmake -S online -B out/online -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link
cmake --build out/online --target online_tests
out/online/online_tests.exe
```

```powershell
cd online/signal; npm ci; npm test
```

The game's own end-to-end tests run two or three copies on one PC against a local server
(`npx wrangler dev --local --port 8789` in `online/signal`, see How MechAssault uses it).

## Using it in another recomp

Link `recomp_online` and give it the game's datagrams:

```cpp
online::ClientIdentity me{"MechAssault-Recomp/0.7.2", guestKey}; // guestKey: online::NewGuestKey(), kept
online::SignalClient signal(url, me);          // wss://, the server's certificate checked
// host: signal.Send({{"type","host"}, ...}); join: connect to /v1/join/CODE
auto session = online::Session::Create(signal, config, welcome);
session->OnData([](const std::string &peer, const std::byte *data, size_t size) { /* to the game's socket */ });
session->Broadcast(data, size);                // to every open peer
// every frame or so, on the network thread:
while (auto message = signal.Next({})) session->Handle(*message);
session->Tick();
```

`SignalClient` checks a wss:// server's certificate against the system's roots plus the roots
Cloudflare's certificates chain to (`net/trust_store.cpp`; refresh `net/cloudflare_roots.inc` with
`tools/cloudflare_roots.mjs`). Stock libdatachannel never checks on Windows; our small patch makes
it check when it is given roots. ws:// is refused for anything but this PC.

All connection work, received data included, happens on the thread that calls `Handle` and `Tick`.
libdatachannel's own threads only queue what happened, so nothing waits on the game.

What stays per game: how its datagrams map to peers (MechAssault's xnet layer), its menus, and
its packet checks.

`SessionConfig::wake` and `SignalClient`'s third argument are called (on libdatachannel's threads,
outside any lock) whenever there is something to handle, so a network thread can sleep on a
condition variable instead of polling.

## How MechAssault uses it

`sdk/runtime/xdk/online.cpp` (the game side), `src/game/online_menu.cpp` (its screens) and
`src/common/online_games.cpp` (the games list). ONLINE PLAY in the Multiplayer menu leads to HOST
GAME and JOIN GAME; the game's own System Link screens do the rest:

* Every player gets a random **stand-in address** (`10.x.y.z`) for the run. The game only ever sees
  stand-ins, in its datagrams and in the XNADDRs it shares, never a real IP address.
* The game's datagrams go to `online::Send` instead of the network. Each goes to its peer over
  the data channels as `[source port, u16 BE][destination port, u16 BE][the game's bytes]`.
* The peers' datagrams reach the game's sockets through in-process queues, one per guest socket
  (`sdk/runtime/xdk/datagram_queue.h`: at most 256 datagrams or 128 KB each, then the newest are
  dropped), with the sender's stand-in address and port, and pass the same packet checks as the
  LAN's. In Online Play nothing from the network reaches the game's sockets but what Online Play
  hands over, and a game left or a mode switched clears every queue.
* **Host Game** takes the game's own setup and Staging, which shows the code. **Join Game** asks for
  the code on the game's keyboard; the games list then shows and joins that code's game only. The
  host's PC hands its own game a System Link search now and then and gives the room the
  announcement it answers with; the joiner's PC answers its game's searches with it.
* System Link never starts any of this: it stays on the LAN (or a virtual LAN) with no server.

Local test: run the Worker (`npx wrangler dev --local --port 8789 --var ADDRESS_SECRET:local
LOCAL_TEST_LOOPBACK:allow STUN:none` in `online/signal`), set `lobby_url = 'ws://127.0.0.1:8789'`
in the copies' `settings.toml`, and start them with `--instance 3`, `--instance 4` and so on.
`XBE_NETLOG=1` logs what Online Play does, the host's code included.
