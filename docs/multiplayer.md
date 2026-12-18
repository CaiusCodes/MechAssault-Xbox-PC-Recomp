# Playing together

**LAN / Virtual LAN** is the way to play MechAssault together over a network in this port. It is the Xbox's System Link: on a home network it works as it did on the Xbox, and over the internet you can use a virtual LAN or a direct address. Everyone needs the same version of this port and a Rev 1 copy of the game.

## The Multiplayer menu

- **LOCAL**: two players on one PC, split-screen (see below).
- **LAN / VIRTUAL LAN**: host a game or join one from the games list, on your home network or a virtual LAN.
- **ONLINE**: greyed out. It is not part of this build.

## With a virtual LAN

1. Everyone joins the same virtual LAN, such as Radmin VPN, ZeroTier or Hamachi.
2. One player hosts from **Multiplayer → LAN / Virtual LAN**, and the others join from the games list.

No adapter setting is needed: the game looks for games on every network your PC is on at once. Only if a game still doesn't show up, pick the virtual LAN's adapter under **F1 → Network → Network adapter**.

**Tailscale** carries no broadcasts, so its games never appear in the list by themselves. The players who join enter the host's Tailscale address (100.x.y.z) under **F1 → Network → Join address**, then the host's game appears in their games list.

## With a direct address

1. The host forwards UDP ports 21000 to 21002 on their router to their PC.
2. The host turns on **F1 → Network → Players from the internet**.
3. The other players enter the host's public address under **F1 → Network → Join address**.
4. The host hosts from **Multiplayer → LAN / Virtual LAN**, and the others join from the games list.

With **Players from the internet** on, anyone who can reach your forwarded ports can send your game data. Turn it off, and remove the port forward, when you are done. A virtual LAN is the safer choice, because only the people in your network can reach you.

## What the game accepts

The game only listens to LAN / Virtual LAN data from:

- your own networks: your home network and any virtual LAN you are on;
- the address in **Join address**;
- anyone, while **Players from the internet** is on.

Data from anywhere else is dropped before the game sees it. Data that is not in the shape the game itself sends is dropped too. Each PC also has a generous limit on how much it may send (far above what a real game sends, even with 8 players), so one PC flooding the game can't drown out the others. The game never opens ports on your router by itself.

When you leave multiplayer, the game closes all its network connections. Single player and the menus outside multiplayer have nothing listening on the network.

The game's log doesn't contain other players' addresses: it names each PC by a short tag such as `lan-1a2b` (home networks), `vpn-1a2b` (virtual LANs) or `net-1a2b`, which changes every time you start the game. So you can attach a log to a bug report without showing anyone's address.

Even so, someone you let in can still send data that makes the game stop with an error. Play online only with people you trust.

Windows Firewall may ask to allow MechAssault the first time you host or join. Allow it on **Private networks**. Some virtual LANs, such as Radmin VPN and ZeroTier, can show up in Windows as a **Public network**: if games on them don't appear, set that network to Private in Windows Settings (Network & internet), or allow MechAssault on Public networks too. You never need to turn your firewall off.

Xbox Live no longer exists. **ONLINE** takes its place in the Multiplayer menu, greyed out: it is not part of this build.

## Grinder together

On the Xbox, Grinder (fighting waves of enemy 'Mechs together) could only be played by two players on one console. In this port you can also host it from **LAN / Virtual LAN**, for up to 4 players. It is the first game type in the host's New Game list. The host's PC runs the waves and every enemy, and sends them to the others, so the host needs the steadiest connection. Every player needs this version: an older copy that joins a Grinder game will stop with an error.

## Smoother 'Mechs

The Xbox sent each 'Mech's movement to the other players 5 times a second. This port sends it 20 times a second, so the other 'Mechs and their shots show up about 150 ms sooner. It's always on, and it still plays with older copies of the port that send 5 times a second.

## Split-screen

Two players can play on one PC from **Multiplayer → Local**. The first player can use the keyboard and mouse or a controller; the second player needs a controller.
