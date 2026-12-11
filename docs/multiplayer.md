# Playing online

MechAssault's System Link, called **LAN / Virtual LAN** in the Multiplayer menu, works on a home network as it did on the Xbox. Over the internet you can use a virtual LAN or a direct address. Everyone needs the same version of this port and a Rev 1 copy of the game.

## With a virtual LAN

1. Everyone joins the same virtual LAN, such as Radmin VPN, ZeroTier, Hamachi or Tailscale.
2. Everyone picks that network's adapter under **F1 → Network**.
3. One player hosts from **Multiplayer → LAN / Virtual LAN**, and the others join from the games list.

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

Data from anywhere else is dropped before the game sees it. Data that is not in the shape the game itself sends is dropped too. The game never opens ports on your router by itself.

Even so, someone you let in can still send data that makes the game stop with an error. Play online only with people you trust.

Windows Firewall may ask to allow MechAssault the first time you host or join. Xbox Live no longer exists. Online Play takes its place in the Multiplayer menu, greyed out until a later update.

## Grinder together

On the Xbox, Grinder (fighting waves of enemy 'Mechs together) could only be played by two players on one console. In this port you can also host it from **LAN / Virtual LAN**, for up to 4 players. It is the first game type in the host's New Game list. The host's PC runs the waves and every enemy, and sends them to the others, so the host needs the steadiest connection. Every player needs this version: an older copy that joins a Grinder game will stop with an error.

## Smoother 'Mechs

The Xbox sent each 'Mech's movement to the other players 5 times a second. This port sends it 20 times a second, so the other 'Mechs and their shots show up about 150 ms sooner. It's always on, and it still plays with older copies of the port that send 5 times a second.

## Split-screen

Two players can play on one PC from **Multiplayer → Local Xbox**. The first player can use the keyboard and mouse or a controller; the second player needs a controller.
