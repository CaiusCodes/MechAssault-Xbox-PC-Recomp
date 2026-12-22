# Grinder+ (Rev 1)

Grinder in waves, as a game type of its own beside Grinder on the same two arenas (Colosseum, River City), for one
player, two on one PC or up to four over LAN / Virtual LAN. The original Grinder is not changed. Code in
`src/game/grinder_plus.cpp` (the match) and `src/game/grinder_plus_menu.cpp` (New Game), hooks in
`config/mechassault.toml`. The research behind it is `FOUR_FEATURES.md` on the local branch `research/four-features`.

## Playing it

New Game, Local or LAN: Game Type **Grinder+**, right after Grinder. **Wave Options** (A on that row, or X anywhere on the
screen) turns the screen's six rows into:

| Option | Choices | Default |
| --- | --- | --- |
| Start Wave | 1, 2, 3, 5, 8, 10, 15, 20, 25, 30 | 1 |
| Enemies (in wave 1; each wave after it has one more) | 1 to 6, 8, 10, 12, 15 | 3 |
| Difficulty | Easy, Normal, Hard, Extreme | Normal |
| Respawns | Never, Next wave, Always | Next wave |
| Repairs (after each wave) | None, Half, Full | Full |
| Bosses | None, every 10, 5 or 3 waves | every 5 |

A or B goes back. The options are kept for the next time, like the last hosted game type and arena.

- A wave ends when every enemy in it is destroyed; the next comes 9 seconds later. At most 12 enemies are on the field
  at once, the rest come as those fall, and a wave has at most 40.
- The 'Mechs are drawn at random from the arena's own ten, light ones first; a heavier one joins the draw with each wave,
  and from wave 8 on the lightest leave it. A boss is an Atlas, the next one a Ragnarok, with 2.5 times the health.
- Every enemy has 4 % more health per wave, up to twice. Difficulty scales health (0.75, 1, 1.15, 1.3), rate of fire, the
  pause between shots and accuracy, with the steps the campaign's own difficulty takes.
- "Next wave": a destroyed player comes back once the wave is cleared. "Never" is the original's rule (one life, then
  watching). The match ends when everybody is down, except with "Always", where it goes on until the players leave.
- On screen: the wave and how many of its enemies are left, or the seconds to the next one. Game Over says how far you got.
- The best wave cleared is kept for each arena and each set of options in `settings\grinder_plus.toml`, on every PC of the
  match. New Game shows it in the help line. The game's own saves are not touched.

Everybody in a LAN match needs a version with Grinder+. An older copy can still join (it takes the game for a Grinder
game) but would show no waves and wrong enemy health.

## How it works

- **It is the game's type 6 (Grinder)** with its options packed into the "points" number of the match settings, which
  Grinder leaves at 0 (0x1CC679). The host announces that number with the game and every PC reads it back with the
  game's own 0x1C7500, so nothing new goes over the network. `Options::Pack`: 0x5A in the top byte, unknown bits refused.
- **Waves:** the host makes each enemy at one of the arena's spawners with the steps the spawner's own update takes for one
  'Mech (0x12A3C9 to 0x12A7E5) and tells the others with the game's spawn message (21). That message's spawner word
  carries the wave, its size and whether this one is the boss; the handler only looks a spawner up with it and does
  without when there is none. The arena's own spawners are kept quiet (0x12A2EB).
- **Each PC counts by itself** what is left of the wave, shows it, and repairs the players' 'Mechs 3 seconds after the last
  enemy fell (it blows up first, which costs whoever stands near up to half an Atlas).
- **Enemy health** is scaled on every PC alike; how well enemies fight only matters on the host, which runs them.
- **Respawns** are the game's own (the byte for type 6 in 0x109E30's table), held during a wave for "Next wave" (0xFF713).
- **An enemy that gets nowhere for 45 seconds** with no player within 300 units is put at another gate, so a wave can
  always be finished.
- **In New Game** GRINDER+ is a second entry of type 6 in the type list (0x93A7D). The options borrow the rows' lists and
  give them back before the screen acts on A, B or Start (0x94240).
- **A crash of the game's AI** met on the way is guarded (0x1A3154): an enemy whose weapon in use was of an unexpected kind
  overwrote a return address on the stack.

## Tests

`XBE_GRINDER_PLUS=start,enemies,difficulty,respawn,repairs,bosses` makes any Grinder this PC hosts a Grinder+ one.

