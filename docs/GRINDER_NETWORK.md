# Grinder over System Link and Online Play (research, 2026-12-11)

Question: can Grinder (game type 6, the co-op survival mode) be played by several PCs over System Link, a virtual LAN
or Online Play, up to 4 players? Rev 1 (`default.xbe` 2003-08-08) addresses throughout. Test-only code on the local
branch `research/grinder-net`; nothing here is on by default.

## Short answer

Not yet. One check hides Grinder outside Local Xbox, and opening it starts a networked Grinder match on both PCs,
but the match isn't shared: each PC runs its own waves, only the host's enemies move, and the host never sends their
movement. The players' own 'Mechs replicate correctly. A virtual LAN is System Link, and Online Play uses the same
menus and game messages, so all three get Grinder at once when System Link Grinder works.

## What the tests showed

Two copies on loopback (`out/test-grinder/run2g.ps1`, host instance 3, joiner instance 4), Grinder on Colosseum,
`XBE_TEST_GRINDER_NET=1`, census of every 'Mech every 2 to 5 s of game time (`XBE_MECHPOS`), datagram bytes
(`XBE_NETLOG=2`); and one copy of Local Xbox Grinder for comparison.

- The gate: the New Game list (0x93A30) skips type 6 unless the session mode (`[0x1CB280()+0x35C]`) is 2, Local
  Xbox. A `[[hook]]` at 0x93A4D lets it through; Grinder then becomes the first (default) game type in System Link's
  New Game screen, and Online Play shows the same screen.
- First run: the joiner crashed about 2 s into the match, right after the host's first spawn message (message 21,
  handler 0x1D0E70): an AI behaviour's shared update (0x1A57D0) read its 'Mech (+0x20) through 0xF1950 without a
  check, and the cloned behaviour had none. A test hook at 0x1A57E0 skips such a behaviour; with it both copies play
  to the end.
- Players: the host's 'Mech (id 261 on the host, 259 on the joiner) and the joiner's (329 on both) stand in the same
  places on both copies, so players replicate as in other modes.
- Enemies: Grinder's waves come from the level's own script (`GRI_Colosseum`), which runs on every PC. Its first
  enemy is a new 'Mech with a local id, 0x80000001, made on each PC. On the host it is a live AI that hunts the
  players; on the joiner the same id is a puppet (flags 0x30000, set by the 'Mech's init 0x100B40 when the PC isn't
  the host), which stands frozen at its spawn point and doesn't show on the radar. The joiner sees the host take
  damage but not the enemy that deals it.
- The host never sends that enemy's state: no state datagram carries 0x80000001. It appears only in the 73-byte
  messages that also carry the host's 'Mech id, the enemy hitting the host about every 2 s.
- The 60 pooled enemy 'Mechs in the level (four groups, ids 32478 to 32954 and others) stand still on both copies.
- In one copy of Local Xbox Grinder, 180 s with the player standing still: only that one enemy (0x80000001) came,
  the next wave seems to wait for it to die.

## The game's own pieces

The game has more host-run enemy netcode than `docs/MULTIPLAYER_PLAN.md` assumed ("only each player's own 'Mech is
sent"), but Grinder doesn't use it for its enemies:

- 'Mech init (0x100B40-0x100B89): a 'Mech that isn't a player's is marked a puppet on a PC that isn't the host;
  on the host it is registered with the session (AddNetObject, interface slot +8, 0x1CB4D0, via 0xCE7F0).
- State message 17: builder 0x1CD260 (interface slot +0x60; MAMech and MAVehicle; skips another PC's objects, flag
  bit 17), handler 0x1CF1D0 (finds a player's 'Mech by player slot, +0x34, else the object by id, +0x38).
- Spawn message 21: 0x1C8000, sent from the spawner (0x12A7B9) when `[0xF0F90()+0x91]` is set and the PC is the
  host; handler 0x1D0E70 clones an MACorporal template on the other PCs (the crash above).
- Fire 18, powerup drop 22 and pickup 23 messages already reach the joiner in Grinder.
- Ids: the world (0x6E6xx) hands out network ids from 0x100 and local ids from 0x80000000; Grinder's enemies get
  local ids, which only match between PCs while both scripts make enemies in the same order.

## What 4-player Grinder over the network would take

1. Keep the gate hook and the crash guard (done for testing).
2. Host sends each live enemy's state; the other PCs move their puppets from it (the state message and its handler
   exist; Grinder's enemies are never registered for sending). Enemies must be matched by something both PCs agree
   on, not the local id alone.
3. One authority for enemy health and death: hits from every PC go to the host, the host's deaths reach the other
   PCs, so every PC's wave script advances together (or only the host runs the waves and spawns on the others).
4. Waves, score, lives and end of game checked with network players; Grinder was made for 1 or 2 players on one
   console (Local Xbox), System Link takes up to 8 (2 per PC).
5. Tests: 2, 3 and 4 copies through several waves, then a real two-PC match over a virtual LAN and over Online Play.

Estimate: a first visible result (the joiner sees the host's enemy move) in a few days; a playable two-PC Grinder in
about one to two weeks; 4 players and Online Play mostly testing after that. Uncertain: the wave script may keep
more per-PC state than found so far.

## Test tools on this branch

- `[[hook]]` 0x93A4D `MechAssaultGrinderNetGate` (XBE_TEST_GRINDER_NET), `[[hook]]` 0x1A57E0
  `MechAssaultGrinderAiGuard`, both in `src/game/grinder_net.cpp`.
- `XBE_MECHPOS=<ms>` logs every 'Mech in the world's id table (`XBE_MECHPOS_ALL`: every object, with its vtable;
  the type name is the string slot 4 of the vtable returns).
- `XBE_ICALL_TRACE_MAX` and the arguments in the indirect-call trace (`sdk/runtime/cpu/dispatch.cpp`).
- Pad scripts: a stick line is `<seconds> ly <hold ms> <value>`; a small value (4000) is inside the dead zone.
