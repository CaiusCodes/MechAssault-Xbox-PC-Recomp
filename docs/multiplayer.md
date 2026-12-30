# Playing together

**LAN / Virtual LAN** is the way to play MechAssault together over a network in this port. It is the Xbox's System Link: on a home network it works as it did on the Xbox, and over the internet you can use a virtual LAN or a direct address. Everyone needs the same version of this port and a Rev 1 copy of the game.

## The Multiplayer menu

- **LOCAL**: two players on one PC, split-screen (see below).
- **LAN / VIRTUAL LAN**: host a game or join one from the games list, on your home network or a virtual LAN.
- **ONLINE**: greyed out. It is not part of this build.

## Hosting and joining

**LAN / VIRTUAL LAN** goes straight to the games list with the profile you picked last: in Campaign, in **Player Setup** (the profile you edit) or on the profile screen. Only if you haven't picked one yet does it ask, as it did on the Xbox. **B** in the games list goes back to the Multiplayer menu; **Back** (View, keyboard **M**) opens the profile screen.

In the games list:

- each game shows its players, the most it takes and its ping, such as `2/6  4 ms`, and Staging each player's ping;
- **X** (keyboard **1**) searches again at once and clears the list; games come back as soon as they answer;
- **Y** (keyboard **2**) hosts a new game, **A** joins the game under the cursor;
- a game from another version of this port shows greyed out at the end of the list, still with its ping, and **A** says who needs to update. Everyone in a game needs the same version; copies on v0.8.8 or older don't see games from v0.8.9 or newer at all.

The list searches every second by itself and drops a game it hasn't heard from in 2 seconds. Only games still in their lobby are listed: once a host launches the match, the game stops answering searches, so you can't join a match that's already under way (as on the Xbox).

In the lobby (Staging), the line under the settings shows how many players are in and the most the game takes, such as `3 / 6 players`, and tells the host `you are the host`. The host's name is at the top, before the game type. **Y** (**2** on a keyboard) gives you a random 'Mech, one you're allowed in this game. The others press **X** to be Ready, and the host starts the match with **Start** (**Enter** on a keyboard) once everyone is ready: **Start Game** is greyed out until then. Each player's ping stays in the lobby while the match loads, and the **Tab** scoreboard has a Ping column in play.

To change the game type, map or limits from the lobby, the host presses **B** (**Settings**): that's New Game with the game's settings, and **A** there makes the game again. The other players see the game's "host has left" message for a moment and join the new lobby by themselves. Every game type and map takes 6 players, so nobody is left out.

When the host quits a match (pause menu → Quit Mission), the host goes back to a lobby with the same game type and mission, ready for the next round. The other players see the game's own "host has left" message; after they press **A**, they join the host's new lobby by themselves.

## Two players on one PC, over LAN

Two players on one PC can host or join a LAN / Virtual LAN game together, as two players on one Xbox could over System Link:

1. Plug in a second controller.
2. On the profile screen, the first player presses **A** twice (their profile, Ready), then the second player presses **A** twice on the second controller.
3. Press **Start**, then host or join as usual.

Both players appear in the lobby and play split-screen in the match. To get to the profile screen, press **Back** (View) in the games list.

## With a virtual LAN

1. Everyone joins the same virtual LAN, such as Radmin VPN, ZeroTier or Hamachi.
2. One player hosts from **Multiplayer → LAN / Virtual LAN**, and the others join from the games list.

No adapter setting is needed: the game looks for games on every network your PC is on at once. Only if a game still doesn't show up, put the virtual LAN's IP address in `lan_adapter` in `resources\settings\settings.toml` (the menu no longer has this row).

**Tailscale** carries no broadcasts, so its games never appear in the list by themselves. The players who join enter the host's Tailscale address (100.x.y.z) under **F1 → Game → Internet play → Join address**, then the host's game appears in their games list.

## With a direct address

1. The host forwards UDP ports 21000 to 21002 on their router to their PC.
2. The host turns on **F1 → Game → Internet play → Allow internet players**.
3. The other players enter the host's public address under **F1 → Game → Internet play → Join address**.
4. The host hosts from **Multiplayer → LAN / Virtual LAN**, and the others join from the games list.

With **Players from the internet** on, anyone who can reach your forwarded ports can send your game data. Turn it off, and remove the port forward, when you are done. A virtual LAN is the safer choice, because only the people in your network can reach you.

## What the game accepts

The game only listens to LAN / Virtual LAN data from:

- your own networks: your home network and any virtual LAN you are on;
- the address in **Join address**;
- anyone, while **Players from the internet** is on.

Data from anywhere else is dropped before the game sees it. Data that is not in the shape the game itself sends is dropped too. Each PC also has a generous limit on how much it may send (far above what a real game sends, even with 8 players), so one PC flooding the game can't drown out the others. The game never opens ports on your router by itself.

When you leave multiplayer, the game closes all its network connections. Single player and the menus outside multiplayer have nothing listening on the network.

The games list's announcements are checked field by field before the game reads them: the host's name, the mission's file (a path inside the game's own folder only), the game type and the number of players must all be in the ranges the game itself uses. Messages during a game are checked the same way: each of the game's 45 kinds of message, field by field, as the game itself reads it. Every byte must be accounted for, and counts, names, controller numbers and settings must fit where the game puts them.

The game's log doesn't contain other players' addresses: it names each PC by a short tag such as `lan-1a2b` (home networks), `vpn-1a2b` (virtual LANs) or `net-1a2b`, which changes every time you start the game. So you can attach a log to a bug report without showing anyone's address.

Even so, someone you let in can still send data that makes the game stop with an error. Play online only with people you trust.

Windows Firewall may ask to allow MechAssault the first time you host or join. Allow it on **Private networks**. Some virtual LANs, such as Radmin VPN and ZeroTier, can show up in Windows as a **Public network**: if games on them don't appear, set that network to Private in Windows Settings (Network & internet), or allow MechAssault on Public networks too. You never need to turn your firewall off.

Xbox Live no longer exists. **ONLINE** takes its place in the Multiplayer menu, greyed out: it is not part of this build.

## Grinder together

On the Xbox, Grinder (fighting waves of enemy 'Mechs together) could only be played by two players on one console. In this port you can also host it from **LAN / Virtual LAN**, for up to 4 players. It is the first game type in the host's New Game list. The host's PC runs the waves and every enemy, and sends them to the others, so the host needs the steadiest connection. Every player needs this version: an older copy that joins a Grinder game will stop with an error.

## Grinder+

**Grinder+** is the second game type in New Game, under Local and LAN / Virtual LAN. It is Grinder in numbered waves, for one player or up to four: every wave brings one more enemy, the enemies get heavier and tougher, and a boss comes every few waves. The top of the screen shows the wave and how many enemies are left. The host picks **Wave Options** (or presses X) to set the start wave, the number of enemies, the difficulty, whether destroyed players come back, how much is repaired between waves, and how often a boss comes. The best wave you cleared is kept on every PC, for each arena and each set of options.

Everybody needs a version that has Grinder+. An older copy can join, but it shows no waves.

## Longer matches and every 'Mech

New Game's **Kill Limit** (or **Score**) goes past the original 50, to 60, 75, 100, 150, 200 and 250, and still ends with **Unlimited**. **Time Limit** goes past 15 minutes, to 20, 30, 45 and 60, and then **None**, for a match with no clock. The original choices and defaults are all still there. Players who join see the host's limits in Staging and play to them. Grinder has no limits, as on the Xbox: it ends when every player is down.

Every 'Mech is in the multiplayer lists from the start, the Ragnarok and the Ymir too, which the Xbox kept for players who had finished the campaign. Downloaded 'Mechs still need their pack on every PC in the match. Both apply under Local and LAN / Virtual LAN, and on the 2002 disc too.

## Smoother 'Mechs

The Xbox sent each 'Mech's movement to the other players 5 times a second. This port sends it 20 times a second, so the other 'Mechs and their shots show up about 150 ms sooner. It's always on, and it still plays with older copies of the port that send 5 times a second.

## Split-screen

Two players can play on one PC from **Multiplayer → Local**. The first player can use the keyboard and mouse or a controller; the second player needs a controller.
