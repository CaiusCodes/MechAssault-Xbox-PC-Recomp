# Grinder+ (Rev 1)

Grinder in waves, as a game type of its own beside Grinder on the same two arenas (Colosseum, River City), for one
player, two on one PC or up to four over LAN / Virtual LAN. The original Grinder is not changed. Code in
`src/game/grinder_plus.cpp` (the match) and `src/game/grinder_plus_menu.cpp` (New Game), hooks in
`config/mechassault.toml`. The research behind it is `FOUR_FEATURES.md` on the local branch `research/four-features`.

## Playing it

New Game, Local or LAN: Game Type **Grinder+**, right after Grinder. **Wave Options** (A on that row, or X anywhere on the
screen) turns the screen's six rows into the options, on two pages; X turns the page:

| Option | Choices | Default |
| --- | --- | --- |
| Start Wave | 1, 2, 3, 5, 8, 10, 15, 20, 25, 30 | 1 |
| Enemies (in wave 1; each wave after it has one more) | 1 to 6, 8, 10, 12, 15 | 2 |
| Difficulty | Easy, Normal, Hard, Extreme | Normal |
| Respawns | Never, Next wave, Always | Next wave |
| Repairs (after each wave) | None, Half, Full | Full |
| Bosses | None, every 10, 5 or 3 waves | every 5 |
| 'Mechs (page 2) | Lighter first, Any | Lighter first |
| At Once (page 2) | 12, 16, 20, 24 | 12 |

A or B goes back. The options are kept for the next time, like the last hosted game type and arena.

- A wave ends when every enemy in it is destroyed; the next comes 9 seconds later. At most 12 enemies are on the field
  at once (At Once: up to 24), the rest come as those fall, and a wave has at most 40.
- The 'Mechs are drawn at random from the arena's own ten, light ones first; a heavier one joins the draw with each wave,
  and from wave 8 on the lightest leave it. With 'Mechs: Any, every wave draws from all ten, the Ragnarok too. A boss is an Atlas, the next one a Ragnarok, with 2.5 times the health.
- Every enemy has 4 % more health per wave, up to twice. Difficulty scales health (0.75, 1, 1.15, 1.3), rate of fire, the
  pause between shots and accuracy, with the steps the campaign's own difficulty takes.
- "Next wave": a destroyed player comes back once the wave is cleared. "Never" is the original's rule (one life, then
  watching). The match ends when everybody is down, except with "Always", where it goes on until the players leave.
- On screen: the wave and how many of its enemies are left, or the seconds to the next one. Game Over says how far you got.
- The best wave cleared is kept for each arena and each set of options in `settings\grinder_plus.toml`, on every PC of the
  match. New Game shows it in the help line. The game's own saves are not touched.

Everybody in a LAN match needs a version with Grinder+. An older copy can still join (it takes the game for a Grinder
game) but would show no waves and wrong enemy health.

Asked for by a player on issue #8 (2026-12-31): a random order of 'Mechs from the start, and more than 12 at once.

## How it works

- The two options of page 2 are bits 18 to 20 of the number, 0 by default: a number from before them, and the best waves
  kept for it, stay the same. An older copy refuses a number with them set (no Grinder+ on that copy).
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
- **Enemies come for the players.** An AI 'Mech that does not see its target follows the arena's map of ways (0x1B6F26),
  which had four things in the way, each seen to on the host and only in Grinder+:
  - it asked for a way only within 30 units of a place on the map: 250 now (0x1B6F7D);
  - the Colosseum's six gates are not joined to the arena's floor on the map (their doors were shut when it was made), so
    enemies stood at the wall inside. Each gate is joined through its door, whose two triggers say where it is (`JoinWays`);
  - a place on the way counts as reached within 10 units, and an enemy kept off one circled it: near is enough after 3
    seconds (0x1A3768);
  - some steps on the map lead up banks too steep for a 'Mech. An enemy stopped at one for 4 seconds strikes it off the map
    and looks for another way (`TurnBack`), until the level is loaded again.
- **An enemy that gets nowhere for 45 seconds** with no player within 300 units is put at another gate, so a wave can
  always be finished.
- **In New Game** GRINDER+ is a second entry of type 6 in the type list (0x93A7D). The options borrow the rows' lists and
  give them back before the screen acts on A, B or Start (0x94240).
- **A crash of the game's AI** met on the way is guarded (0x1A3154): an enemy whose weapon in use was of an unexpected kind
  overwrote a return address on the stack.

## Tests

`XBE_GRINDER_PLUS=start,enemies,difficulty,respawn,repairs,bosses` makes any Grinder this PC hosts a Grinder+ one, without
the menus (difficulty 0 to 3; respawn 0 never, 1 next wave, 2 always; repairs 0 none, 1 half, 2 full; bosses 0 none, 1 to 3
every 10, 5, 3 waves). The log has a line for each wave, enemy and announcement (`grinder+:`).

Run on one PC with copies of the game and test players, 2026-12-23:

| What | Result |
| --- | --- |
| New Game (Local, LAN): the type, its row and page, values kept, back to New Game, Staging, the games list | works |
| One player, waves 4 to 6 with a boss, repairs, best wave kept | works |
| Everyone down: "YOU REACHED WAVE n", Game Over with the wave, New Game with Grinder+ still chosen | works |
| Do enemies come for a player who stands still: twelve enemies, 100 seconds, two runs in each of 4 places in the Colosseum and 1 in River City | within 200 units or in sight: 91 of 96 (Colosseum) and 24 of 24, on average after 31 and 14 seconds, none put at another gate; without the changes to the map of ways 78 of 96 and 23 of 24, after 48 and 25 seconds, 18 put at another gate |
| Split screen, two players | works, one line for both halves |
| LAN, 2 and 3 copies (Colosseum) and 4 (River City), waves with a boss | same wave, count and health on every copy; enemies' places differ by 0.3 to 0.7 units (median) |
| Respawns over LAN: Never, Next wave, Always | as chosen on both copies; Always after about 6 seconds |
| A guest leaves in a wave; the host leaves | the match goes on; "The host Xbox has left the game", as in the other types |
| 8 minutes on each arena, a test player that is healed | no crash; memory 433 and 424 MB at the end, level after the first minute; enemies within about 200 units nearly all the time |
| How hard is wave 1 for one player: a simple test player (aims at the nearest enemy, fires, does not dodge), Normal, 3 minutes | the original Grinder, which sends one enemy at a time: alive after 3 minutes, 2 of 2 runs. Three enemies in wave 1: down in wave 1 in 2 of 3 runs. Two: wave 1 won in 4 of 4 runs, down in wave 2 in the 3 that played it out; so two is the default. People have not played it yet |
| German and French, menus and waves | the texts fit |
| The original Grinder on one PC, also right after a Grinder+ match in the same run | as before |
| The original Grinder over LAN, Team Destruction, the first mission | as before, nothing of Grinder+ in them |

Run 2026-12-31 for 'Mechs and At Once (wave 20, 15 in wave 1, 34 in the wave, Respawns Always, a test player on each copy):

| What | Result |
| --- | --- |
| Wave Options: two pages, X turns them, the unused rows hidden, A Done, the choices kept for the next time | works |
| Any 'Mech: the draw | all ten from the first enemy on (the Ragnarok too) |
| One player, 24 at once, 3 minutes | 24 on the field, then the rest as they fell; about 100 fps |
| LAN, 4 copies on one PC, 24 at once, 200 seconds | no datagram dropped, no crash, the wave and its count the same on every copy; 50 to 90 fps on each, as with 12 at once in the same run (four copies share one PC) |
| Split screen, two players, 3 minutes | 12 at once: the game's work 7.9 ms a frame (95 % under 10.4), 0.9 % of frames over 16.7 ms; 24 at once: 9.2 ms (95 % under 12.1), 1.8 % over |

The game's memory left (what it is told) stayed at about 43 MB with 24 at once; as a console would count it, it ran out,
which the game does not see here. So 24 is the most: twice the original's number, and still within a frame at 60 fps in
split screen on this PC. Not tested: a Steam Deck with 24 at once.

Not tested: two real PCs, people playing, LAN with other copies than this version's, the Linux build. The 2002 release has
no Grinder+ (its game code is another one).
