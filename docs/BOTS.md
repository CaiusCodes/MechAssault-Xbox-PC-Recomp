# AI 'Mechs (bots) in multiplayer

Computer-driven 'Mechs fill the places people leave free in Destruction, Team Destruction, Last Man Standing and
Team Last Man Standing, on one console (Local Xbox, split screen too) and over System Link. Rev 1 only: the 2002
release's program builds with the code but shows no AI 'MECHS row and makes no bots.

Code: `src/game/bots.cpp` (the match), `src/game/bots_menu.cpp` (New Game), `src/game/bots.h`. Hooks: the block
"AI bots in multiplayer matches" at the end of `config/mechassault.toml`.

## For players

- **New Game > AI 'Mechs.** For the four game types above, the New Game screen has a row AI 'MECHS (where the
  public or private places would be). A or X on it opens the bots' options; B or A goes back.
  - **AI 'Mechs:** None, 1 to 7. People always come first: a match never has more than 8 players, so with 3
    people at most 5 bots join.
  - **Skill:** Easy, Normal, Hard, Expert: how well they aim, how long they fire and the pause between bursts.
  - **Red Team** (team types only): how many bots play for Red, the rest for Blue. Even: each bot joins the
    smaller team. If every person and bot would end up on one side, one bot changes sides.
- The choice is kept for next time (`settings\bots.toml`, `bots-N.toml` for `--instance N`).
- Bots have names of their own (24 callsigns, drawn anew each match), a colour or team, a 'Mech chosen at random
  from the 'Mechs the arena offers (never the Elemental), and appear on the radar and in the score tables like people.
  Their kills and deaths count as anyone's. They come back after a kill as people do (not in the Last Man Standing
  types, where a dead bot stays out).
- Team games with one person: Staging normally refuses a team game with everyone on one side; with bots chosen it
  lets it start, and the bots take the other side.

## System Link

- The host's choice travels with the game (the game's own "user2" setting, which the game announces and copies to
  every PC but never uses itself). Every PC makes the same bots in the same order from the game's shared random seed,
  so names, 'Mechs, colours and network slots agree everywhere.
- The host drives the bots; the other PCs see them through the normal player messages (no new message). In the test
  the two PCs showed every 'Mech at most 2 units apart, and the score tables were the same.
- A person who leaves takes only their own 'Mech with them; the bots play on. When the host leaves, the match ends for
  everyone, as it always has (System Link has no host change), and the bots go with it.
- Nobody can join a System Link match once it has begun (the game stops announcing it), so a match never has to make
  room for a late joiner. Every PC in a game runs the same version (the LAN version check), so one without bots
  cannot join a game with them.
- DLC: bots only take 'Mechs from the arena's own list, which every PC playing that arena has.

## How it works

- **A bot is a real player.** At the level's start the game makes a player for each person (0x1C5980, player maker
  0x1CDD20); right after it (0x1CE0FD) every PC calls the same maker once per bot with a free slot (from 7 down), an
  unused colour, a side, a name and a 'Mech. The bot's peer is none, so a leaving person's clean-up never takes it.
- **The host hands each bot's 'Mech to the campaign AI** after it is made and after every respawn: the puppet flags
  off, on the session's send list, its AI switched on and pointed at the map of ways, with the skill applied to its
  own aim, burst and pause, and a sight of 3000 units (the whole arena) so it looks for a fight.
- **Over System Link** the host gets its own state messages back; the game used to drop the object from its send list
  for that (fixed for Grinder in `grinder_net.cpp`). A bot's 'Mech the host drives is left alone there too.
- **Maps of ways.** The arenas ship without the map the AI walks by; the game's own unused builder (0x1AA190) makes one
  when the match begins, over the box the level starts span (Colosseum: about 2,200 places, under 1 ms). Where the
  arena's "no-go" layer cuts the start places apart, it is built without that layer, and bots may step anywhere a
  person may. The map and its stand-in holder are freed at the next level.
- **Getting unstuck.** Bots use Grinder+'s two helps (a wider search for the nearest way, and turning back from a
  step a 'Mech cannot climb). A bot that has got nowhere for 40 s with nobody within 250 units is put at the start
  place farthest from every 'Mech.

## Not done

- The other game types (the objective ones): the campaign AI only knows enemies, not objectives; each type would
  need rules of its own (where to go, what to carry or hold, when), beyond walking to the nearest enemy. The AI 'MECHS
  row does not appear for them.
- Staging lists only people; the bots first show in the match.
- Bots do not retreat, look for salvage or work as a team; they walk to the nearest fight and shoot.
