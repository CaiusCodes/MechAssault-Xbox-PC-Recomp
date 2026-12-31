MechAssault - native Linux version 0.8.11 (unofficial)
==========================================================

This is a native Linux version of MechAssault (original Xbox, 2002), made by static recompilation. It runs without
Wine or Proton: the picture goes through Vulkan (vkd3d-proton's Direct3D 12 on Vulkan, built as a Linux library), the
sound through PipeWire or PulseAudio, controllers through SDL.
It contains no game code and no game files. You need your own copy of the original Xbox game.

Needs: a 64-bit Linux with Vulkan 1.3 drivers (Mesa RADV for AMD, the NVIDIA driver, Mesa ANV for Intel) and a
recent glibc (2.39 or newer: SteamOS 3.7 and later, CachyOS, Arch, Fedora 40, Ubuntu 24.04 and later).

First start
-----------
1. Extract this folder anywhere you can write to, for example ~/Games/MechAssault.
2. Start ./MechAssault (double click it in the file manager, or run it in a terminal).
3. The setup window asks for your game: a disc image made from your original disc (.iso), or the folder with the
   extracted game files (default.xbe and the .mgf files beside it). A copy beside this folder is found by itself.
   MechAssault (USA) Rev 1 is the release this version supports. The original 2002 disc, MechAssault (USA, Europe),
   plays single player and Local split screen; LAN, downloadable content and any 'Mech in missions need Rev 1 (the
   setup says so). Press Install once your copy checks out. Your own image or folder is only read, never
   changed. Without a desktop (Steam Deck Game Mode) import once from desktop mode, or run
   ./MechAssault --import /path/to/your/copy
   which imports, builds the game's code for your PC and exits; the next start goes straight into the game.
4. The game's code is then built for your PC from your copy (a few minutes on a Steam Deck; this happens once), and
   the game starts.

Steam Deck
----------
Add it to Steam in desktop mode: Steam > Games > Add a Non-Steam Game > Browse > this folder's MechAssault. It then
starts from Game Mode with the Deck's controls. Do the first start (step 3) in desktop mode.

Keys, settings and folders
--------------------------
As in the Windows version: F1 opens the settings (on a controller hold Back and press Start), F2 the FPS counter,
F8 marks a bug. Settings are in resources/settings/settings.toml, saves in resources/saves, logs in resources/logs
(mechassault.log), the compiler and the game code built on your PC in resources/runtime.
Run in a terminal, ./MechAssault prints a crash's call stack; the log has it too.

Graphics, textures and the lobby, as on Windows: soft 'Mech shadow edges, smooth terrain filtering and 16x
anisotropic filtering (F1 > Graphics), optional AI textures (F1 > Graphics > AI upscaling, through Vulkan), 3D
'Mechs in Select 'Mech for the six without a video, and in the LAN lobby a click on your 'Mech or Skin changes it.

Controls and camera, as on Windows: button icons that match your controller (Steam Deck, Xbox, PlayStation, Nintendo
Switch or the original Xbox's) or the keyboard and mouse, stick dead zones, sensitivity and Invert Y in F1 > Controls
(the mouse and keys too, under Keyboard & mouse); camera distance, height, shake, field of view and the first-person and
over-the-shoulder views in F1 > Camera & HUD, with the remastered HUD (HUD style); F1 > Game > Original mode to put every enhancement back to how
the game shipped on the Xbox (turning it off gives your settings back); Alt+Enter for the window or fullscreen; F1 > Game > Skip
intro to start at the title screen (off by default); and multiplayer remembers your last 'Mech, skin and
hosting settings.

Not in this version yet: the problem report zip (send the logs folder) and the freeze report.
To host for players outside your network by address, forward UDP 21000-21002 to this PC and turn on F1 > Game > Internet
play > Allow internet players (as on Windows, the game opens no router ports itself).

LAN / Virtual LAN (the Xbox's System Link) sends each 'Mech's movement 20 times a second instead of the Xbox's 5, so
other 'Mechs and their shots show up about 150 ms sooner. Grinder (fighting waves of enemy 'Mechs together) can be
hosted from LAN / Virtual LAN too, for up to 4 players; it is the first game type in New Game, and everyone needs this
version. Grinder+, next to it, is Grinder in numbered waves with bosses; Wave Options (or X) sets it up, and X there turns to a
second page: 'Mechs (Any brings every kind from wave 1) and At Once (12 to 24 enemies on the field).
Everyone in a LAN game needs the same version: a game from another version shows greyed out in the games list, with
its ping, and can't be joined (copies on v0.8.8 or older don't list this version's games). In the lobby the host
starts with Start once every player is ready, and each player's ping shows there and in the Tab scoreboard. The
host's B (Settings) in the lobby changes the game type, map or limits and the others come along by themselves; LAN
uses the profile you picked last (Back in the games list picks another); Esc goes back in menus; and X (keyboard 1)
in Select 'Mech or Y (keyboard 2) in a multiplayer lobby picks a random 'Mech.
AI 'Mechs (bots) play Destruction, Team Destruction and both Last Man Standing types with you, alone, in split screen
or hosted over LAN: New Game > AI 'MECHS sets how many (up to 7), their skill and teams (Rev 1 only); they
dodge, take pick-ups and break off when badly hurt. New Game's
kill limits go up to 250 or Unlimited and its time limits up to 60 minutes or None, and every 'Mech can be picked in
multiplayer from the start.
Online Play shows greyed out in the Multiplayer menu for now: it comes in a later update.

Downloaded content: the multiplayer maps, 'Mechs and game types released over Xbox Live are not included, but you
can import the ones you downloaded on your own Xbox. Copy the packs (its E:\TDATA\4D530017 folder, or the folders
inside $C) into a folder named dlc beside ./MechAssault, then press F1 > Game > Downloaded content > Import....
Damaged packs are left out. Multiplayer lists them from the next time you open it. A host with packs offers their
'Mechs too, so only players with the same packs can join. If someone has none, they host, or the host turns off
F1 > Game > Downloaded content > Use downloaded content (the packs stay imported); Remove packs deletes them.

Updates: F1 > Check for updates downloads the new version and installs it over this folder (curl and tar, which
SteamOS and most desktops have); your game, saves, settings and logs stay. The first start after it builds the
game's code again.

MechAssault is a trademark of Microsoft. This project is not affiliated with or endorsed by Microsoft.
