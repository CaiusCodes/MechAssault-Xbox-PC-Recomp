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
- Events such as a shot (a 67-byte datagram) leave on the same 200 ms beat, not when they happen. Small 8-byte
  datagrams acknowledge the guaranteed ones.
- The beat holds at any frame rate (the copies ran at about 145 fps) and on loopback with no delay, so it is a timer,
  not the round trip.
- Sends come from the game's main loop: `0x1604F` -> `0x15444` -> `0x1CBC47` (the session's per-frame update, which
  calls the messaging layer's flush `0x1D9AD0`) -> NAL (`0x1D8BB0` ... `0x1D72A0`), Day 1's "nal" library
  (`C:\src\Core Technology\nal\...`) and `d1Net.cpp`.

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
join address (F1 > Network) and a game list service for internet games (`tools/lobby`, not deployed yet:
`kDefaultLobby` is empty, so nobody sees online games).

## Plan

In the order I would do them. Each part is useful alone.

1. **Smoother play (small).** Find the 200 ms beat and make it 50 ms (20 a second) for everyone on the port, then
   compare remote 'Mechs on two copies with a test delay and loss added in `xnet.cpp` (`XBE_NETSIM`, for example
   100 ms and 2%). Needs a game code rebuild to test.
2. **Join without a virtual LAN (medium).** Join codes: the host gets a short code (such as `K7QX`) from the list
   service; a friend types it. The list service also introduces the two PCs so each sends to the other first (UDP hole
   punching), which gets through most home routers without UPnP or forwarded ports. Virtual LAN and direct address
   stay. Needs the list service deployed on your Cloudflare account (free plan, about 10 minutes; I would prepare
   it). A relay for the few networks hole punching cannot get through would need a paid server, so it is left out.
3. **New multiplayer menus in the game's look (medium to large).** Replace the Games List with our own browser: LAN,
   virtual LAN and online games together, ping, players, map and mode, version, a join code box, and game setup on
   one screen, drawn like the F1 menu and driven by controller, keyboard or mouse. It hands the game's own Staging and
   match code the chosen game, so the parts that keep players in step stay the game's. Replacing Staging too (our own
   ready list, 'Mech choice, text chat) can follow once the first part is solid.
4. **4-player Grinder over System Link (large, uncertain).** First a test (half a day, mostly the game code rebuild):
   let Grinder through on System Link and watch two copies, to see how its waves, lives and end of game behave with
   network players. Then the host-run enemies described above. Weeks, not days, and only worth starting after 1 to 3.
   The same enemy channel would also allow bots in ordinary System Link matches.

Not planned unless you want them: four-way split screen; voice chat (the game has Xbox Communicator voice, which the
port has not tried; Discord does this better); more than 8 players.
