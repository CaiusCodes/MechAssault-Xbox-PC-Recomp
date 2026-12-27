# Multiplayer: how it works now, and a plan (research, 2026-12-08)

What the game's System Link does on the wire, what stops Grinder going past two players, and what could replace the
multiplayer menus. Rev 1 addresses. Measured with two copies on one PC (`scripts\run2.ps1`, Destruction on Colosseum,
one player walking, turning and firing at known times) and `XBE_NETLOG=2`, which now logs every datagram's bytes and,
for the first send of each size, the host call stack; the game DLL exports its functions by guest address
(`__imp__sub_XXXXXXXX`), so the stack names the game's functions that sent it.

## How the game keeps PCs in step

It is not lock-step. Each PC is in charge of its own 'Mech and tells the others where it is:

- In a match each PC sends every other PC one 38-byte datagram every 200 ms (5 a second): its 'Mech's position,
  heading and movement, and the match clock as a float. Walking changed the position bytes in every one; standing
  still sent the same bytes. Nothing else streams: about 200 bytes a second each way per peer.
- A shot rides in that same state datagram (69 bytes while firing), so it leaves on the same 200 ms beat, not when
  it happens. Small 8-byte datagrams acknowledge the guaranteed ones.
- The beat holds at any frame rate (the copies ran at about 145 fps) and on loopback with no delay, so it is a timer,
  not the round trip.
- Sends come from the game's main loop: `0x1604F` -> `0x15444` -> `0x1CBC47` (the session's per-frame update, which
  calls the messaging layer's flush `0x1D9AD0`) -> NAL (`0x1D8BB0` ... `0x1D72A0`), Day 1's "nal" library
  (`C:\src\Core Technology\nal\...`) and `d1Net.cpp`.
- The beat itself: the session (`0x3B5770`) keeps a holder for each networked object it sends (`0x1CB4D0`, a vector at
  session +0x614), with a record for each of up to 16 peers holding a send interval, set to 0.2 s for every peer.
  Every frame `0x1CD260` builds the object's state message (type 0x11 of the game's 45, registered in order at
  `0x3CA240`) and sends it to each peer whose interval has passed (`0x1CD060`, against the game's time at
  `0x38D758`); the messaging layer's own interval is 1 ms, so it flushes at once. Found with `XBE_ICALL_TRACE`
  (`sdk/runtime/cpu/dispatch.cpp`), which logs who calls a function through a pointer.

What follows from it:

- Between updates the other 'Mechs are guessed from their last position and movement, up to 200 ms plus the ping
  old. The higher the ping, the more they slide and snap; a shot also waits up to 200 ms before it leaves.
- A Windows and a Linux player can play together without the floating-point worry noted in
  `DLC_AND_GRINDER.md`: no PC replays another's simulation, so last-bit differences in sin or pow cannot pull them
  apart.
- The bandwidth is tiny, so sending 4 to 6 times as often costs nothing that matters (under 2 KB/s per peer).

The earlier guess in `DLC_AND_GRINDER.md` (a lock-step game where every PC runs the same AI from the shared `rseed`)
was wrong; the `LockStepMessageQueue` in the library is not what carries play.

## Grinder

- Grinder is game type 6, offered only under Local Xbox (the New Game list skips it unless the session mode is 2,
  `0x93A4D`). Local Xbox is one console with two players in a split screen; the engine has two local player slots
  (`net_slot1`, `net_slot2`).
- System Link has no way to share computer-controlled enemies: only each player's own 'Mech is sent. If Grinder were
  simply let through on System Link, each PC would spawn and steer its own waves, and the players would fight
  different enemies.
- So 4-player Grinder over the network needs new netcode: the host runs the waves and the enemies' AI and sends their
  state (position, heading, health, shots) on a channel of the port's own; the other PCs turn their AI off and move
  the enemies from those updates, as the game does for remote players; hits on enemies go to the host. The game's
  8-player session limit does not cover enemies, which is why it needs its own channel.
- 4 players on one PC (four-way split screen) is a different job of similar size: viewports, HUDs, cameras and input
  for four local players in an engine written for two.

## The menus

Multiplayer > System Link is the game's own screens: the Games List (`MAMenuNetLanList`), New Game
(`MAMenuNetNewGame`) and Staging (`MAMenuNetLanLobby`). The port already adds the virtual LAN adapter choice and a
join address (F1 > Game > Internet play), and Online Play over the internet (part 2; its server is not deployed yet:
`kDefaultServer` is empty, so nobody sees Online Play).

## Xbox Live

The game has a whole Xbox Live front end, hidden by the port (Xbox Live is greyed out and moved off the Multiplayer
screen, `src/game/multiplayer_menu.cpp`): Login (`MAMenuOnlineLogin`), the Live lobby, QuickMatch, OptiMatch (a search
with filters), a Staging Area with ready icons, Friends and friend actions, Stats, and Download Content. It runs on
the same Day 1 lobby and netcode as System Link (the "nal" `CLobby` has a LAN mode and an XOnline mode), so play
itself would be the same 5-a-second netcode.

Two ways to bring it back:

- **Join Insignia**, the fan-run Xbox Live replacement, which supports MechAssault on real consoles and xemu. That
  would mean the port speaking the real Xbox Live protocol: console and account sign-in, and Xbox secure networking
  between players. xemu gets this by emulating the console's network chip and running the game's own network code;
  the port replaced that code with PC sockets. It would be months of work with no promise Insignia would accept a PC
  client (it would need their agreement), so I would not plan on it.
- **Answer Xbox Live ourselves (viable).** The game reaches Live only through the Xbox Live library linked into it:
  44 functions it calls, each a thunk "mov ecx, [0x37B52C] (the Live object); jmp member" in the library's export
  order at `0x258140`..`0x25842F` (plus Startup and Cleanup at `0x2585C2` and `0x2586A3`, already replaced), the same
  shape the port's System Link work already decoded for XNet. Replacing them on the port side (sign-in with your profile's name, creating, searching
  and joining matches through the list service, the ping of each game, empty friends and stats at first) brings the
  game's own Live menus back as they looked on the Xbox, for internet play. System Link stays for LAN and virtual LAN.
  Grinder stays Local Xbox only either way.

## Plan

In the order I would do them. Each part is useful alone.

1. **Smoother play (done, branch `research/multiplayer`).** 20 updates a second, always on (j: a fix, not an option;
   `src/common/net_rate.cpp`). Each frame the port sets the holders' intervals from the game's 0.2 to 1/20; no game
   code rebuild. Each PC sends its own 'Mech at its own rate, so an older copy at 5 plays with one at 20. Results at
   the end.
2. **Online Play without a virtual LAN (built on local branch `online/game`; needs the signalling server deployed).**
   The Multiplayer menu's hidden Xbox Live button is ONLINE PLAY (`src/game/multiplayer_menu.cpp`): it leads into the
   game's own System Link screens, and only games hosted from it are listed online; System Link stays this network
   only, so nothing about a LAN player goes out. The signalling server (`online/signal`, a Cloudflare Worker with
   Durable Objects on the free plan, adapted from DW Engine's) lists games and passes connection offers; players
   connect over WebRTC data channels (`online/net`, libdatachannel). Every player is a random stand-in address
   (`10.x.y.z`) to the game, so no game sees a real IP address in its data. The game's own games list is filled from
   the server's (`src/common/online_games.cpp`, `sdk/runtime/xdk/online.cpp`). No accounts (a random guest key per
   install), no join codes (j). Direct Connection only for now, after a one-time warning; the Private Connection
   (Cloudflare TURN relay, relay-only, already built and tested) stays off on the server until j approves it, because
   Cloudflare needs a payment method for TURN (j, 2026-12-09). See `online/README.md`.
3. **The game's own Xbox Live menus, answered by the port (medium to large; replaces a menu of our own).** Identify
   the 44 Live functions the game calls, then answer them: sign-in with the player's profile name, QuickMatch,
   OptiMatch, create match and join through the list service (part 2), the ping of each game, Staging as the game
   draws it. Then friends (by name, through the list service) and stats if wanted; Download Content stays hidden.
   Needs game code rebuilds while identifying them. If it stalls, the fallback is a games browser of our own drawn
   like the F1 menu.
4. **4-player Grinder over System Link (large, uncertain).** First a test (half a day, mostly the game code rebuild):
   let Grinder through on System Link and watch two copies, to see how its waves, lives and end of game behave with
   network players. Then the host-run enemies described above. Weeks, not days, and only worth starting after 1 to 3.
   The same enemy channel would also allow bots in ordinary System Link matches.

Not planned unless you want them: four-way split screen; voice chat (the game has Xbox Communicator voice, which the
port has not tried; Discord does this better); more than 8 players.

## Part 1 results: 20 updates a second

Two copies on one PC, the joining player walking, turning, firing and strafing for 25 s while the host stands. The
host's view of the joining 'Mech (`XBE_NETPOS=1` logs each 'Mech's position every frame) against where the joining
copy itself had it, lined up in time for the least error. The delay counts the half second between the two copies'
starts as `run2.ps1` makes it, so its differences hold better than its values. "Internet" is `XBE_NETSIM=60,20,2` on
both copies (`xdk/xnet.cpp`: each datagram held 60 to 80 ms, 2% dropped).

| | delay before the host shows a move | position error, typical | worst |
|---|---|---|---|
| same PC, 5 a second (original) | about 220 ms | 0.11 | 0.90 |
| same PC, 20 a second | about 40 ms | 0.09 | 0.24 |
| "internet", 5 a second | about 280 ms | 0.08 | 0.70 |
| "internet", 20 a second | about 135 ms | 0.05 | 0.80 |

(Errors in the game's units; a walking 'Mech covers about 22 a second.)

- The other player's 'Mech shows each move 145 to 180 ms sooner, and a shot leaves up to 150 ms sooner (it rides in
  the state datagram, now every 50 ms).
- The game already smooths remote 'Mechs: at 5 a second the host drew no bigger frame-to-frame step than the walking
  'Mech made itself, so the gain is in how current they are, not in visible snapping.
- On the wire: a 38-byte datagram every 50 to 55 ms instead of 200 (the game checks once a frame), about 1.3 KB a
  second each way per peer with the UDP headers. No drops, errors or boots in any run.
- Mixed settings work: with the host at 5 a second and the joining copy at 20 (`XBE_NET_UPDATES=5,20`, one rate for
  each `--instance`), each sent at its own rate, the match ran as usual, and the host showed the joining 'Mech as
  closely as two copies at 20 (about 50 ms, worst error 0.25).
- Not tested: more than two players, and real internet links (the test delay and loss above stand in for them).
