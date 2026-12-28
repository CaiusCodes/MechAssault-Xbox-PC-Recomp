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
  - **Skill:** Easy, Normal, Hard, Expert: how often a shot goes where it is aimed and how far off the others land,
    how fast their aim settles, how long they fire, the pause between bursts and how quickly they open fire on a new
    foe. Easy misses a lot and is slow to shoot back; Expert rarely misses and fires at once.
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
- **Skill.** A 'Mech's own AI settings ("Mover AI", at 'Mech +0x18C) decide how it shoots: Base Accuracy (+0x18C,
  the chance in 100 that a shot goes where it is aimed), Per Shot Bonus (+0x190, added for each shot in a row),
  Shot Bonus Timeout (+0x194), Max Miss Radius (+0x198, how far off a missed shot lands), Override Radius (+0x19C,
  within it every shot is on), Fire Time (+0x1AC, a quick weapon's burst) and Fire Delay (+0x1B0, the pause). The
  arena 'Mechs have 20 or 50 in 100 but a miss radius of only 5 units, so a "miss" mostly hits a 'Mech anyway: the
  first bots scaled only accuracy, burst and pause, and Normal and Hard played the same. Now each skill scales all of
  them from the 'Mech's own values, the miss radius most, and a bot waits a moment before its first shot at a foe it
  has not fought in the last 4 s (one it turns to, or one that shoots it):

  | | Easy | Normal | Hard | Expert |
  |---|---|---|---|---|
  | Base Accuracy | x0.6 | x1 | x1.8 | x3 |
  | Per Shot Bonus | x0.5 | x0.75 | x1.6 | x3.5 |
  | Max Miss Radius (5) | 17.5 | 8 | 4.5 | 2.5 |
  | Override Radius (20) | 10 | 20 | 40 | 100 |
  | Fire Time | x0.7 | x1 | x1.2 | x1.4 |
  | Fire Delay | x2 | x1.4 | x0.8 | x0.45 |
  | first shot at a new foe | 1.2 s | 0.8 s | 0.4 s | 0.1 s |

  Tested 2026-12-28 (Rev 1, one console, the person idle):
  - Mixed matches: Destruction, 7 bots of all four skills in one match (Colosseum, Junkyard, Number 51, River City;
    the skills turned round from match to match), 4 matches each. Damage dealt per bot and 5 minutes, before (the
    old three numbers): 6183, 8147, 9295, 8210; now: 2682, 6854, 11319, 15221. Kills per bot and 5 minutes before
    1.84, 1.98, 2.12, 1.56; now 0.57, 1.70, 3.40, 2.84 (the kills are few and noisy; the damage is the steadier
    count; two earlier sets of 4 matches, with a slightly stronger Hard, gave 0.57, 0.85, 1.98, 2.97 and, with a
    weaker Easy too, 0.14, 1.41, 2.26, 3.81 kills).
  - Against the person: one bot, every bot in the same 'Mech (27257), the person 110 units in front of it, repaired
    before it falls, 100 s standing and 100 s walking in circles, 3 runs each. Damage per minute (the person has
    6000): Easy 1045, Normal 1831, Hard 3970, Expert 5099, so about 6, 3.3, 1.5 and 1.2 minutes to bring a person
    down. The old Normal and Hard: 1991 and 2256 (one run each).
- Test only: `XBE_BOTS_SKILLS=0123012` gives the bots of a match skills of their own (in the order they are made), and
  `XBE_BOTS_TUNE` replaces the table above (7 rows of 4 numbers, rows split by `/`), `XBE_BOTS_MECH=27257` puts every
  bot in that 'Mech; none is read when not set. The host's log gives the shots, the damage dealt and taken by skill
  once a minute ("bots: skill so far"), and each 'Mech's own settings ("own AI").
- **Getting unstuck.** Bots use Grinder+'s two helps (a wider search for the nearest way, and turning back from a
  step a 'Mech cannot climb). A bot that makes no headway (40 units) while it is not fighting asks for its way again
  after 3 s; after 5 s the steps it was wedged on are struck off the map for every bot (the map learns the arena's
  tight spots) and it leaves its target be for 25 s; after 7 s it steps to a place on the map a little way on. A bot
  that has got nowhere for 40 s with nobody within 250 units is still put at the start place farthest from every
  'Mech.
- **Going to a place** (`src/game/bots_move.cpp`, `bots_move.h`: `MoveTo`, `Moving`, `Arrived`, `StopMove`). The bot
  walks a path the game's own pathfinder (0x239400 on AI +0x120) finds from the place on the map of ways nearest it to
  the place nearest the goal, in the AI's path mode (AI +0x100 = 1, through 0x1A55F0). While the errand lasts, the step
  check the attack behaviour asks (0x1A1960 from 0x1B6AA1, the existing hook 0x1A19BC) says "no good", so the behaviour
  keeps to its "walk the map of ways" state and walks our path instead of closing in, but still aims and fires at a foe
  it sees (that comes before). When the game or the unstick help puts it off the path, the path is asked again before
  the next update. It arrives within 40 units (or 30 of the map's place), gives up after 10 s without headway, and is
  then handed back in mode 4, so the AI asks its own way to its foe.
- **Breaking off.** A bot under 30% of its hit points (Easy 20%, Expert 35%) that was just hit or has a foe within 300
  with a clear line to it walks away: to a repair it would take that no foe is nearer to (`bots_pickups.cpp`, through
  `SetRetreatGoal`), else to a place 60 to 450 units off that none of the three nearest foes has a clear line to (the
  game's sight test 0x124E40), not nearer any foe and not towards or past them, near a teammate in a team game (Easy
  goes by distance from the nearest foe alone). It fights again when safe (no hit for 3 s, no foe within 250 and none
  within 450 with a clear line to it), cornered (a foe within 50, or no headway for 4 s), repaired, arrived, or after
  10 s (Easy 6, Hard 12, Expert 14). It does not break off (and stops breaking off) when the foe it fights is about as
  hurt as itself (no more than 1.2 times its share) with no other foe in good shape within 250 (Easy: a lone foe more
  hurt), in the last two of a Last Man Standing type, or with a foe within 110; twice a life at most (Easy once), 12 s
  apart. The log counts them once a minute ("bots: retreats so far"); `XBE_BOTS_RETREAT=0` (tests) counts the bots
  that would break off and lets them fight on. In 12 matches each way, hurt bots that broke off died within 10 s 17% of
  the time (30% within 20 s), those that fought on 25% (43%).
- **Going to a place without a foe.** The attack behaviour moves a 'Mech only while it has a foe (AI +0x88); on an
  errand with none, the AI's own movement for the frame (0x1A56E0) is called from `MoveFrame`.

- **The watch.**
 The host's log names any bot that makes no headway for more than 10 s while it is not fighting
  ("bots: watch"), with the counts once a minute.
- **Pick-ups** (`src/game/bots_pickups.cpp`). The arenas' pick-ups are MAPowerUps: a repair (armor salvage, so many
  hit points for each part of the 'Mech) or one level more for the energy, ballistic or missile weapons (the other
  salvage). They come from an arena's respawn spots (MACrateGenerator: Colosseum has 5, each making its drops' kinds
  in turn 45 s after the last one there went) and from every 'Mech and many buildings when destroyed. In the stock
  arenas each one blinks away after about a minute. A 'Mech takes one by touching it, and only when it is of use to
  it (a part not whole, a weapon class that can go up); a bot's 'Mech takes them as a person's does. Every half
  second the host weighs, for each bot, the pick-ups the game would let it take: a repair is worth more the more
  hurt it is (under 55% it comes before anything, up to 420 units off), an upgrade when no foe is within 300 units
  (up to 300 off) or when it lies on the way (110). Never one a foe is nearer to or stands in the way of, one that
  runs out before the bot gets there, one on another piece of the map of ways, or one another bot nearer is already
  after; Easy bots only take what is at their feet, Expert go a quarter farther. The one it is after keeps its place
  unless another is clearly better. It walks there by the map of ways and takes the last steps straight at it. The
  log counts the pick-ups taken by bots and by people, by kind, once a minute and at the match's end ("bots:
  pick-ups"), with how each errand ended. `XBE_BOTS_PICKUPS=0` (tests) only counts.
  Tested (one idle person, 6 Normal bots, one match per cell, the same exe with and without the seeking): in
  Destruction on the six arenas bots took 19 pick-ups before (3, 8, 1, 5, 0, 2) and 65 after (16, 10, 8, 4, 10, 17);
  with Team Destruction (Colosseum), Last Man Standing (Junkyard) and Team LMS (River City) 31 before, 85 after,
  repairs 8 before, 31 after. Of 249 errands 51 ended with the pick-up taken; most others were left because a foe
  came nearer it (71), it would run out first (39) or someone took it first (38).
- **Only our bots.** Every hook and frame step returns at once when the match has no bots, and the AI changes act
  only on a 'Mech the host drives as a bot (`bots::Drives`): the campaign, Grinder, Grinder+ and matches without
  bots run the game's own AI as before.

## Not done

- The other game types (the objective ones): the campaign AI only knows enemies, not objectives; each type would
  need rules of its own (where to go, what to carry or hold, when), beyond walking to the nearest enemy. The AI 'MECHS
  row does not appear for them.
- Staging lists only people; the bots first show in the match.
- Bots do not wait at a respawn spot for its next pick-up, nor go for the cloak or ammo kinds (not in the stock
  arenas' pick-ups seen so far).
- Bots aim where a foe is, not where it is going: the campaign AI's aim (0x1A4340) has no lead, so a 'Mech that keeps
  moving can step out of the way of the slower rounds (missiles, shells). Leading would need a hook in that aim.
