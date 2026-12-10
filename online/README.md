# Online Play: shared networking (proof of concept)

Online Play replaces the original Xbox Live service for the game's own multiplayer menus. Players
find public games through a small signalling server, then connect to each other with WebRTC data
channels. Nothing here is deployed: everything runs on one PC against local stand-ins.

This folder is meant to be reusable by the other recompilation projects. It knows nothing about
MechAssault: a game hands it datagrams of up to 1200 bytes and gets its peers' datagrams back.

## What is in it

| Path | What it is |
| --- | --- |
| `net/session.*` | One game's connections: a full mesh of unordered, unreliable data channels (one per peer), re-dialled without a gap when relay credentials are renewed |
| `net/privacy.*` | The Private Connection checks: what may be sent to a peer, and what a peer may send us |
| `net/signal_client.*` | The WebSocket client for the signalling server |
| `net/relay_seal.*` | End-to-end sealing of the datagrams that go through the room relay (X25519, HKDF-SHA-256, ChaCha20-Poly1305) |
| `signal/` | The signalling server, a Cloudflare Worker with Durable Objects, adapted from DW Engine's (see `signal/README.md` for its attribution, protocol, limits and relay rules) |
| `patches/` | The relay-only ICE policy for libjuice (its pull request #363) and the libdatachannel call that sets it |
| `tests/privacy_test.cpp` | Unit tests for every privacy check |
| `tools/local_turn.cpp` | A local TURN relay (libjuice's) behind a counting proxy, and a stand-in for Cloudflare's credential and analytics APIs |
| `tools/online_peer.cpp` | A test player: hosts or joins, sends synthetic or recorded game traffic, reports what it connected through and what it lost |
| `tools/online_probe.cpp` | A modified client that tries to learn a Private player's real address |
| `tools/poc_tests.py` | Runs every end-to-end scenario and writes `out/poc/results.json` |
| `tools/wsrelay_peers.py` | The room relay's end-to-end test: Direct and Private test players in one game through a local Worker with `WS_RELAY` on |
| `tools/relay_capacity.py` | The Free plan's room relay capacity for 2, 4 and 8 players (an estimate from published limits) |
| `ARCHITECTURE.md` | The shared design for other recomps: what each game provides, limits, budgets, switches |

## Connection modes

* **Private Connection** (relay). Every packet goes through a TURN relay, so other players only
  ever see the relay's address. It never falls back to Direct: with no relay it does not connect.
* **Private Connection through the room** (proof of concept, off unless the server sets
  `WS_RELAY = "on"`). A pair with a Private member runs no WebRTC at all: its datagrams go as
  binary frames over each member's WebSocket to the room, sealed end to end, and the room passes
  them on (`signal/src/wsrelay.ts`). A Private member never gathers or sends an address. The Free
  plan's daily requests bound it (`ARCHITECTURE.md`), and it fails closed when they are spent.
* **Direct Connection**. Peers connect to each other's addresses (public, LAN and IPv6), the way
  System Link does. The game shows a one-time warning that other players will see your IP address.

A Private player is protected by four independent layers:

1. The patched libjuice gathers relay candidates only and never sends connectivity checks from
   the player's own sockets. Stock libjuice does (the leak test's control shows it).
2. The server rewrites a Private player's descriptions and candidates to relay-only.
3. Before anything is sent, `Session` checks every description and candidate it is about to signal,
   and once connected it checks that the selected path's local end is the relay. Any failure stops
   every connection in the game for that player. A build without the patch refuses Private mode.
4. A peer's candidates must be UDP IP addresses (at most 16 per connection). A name would make
   libdatachannel look it up, and a peer's DNS server would then learn about the player.

## Building and running the tests

Needs CMake 3.25+, Ninja, LLVM (clang-cl, lld-link), Python 3.11 and Node 22.

```powershell
cmake -S online -B out/online -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link
cmake --build out/online --target online_tests online_peer online_probe local_turn
cmake -S online -B out/online-stock -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DONLINE_STOCK_LIBJUICE=ON
cmake --build out/online-stock --target online_peer
```

Then, each in its own terminal:

```powershell
out/online/local_turn.exe
```

```powershell
cd online/signal; npm ci; npm run dev:local-relay
```

```powershell
cd online/signal; npx wrangler dev --local --port 8789
```

```powershell
python -I online/tools/poc_tests.py
```

The last runs every scenario; name scenarios to run only those (`python -I online/tools/poc_tests.py private mesh8`).
The server lets one address host 4 games and join 12 a minute, so leave a minute between large batches.
Test players bind to 127.0.0.1, which keeps Windows Firewall from asking about them.

The bandwidth scenarios replay the game's own traffic: `--trace FILE` takes one datagram per line
as `seconds size`, which can be cut from a game run with `XBE_NETLOG=2` (the `xnet: ... sent N of N
to address` lines that are not broadcasts). Traces are derived from play sessions and stay in
`out/`, never in the repository.

## Using it in another recomp

Link `recomp_online` and give it the game's datagrams:

```cpp
online::ClientIdentity me{"MechAssault-Recomp/0.7.2", guestKey}; // guestKey: online::NewGuestKey(), kept
online::SignalClient signal(url, me);          // wss://, the server's certificate checked
// host: signal.Send({{"type","host"}, ...}); join: connect to /join?room=...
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

`sdk/runtime/xdk/online.cpp` (the game side) and `src/common/online_games.cpp` (MechAssault's
games list). When the player picks ONLINE PLAY in the Multiplayer menu, the game's own System Link
screens run over the internet:

* Every player gets a random **stand-in address** (`10.x.y.z`) for the run. The game only ever sees
  stand-ins, in its datagrams and in the XNADDRs it shares, never a real IP address.
* The game's datagrams go to `online::Send` instead of the network. Each goes to its peer over
  the data channels as `[source port, u16 BE][destination port, u16 BE][the game's bytes]`.
* The peers' datagrams reach the game's sockets through in-process queues, one per guest socket
  (`sdk/runtime/xdk/datagram_queue.h`: at most 256 datagrams or 128 KB each, then the newest are
  dropped), with the sender's stand-in address and port. No host socket carries them, so in Online
  Play nothing from the network reaches the game's sockets but what Online Play hands over, and a
  game left or a mode switched clears every queue.
* **The server browser.** A host's PC hands its own game a System Link search every 10 seconds and
  lists the announcement the game answers with (the room's `beacon`). A searching player's PC
  answers the game's own searches from the server's list, each announcement fitted to the search
  it answers (`GameInfo::answer_search`). Joining is the game's own: its first datagram to a
  listed game's stand-in joins that game's room.
* While the server has no relay, Online Play is Direct only, and nothing is sent until the player
  accepts the one-time warning (F1 > Network opens on it). Turning the relay on later changes only
  `privacy=direct` in the host and join requests and the Private checks already here.

Local test: run the relay-off Worker (`npx wrangler dev --local --port 8789`), set
`lobby_url = 'ws://127.0.0.1:8789'` in two copies' `settings.toml`, and start them with
`--instance 1` and `--instance 2`. `XBE_NETLOG=1` logs what Online Play does.
