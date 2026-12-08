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

1. **Smoother play (small).** Find the 200 ms beat and make it 50 ms (20 a second) for everyone on the port, then
   compare remote 'Mechs on two copies with a test delay and loss added in `xnet.cpp` (`XBE_NETSIM`, for example
   100 ms and 2%). Needs a game code rebuild to test.
2. **Join without a virtual LAN (medium).** Join codes: the host gets a short code (such as `K7QX`) from the list
   service; a friend types it. The list service also introduces the two PCs so each sends to the other first (UDP hole
   punching), which gets through most home routers without UPnP or forwarded ports. Virtual LAN and direct address
   stay. Needs the list service deployed on your Cloudflare account (free plan, about 10 minutes; I would prepare
   it). A relay for the few networks hole punching cannot get through would need a paid server, so it is left out.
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
