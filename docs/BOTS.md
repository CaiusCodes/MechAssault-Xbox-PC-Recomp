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
- **Whom to fight.** The game's AI scores every foe in its engagement radius, whether there is a way to it or not, so
  bots used to pick foes they could not reach (a person in a Colosseum start room, one across a cut in the map) and
  paced or stood. Every half second the host gives each bot the nearest foe it can see within 450 units or that its
  piece of the map of ways leads to, people and bots alike, kept unless another is clearly nearer. It is handed to the
  game's own choice as "the one that hit it last" (AI +0xC8/+0xCC, read only by the target score), except for 4 s
  after a real hit, so a bot still turns on whoever shoots it.
- **Team fire.** In the team types a bot holds its fire while a teammate is within 35 units of its target or in the
  line between them (the AI's may-fire check reads the pause and burst times at AI +0xE4/+0xE8/+0xEC).
- **Own goals (self-kills and teammate kills).** The host's log names who hurt and killed whom ("bots: death",
  "bots: own goal", "bots: untold hurt", counts once a minute in "bots: own goals so far"). Over 8 matches (7 bots,
  Normal, Destruction, Team Destruction, LMS and Team LMS on six arenas) there were 6 self-kills and 6 teammate kills,
  and 10 of the 12 were the blast of a 'Mech the killer had just destroyed. A destroyed 'Mech falls and about 2.2 s
  later its reactor blows up, taking 1,000 to 3,000 hit points off every 'Mech within about 50 units. The game puts
  that damage down to whoever made the kill (the dead 'Mech's +0x110, its killer's player number), so a bot that won
  a fight up close (often 5 to 20 units) killed itself, and a teammate beside it became its teammate kill. Rounds
  fired into teammates did little (13 hits, 999 hp in 8 matches, no kills), the bots' own splash 12 hits, 285 hp.
  One bot burnt itself out with heat (past 75% of its most a 'Mech burns, put down to itself).
  - For 3 s after any 'Mech goes down, each bot within 75 units of it walks to a place on its piece of the map of ways
    at least 110 from the wreck, never towards it, and preferring one it need not turn far for (a 'Mech that has just
    shot the wreck faces it, and turning right round takes about a second). This uses the AI's own "go to a place"
    (mode 3: the place +0x150, its position +0x104), set again every frame because the AI's choice puts its own back
    now and then; afterwards mode 4 gives the AI back its own choice.
  - A bot holds its fire while its heat (+0x5A0, percent) is 70 or more.
  - Measured on the same 8 matches: blast deaths (all, whoever was credited) 14 -> 7, own goals 12 -> 10 (self 6 -> 6,
    teammates 6 -> 4), foe kills per 5 minutes 8.5 -> 8.7. A bot walks about 25 units a second once turned, so one
    caught within 20 units of the wreck rarely gets out in time: about a quarter of the walks still end within 50.
  - Tried and dropped: backing off when the target is within 40 units (to keep fights from ending point-blank). Over
    5 matches it made own goals and teammate hits worse (10 own goals, teammate damage 3 times higher).
- **Moving in a fight.** The campaign AI's attack (0x1B64A0) already moves: each time it thinks it closes in, evades
  (runs sideways out of the foe's line of fire), backs off, stands and shoots, or follows its way, and keeps the choice
  at AI +0x1B4; while closing in or evading a 'Mech with jets may jump to dodge a hit or over its foe. What it does is
  set by the 'Mech's own data: the evasion arc (+0x7A0), the preferred range (+0x1A8) and the jump chances
  (+0x574..+0x584). In a match the foes rarely aim at a bot, so it stood and shot, and the campaign's preferred range
  (90 units for some 'Mechs with 400-unit weapons) took it close. From Normal up a bot gets an evasion arc of 180
  degrees (it keeps moving sideways while it shoots, which takes it round its foe), runs while it evades, and keeps at
  least 55-60% of its weapon's range (at most 320 units, read again every half second, so a picked-up weapon counts);
  from Hard up a 'Mech with jets dodges two to three times as often, from smaller hits, and jumps over foes more.
  Easy keeps the 'Mech's own settings. No new steering: the game's own actions do the moving.
  Six matches on Normal before and after (Colosseum, Frosty, Junkyard, River City; Destruction and Team Destruction):
  standing still with a foe in sight 36% -> 28% of the time ("stand and shoot" was 12% of it, 86% standing; now
  gone), HP lost 1411 -> 1269 per bot-minute, team and self kills 12 -> 7, watch stalls 2 -> 0; kills per 5 minutes
  8.3 -> 7.9 (within the spread between matches). By skill (two Destruction matches each, Colosseum and Frosty):
  Easy stands 35% of the time as before and has the foe within 60 units 31% of it, Expert 29% and 13%, with a third
  more jumps. The host's log has the counts once a minute ("bots: fight").
- **Getting unstuck.** Bots use Grinder+'s two helps (a wider search for the nearest way, and turning back from a
  step a 'Mech cannot climb). A bot that makes no headway (40 units) while it is not fighting asks for its way again
  after 3 s; after 5 s the steps it was wedged on are struck off the map for every bot (the map learns the arena's
  tight spots) and it leaves its target be for 25 s; after 7 s it steps to a place on the map a little way on. A bot
  that has got nowhere for 40 s with nobody within 250 units is still put at the start place farthest from every
  'Mech.
- **The watch.** The host's log names any bot that makes no headway for more than 10 s while it is not fighting
  ("bots: watch"), with the counts once a minute.
- **Only our bots.** Every hook and frame step returns at once when the match has no bots, and the AI changes act
  only on a 'Mech the host drives as a bot (`bots::Drives`): the campaign, Grinder, Grinder+ and matches without
  bots run the game's own AI as before.

## Not done

- The other game types (the objective ones): the campaign AI only knows enemies, not objectives; each type would
  need rules of its own (where to go, what to carry or hold, when), beyond walking to the nearest enemy. The AI 'MECHS
  row does not appear for them.
- Staging lists only people; the bots first show in the match.
- Bots do not retreat or look for salvage (the AI has no way to send a 'Mech to a pick-up without new movement
  code); they walk to the nearest foe they can reach and shoot.
