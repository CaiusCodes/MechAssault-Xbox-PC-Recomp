# Grinder over System Link and Online Play (2026-12-11)

Question: can Grinder (game type 6, the co-op survival mode) be played by several PCs over System Link, a virtual LAN
or Online Play, up to 4 players? Rev 1 (`default.xbe` 2003-08-08) addresses throughout. Code in
`src/game/grinder_net.cpp`, hooks in `config/mechassault.toml`, the enemies' send rates in `src/common/net_rate.cpp`;
built on the Online Play work (local branch `research/grinder-net`, on top of `online/codes`).

## Short answer

Yes, with five fixes, now always on (they were behind a test switch, `XBE_TEST_GRINDER_NET`, while being found;
what they change happens only in a networked Grinder, except two that take steps the game takes elsewhere). With them, two
copies over System Link play one shared Grinder match: the host runs the waves and every enemy, the other PCs see the
same enemies move, fire and die, anyone's hits count, kills are credited to whoever made them, and the match ends for
everyone together when every player is down. A virtual LAN is System Link, and Online Play uses the same menus and
game messages, so all three get Grinder at once.

## What was wrong, and the fixes (Rev 1, all in `config/mechassault.toml` and `src/game/grinder_net.cpp`)

1. Grinder isn't offered outside Local Xbox: the New Game list (0x93A30) skips game type 6 unless the session mode
   (`[0x1CB280()+0x35C]`) is 2. Hook 0x93A4D `MechAssaultGrinderNetGate` lets it through.
2. The host stopped sending each enemy after one update. The host gets its own state messages (17) back, and the
   handler 0x1CF1D0 calls RemoveNetObject (0x1CF309, via 0xCE820 to 0x1C9CA0) for any object that isn't a player's
   'Mech, so the enemy left the host's send list at once. Hook 0x1CF309 `MechAssaultGrinderOwnState` ignores a state
   for an object this PC runs itself (neither flag 0x10000 nor 0x20000).
3. The other PCs' copy of a new enemy was half made. The spawn message's handler (21, 0x1D0E70) clones the template
   but skips a step the host's spawner does (0x12A4AD): copy the paint scheme (+0x9B0, e.g. "MP08", with 0x14980).
   Without it the clone asked for the model `uller.node` instead of `uller_low_MP08.node`, the model lookup
   (0x108420) failed, the 'Mech's init (vtable +0x24) failed, and the clone stayed switched off with no model, so it
   stood frozen and never showed on the radar. Hook 0x1D0F14 `MechAssaultGrinderSpawnPaint` copies it before the
   clone's init. (The guard 0x1A57E0 `MechAssaultGrinderAiGuard`, for an AI behaviour without its 'Mech, fixed the
   crash this caused before; it is kept as a safety net.)
4. Bandwidth: the host also registers the level's 60 waiting templates. `src/common/net_rate.cpp` sends a switched-off
   object (flag 0x10) every 10 s and a spawned enemy (local id from 0x80000000) 10 times a second: the host sends
   about 1.4 KB/s to each player (it was about 36 KB/s), the joiner about 0.7 KB/s.
5. Enemy kills were never counted. A kill report (net interface +0x28, 0x1CA1C0) credits a Grinder enemy's kill to
   the killer only in session mode 2 (0x1CA244); in any other mode it only sends the kill message (24), whose handler
   (0x1D1660) does nothing when the one killed isn't a player. Hook 0x1D16AB `MechAssaultGrinderKillCredit` gives the
   killer the enemy kill (stat 2, via 0xF1340) on every PC that gets the message, the sender included. The host's
   score update (message 11, every 10 s: score, deaths, enemy and friendly kills) keeps every PC's copy equal anyway.
   The Game Over screen's Kills column is frags (stat 4: enemy kills less friendly kills and suicides), as on one
   console.

6. An enemy's shield and limp stayed on the host (2026-12-31, issue #8). The defense message (13) and the damage
   message name a player's slot, which an enemy hasn't got, so the other PCs never saw an enemy Ragnarok's shield or a
   'Mech limp after it lost a leg. The enemy's state message (17) now carries both in its byte +0x31, which the game
   uses only for a dying 'Mech: 0x80 (the byte holds these bits), 0x01 defense on, 0x02 and 0x04 the legs destroyed.
   Hook 0x1CD46C `MechAssaultEnemyStateSend` writes it on the host, hook 0x1CF6CF `MechAssaultEnemyStateTake` takes it
   on the others: the defense through the game's own switch ('Mech vtable +0xAC, "from the network"), the legs into
   +0x8A8 and +0x8A9. The message keeps its size. Two copies, a Ragnarok for 34 s: the same state on both in 81 of 84
   samples, the other three within one update of a change.

What already worked without changes: the players' own 'Mechs; fire (18), powerup drops (22) and pickups (23); the
host deciding enemy health and death (a joiner's shots reach the host's enemy as replicated fire; the host's death
reaches the others about 0.1 s later); the next wave arriving on every PC as a spawn message (the joiner's spawners
never spawn on their own: 0x12A2EB); one life each and the end of the match when every player is down, as on one
console.

## What the tests showed

Copies on one PC over loopback System Link (`out/test-grinder/run2g.ps1`: host instance 3, joiner 4, `-EnvA`/`-EnvB`
for one copy only; `run_many.ps1 -Count 4 -Env ...` for more), Grinder on Colosseum, a census of every 'Mech
(`XBE_MECHPOS`) and the datagrams (`XBE_NETLOG=2`), test bots (`XBE_TEST_BOT`) instead of people.

Before the fixes: the joiner crashed on the first spawn message; with the crash guard, the joiner's copy of each
enemy stood frozen at its spawn point (flags 0x30000, not on the radar) while the host's hunted the players, and no
state datagram ever carried the enemy (only the 73-byte hit messages did).

After them:

| Run | Setup | Result |
| --- | --- | --- |
| sl_grinder14 | 2 copies, paint fix | the joiner's enemy initialises (flags 0x30CA8), follows the host's within about 0.5 units, shows red on its radar; no crash |
| sl_grinder15 | 2 copies, rate policy | host 29.6 datagrams/s and 1386 B/s to the joiner; joiner 20.2/s, 741 B/s; the copies within 0.1 to 4.2 units |
| sl_grinder16 | host sweeps fire | the host kills enemy 1 at 281 s; "MechWarrior died." on both; enemy 2 spawns on both |
| sl_grinder22 | host idle, bot on the joiner | the joiner's bot kills enemies 1 and 2; the host decides both deaths, the joiner's copies go about 0.1 s later; enemy 3 comes on both; the enemy's fire damages the joiner |
| sl_grinder23, 24 | bots on both, or the host only | both PCs show the same Game Over screen once both players are down (one life each, as on one console), but 0 kills |
| sl_grinder25 | kill credit fix | the host's kill is reported once (session mode 0, type 6) and credited to its player on both PCs |
| local_bot3 | one copy, Local Xbox, with the fix's env set | Kills 1, Deaths 1: no double credit on one console |
| sl4_grinder1 | 4 copies (instances 3 to 6), a bot on each, 900 s | no crash; all four players on every copy; five enemies in turn, each spawned and removed on all four within 0.4 s; every kill credited once and the same stats on all four (two players with 2 enemy kills each, one of them also a friendly kill and a suicide); the same Game Over screen on all four when the last player went down at about 415 s |
| sl4_release1 | 4 copies, no test switch (the fixes always on), a bot on each | Grinder offered and started as before; no crash; two enemies spawned and killed on all four; the same stats on all four; the host sends each player about 27 datagrams and 1.4 KB a second |

## The game's own pieces

The game has host-run enemy netcode that `docs/MULTIPLAYER_PLAN.md` didn't expect ("only each player's own 'Mech is
sent"); Grinder needed only the fixes above to use it.

- 'Mech init (0x100B40-0x100B89): a 'Mech that isn't a player's is marked a puppet (flags 0x30000) on a PC that isn't
  the host; on the host it is registered with the session (AddNetObject, interface slot +8, 0x1CB4D0, via 0xCE7F0).
- State message 17: builder 0x1CD260 (interface slot +0x60; MAMech and MAVehicle; skips another PC's objects, flag
  bit 17), handler 0x1CF1D0 (finds a player's 'Mech by player slot, +0x34, else the object by id, +0x38).
- Spawn message 21: 0x1C8000, sent from the spawner (0x12A7B9) when `[0xF0F90()+0x91]` is set and the PC is the
  host; handler 0x1D0E70 clones the template on the other PCs with the host's id. Spawners on the other PCs run only
  their after-steps (0x12A2EB), so enemies exist there only through this message and the ids always match.
- Kill report: net interface +0x28 (0x1CA1C0: victim, ?, killer, ?) builds message 24 (victim's player slot +0x20,
  killer's +0x1C); handler 0x1D1660. Player stats: the player's +0xEC (vtable 0x31C630, value i at +4+4i; names at
  0x375048: 1 friendly kills, 2 enemy kills, 3 kills, 4 frags, 5 deaths, 6 killed self, 18 score); add with 0xF1340.
  Message 11 (0x1C6130) carries the host's score, deaths and kills for every player every 10 s.
- 'Mech: legs heading at frame (+0xA0) +0x74 in degrees, torso twist +0x2B0 in degrees (the world's angle is
  atan2(dx, dz)); dead when +0x8C0 is 1 (time at +0x8AC), removed by the world 2 to 3 s later. Health lives in its
  damage components, not in the 'Mech.

## Still to do

1. A real match between PCs: two PCs over a LAN or a virtual LAN, then Online Play by pass code (nothing found that
   would differ: same menus, same messages).
2. People instead of bots, a few full matches, and the other Grinder arenas.
3. Done: the test switch and the temporary traces (kill reports, stat changes, an enemy's destructor, the
   indirect-call trace's arguments) are gone; Grinder is offered in System Link's and Online Play's New Game list,
   as its first entry.

## Test tools

- `XBE_TEST_BOT=<s>`: from that many seconds after the first pad poll this PC's player turns toward the nearest live
  enemy, walks to it while far and fires while roughly facing it (`XBE_TEST_BOT_SIGN=-1` flips the torso twist).
- `XBE_MECHPOS=<ms>` logs every 'Mech in the world's id table, with `mechstats` (kills, deaths, score) for players
  (`XBE_MECHPOS_ALL`: every object); `XBE_MECHDUMP` dumps 0xA00 bytes of each 'Mech in play.
- Pad scripts: a stick line is `<seconds> ly <hold ms> <value>`; a small value (4000) is inside the dead zone.
