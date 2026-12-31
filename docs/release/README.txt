MechAssault - native PC version 0.8.11 (unofficial, work in progress)
==================================================================

This is a native Windows version of MechAssault (original Xbox, 2002), made by static recompilation.
It contains no game code and no game files. You need your own copy of the original Xbox game.

First start
-----------
1. Extract this folder anywhere you can write to (not Program Files). No installation, no admin rights.
2. Start MechAssault.exe. The setup window opens on its Game tab.
3. Choose (or drop on the window) your game, either
     - a disc image made from your original disc (.iso: a full disc dump or an xiso), or
     - the folder with the extracted game files (default.xbe with the .mgf files and the Audio, media and Movie
       folders beside it).
   It is checked on the spot: MechAssault (USA) Rev 1, the 2003 reissue most copies are, is the main release this
   version supports. The original 2002 disc, MechAssault (USA, Europe), plays single player and Local split screen;
   LAN / Virtual LAN, downloadable content and any 'Mech in missions need Rev 1 (the setup says so in amber). A copy patched by a mod
   pack or dump tool (region-free, HDD-ready, re-signed) is fine as long as its game code is unchanged. Your own
   image or folder is only read, never changed.
4. Tick the extras you want (fullscreen, a desktop shortcut, unlocking the whole campaign, any 'Mech in missions,
   the game's language; most can be changed later in F1). Saved games and profiles go in
   resources\saves unless you browse for another folder under Game save location. Mouse aim is on; F1 > Controls
   turns it off. Then press Install (it stays greyed out until your copy checks out).
5. The Prepare tab copies the game into resources\game and builds the game code for your PC from your copy (about a
   minute; this happens once). Then the Play tab shows your setup and the controls: press Play.

The first time the game starts it unpacks its common data into its hard disk cache (resources\saves, about 92 MB),
as the Xbox did. Later starts go straight into the game.

Picture and smoothness
----------------------
The game runs at 60 fps (the Xbox ran it at up to 30), or 120, 144, 165 or 240 fps, uncapped or your monitor's rate
(F1 > Display); it times everything itself, so game speed is unchanged.
Internal resolution 1x is the Xbox's own 640x480; 2x, 3x and 4x draw at 2, 3 or 4 times that, and Auto (the default) draws
as many pixels as the picture gets on your screen (at most 2x on integrated graphics). When the picture is shown
larger than it is rendered, FSR 1 upscales it (or plain bilinear, your choice). Anti-aliasing (FXAA or SMAA),
anisotropic filtering, sharpening, texture detail, upscaling, draw distance, terrain filtering and shadow edges are
in F1 > Graphics;
brightness and the FPS counter in F1 > Display; field of view, camera distance, height and shake in F1 > Camera & HUD;
language in F1 > Game; the campaign unlock, any 'Mech, infinite health,
infinite ammo, upgraded weapons, instant weapon charge and no weapon cooldown in F1 > Extras (campaign missions only:
no cheat works in a Local, LAN or online game). Reset page, at the bottom of the menu, puts a page back to its defaults.
AI textures (experimental, off by default): F1 > Graphics > AI upscaling > AI 2x or AI 4x upscales the game's textures
on your own PC, from your own game files, the first time each is drawn, and keeps them in textures\ai for next time
(graphics card through Vulkan, or the processor). Texture packs and texture dumping are on F1 > Extras.
In Select 'Mech, the six 'Mechs that had no video (Hackman, Owens, Kit Fox, Mad Dog, Bowman, Ymir) walk in 3D.
A random 'Mech: X (keyboard 1) in Select 'Mech, Y (keyboard 2) in a multiplayer lobby.
Every setting applies at once, without a restart.
Widescreen (16:9, 21:9 and wider): the game shows more at the sides, nothing stretched or missing; the radar and weapon gauges
move out to the screen's edges, menus and movies stay 4:3 in the middle. F1 > Display > Aspect ratio can switch back
to the Xbox's 4:3 picture.
F1 > Game > Skip intro starts the game at the title screen, without the intro movie (off by default).
Alt+Enter switches between the window and fullscreen (F1 > Display > Window mode has every choice).
The game opens on the display it was last on: move the window to another monitor and it starts there next time.
F1 > Camera & HUD > HUD style switches between the original HUD and a remastered one, at any time.
F1 > Game > Original mode puts every enhancement back to how the game shipped on the Xbox (4:3, 30 fps, the
original HUD, textures and camera); the settings it holds are greyed out, and turning it off gives yours back.
F1 > Camera & HUD > View picks the original view (the default), over the right or left shoulder, or first person from the
'Mech's head. V or D-pad up switches the view in play, C or D-pad left/right picks the shoulder.

Multiplayer
-----------
LAN / Virtual LAN (the Xbox's System Link) is the way to play together over a network. It works on a LAN, and over
the internet two ways:
  - a virtual LAN (Radmin VPN, ZeroTier, Hamachi): Multiplayer > LAN / Virtual LAN, no setting needed (only if a
    game doesn't show up, put the virtual LAN's IP address in lan_adapter in resources\settings\settings.toml);
    Tailscale has no broadcasts, so joiners put the host's Tailscale address in F1 > Game > Internet play >
    Join address;
  - a direct address: the host's public address in F1 > Game > Internet play > Join address (the host forwards UDP
    21000-21002 and turns on F1 > Game > Internet play > Allow internet players; turn it off again after), then
    Multiplayer > LAN / Virtual LAN.
ONLINE shows greyed out in the Multiplayer menu: it is not part of this build.
LAN uses the profile you picked last (Campaign or Player Setup); Back (View, keyboard M) in the games list picks another. The games list shows
each game's ping; X (keyboard 1) searches again at once. The lobby shows how many players are in; the host's B (Settings) changes the game type, map or
limits, and the others come along by themselves. Two players on one
PC can host or join together: on the profile screen (Back in the games list) the second player presses A twice on a second controller.
Everyone in a LAN / Virtual LAN game needs the same version. A game from another version shows greyed out at the
end of the games list, with its ping, and A says who has to update; copies on v0.8.8 or older don't list games from
this version at all.
In the lobby the host starts the match with Start (Enter on a keyboard) once every player is ready; Start Game is
greyed out until then. The lobby shows each player's ping, also while the match loads, and the Tab scoreboard has a
Ping column in play.
In the lobby the mouse works too: point at your 'Mech or Skin to highlight it, click to go to the next one. When
the host quits a match, the host gets a lobby with the same settings and the others rejoin it after one A.
The game only hears LAN / Virtual LAN data from your own networks (LAN, virtual LAN) and your join address, or anyone
while Players from the internet is on; anything else, anything not shaped like the game's own data, or more than a
generous limit per PC, is dropped. Leaving multiplayer closes every network connection. The log names other PCs by
a tag (lan-1a2b, vpn-1a2b) that changes each start, never by their address.
Windows Firewall: allow MechAssault on Private networks; Radmin VPN and ZeroTier may show up as Public networks.
Play online only with people you trust.
Each 'Mech's movement goes to the other players 20 times a second instead of the Xbox's 5, so other 'Mechs and their
shots show up about 150 ms sooner.
Grinder (fighting waves of enemy 'Mechs together) can now be hosted from LAN / Virtual LAN too, for up to 4
players; it is the first game type in New Game. The host's PC runs the waves and every enemy. Everyone needs
this version: an older copy that joins a Grinder game stops with an error.
Grinder+, next to it in New Game (Local and LAN / Virtual LAN), is Grinder in numbered waves: more and heavier
'Mechs each wave, with repairs in between and a boss every few waves. Wave Options (or X) sets the start wave, the
number of enemies, difficulty, respawns, repairs and bosses. X in Wave Options turns to a second page: 'Mechs (Any
brings every kind from wave 1) and At Once (12 to 24 enemies on the field). The best wave you cleared is kept in
settings\grinder_plus.toml.
AI 'Mechs (bots) play Destruction, Team Destruction, Last Man Standing and Team Last Man Standing with you: in New
Game pick AI 'MECHS and press A (or X) to set how many (up to 7, with the people at most 8 in all), their skill
(Easy to Expert) and, in team games, how many play for Red. They work alone, in split screen and in a LAN / Virtual
LAN game you host (the host's PC drives them; everyone needs this version). They have names (in kill messages too),
respawn and score like players. They dodge sideways in a fight, keep to their weapons' range, take pick-ups, break off to a
repair or out of sight when badly hurt, and walk away from a wreck before it blows up; each skill aims, fires
and reacts clearly better than the one below. Rev 1 only. The game's own enemies in the campaign, Grinder and Grinder+ are unchanged.
New Game's kill limits go on past 50 to 60, 75, 100, 150, 200, 250 and Unlimited, and the time limits past 15
minutes to 20, 30, 45, 60 and None; the original values and defaults are unchanged and joiners get the host's.
Every 'Mech, Ragnarok and Ymir included, can be picked in multiplayer from the start.
Xbox Live itself is gone; ONLINE takes its place in the menu, greyed out.

Downloaded content
------------------
The multiplayer maps, 'Mechs and game types released over Xbox Live are not included, but you can import the ones
you downloaded on your own Xbox: copy its E:\TDATA\4D530017 folder to your PC (an FTP dashboard or a hard disk
tool), then in setup or F1 > Game > Downloaded content > Import packs press Import... and choose it. Each pack is checked, and
damaged ones are left out; your copy is only read. Multiplayer lists them from the next time you open it.
A host with packs offers their 'Mechs too, so only players with the same packs can join. If someone has none, they
host, or the host turns off F1 > Game > Downloaded content > Use downloaded content (from the next time Multiplayer opens; the packs stay
imported). F1 > Game > Downloaded content > Remove packs deletes the imported packs, not your copy.
Remembered choices
------------------
Multiplayer starts each profile with the 'Mech and skin it last used (each split screen player their own), and New Game
with the game type, map, limits and places you last hosted with; each game type keeps its own map and limits. Joining
someone else's game changes nothing. They are kept in resources\settings\remembered.toml: delete it to forget them,
or set remember_mech or remember_hosting to false in resources\settings\settings.toml to turn either off.

A new display mode or resolution asks to be kept and goes back by itself after 15 seconds.

Keys
----
F1      settings (also: hold Back and press Start on a controller)
F2      FPS counter
F8      mark a bug: saves a picture and a note of the game's state in resources\logs\bugs
Controller: any XInput/SDL controller, as on the Xbox. Right stick up looks up; to make it look down, as the
  game had it, set F1 > Controls > Invert Y to On, or Start > Controller Options > Invert Y Axis to Yes.
  F1 > Controls also has each stick's dead zone (with a live picture of the sticks), horizontal and vertical
  sensitivity and response; every default is the original's.
Button icons: they follow what you used last, a controller (Xbox, PlayStation, Nintendo Switch, Steam Deck, or the
  original Xbox's own art) or the keyboard and mouse. F1 > Controls > Button prompts and Controller icons fix them.
Keyboard and mouse (defaults, all rebindable in F1 > Controls > Keyboard & mouse):
  WASD move, mouse turns the 'Mech and aims (or IJKL), left click fire, right click, Q or the mouse wheel cycle weapons,
  1 energy weapon, 2 ballistic weapon, 3 missile weapon, Space jump jets (hold), Left Shift or F defense,
  Enter fire / confirm, Backspace or Esc back, Esc pause in a match, M start menu, Tab scoreboard, arrows d-pad.
  In the menus (and the pause menu) the highlight follows the mouse, left click selects, right click goes back and the
  wheel moves; in Select Mission the wheel or a click on the arrows above and below the list moves through it. A click
  on a button prompt presses it.
Restart mission: pause and pick Restart Mission, or bind a key to it in F1 > Controls; both ask first.

Folders
-------
resources\game       your imported game (delete it to run the setup again)
resources\settings   settings.toml
resources\saves      saved games and the game's cache (the console hard disk)
resources\logs       logs and crash dumps: attach mechassault.log to bug reports
resources\runtime    the compiler and the game code built on your PC
licenses             licences of the included software

If Windows or your antivirus warns
----------------------------------
MechAssault.exe isn't signed with a paid code-signing certificate and few people have downloaded it yet, and on the
first start it builds the game code with the compiler that comes with it (clang.exe, lld-link.exe) and loads the
MechAssault.dll it made. Windows SmartScreen and many antivirus programs warn about programs like that. Nothing it does
touches anything outside the MechAssault folder (and your Desktop shortcut, if you ticked it). Microsoft Defender finds
nothing in it (scanned before release).
  - "Windows protected your PC" (SmartScreen): click More info, then Run anyway. It asks once for that file. To avoid
    it for the whole folder, right-click the downloaded .zip before unzipping, choose Properties, tick Unblock, OK.
  - A file quarantined or deleted (usually MechAssault.exe, MechAssault.dll, clang.exe or lld-link.exe): restore it
    from the antivirus's quarantine (Windows Security: Virus & threat protection, Protection history) and choose
    Allow on device, then add an exclusion for the MechAssault folder (Manage settings, Exclusions, Add an exclusion,
    Folder) and start MechAssault.exe again.
Only do this for a copy from the project's own release or from the person who builds it. If in doubt, check the file
at virustotal.com first.

Reporting a problem
-------------------
After a crash a message box offers to save a problem report: a zip on your Desktop
(MechAssault-report-<date>-<time>.zip) with the logs, the newest crash dumps, settings.toml and a short info.txt.
Nothing is sent by itself: attach the zip to your report. To make one any time (for a freeze, say), start
MechAssault.exe --save-report (Windows key + R, then drag MechAssault.exe into the box and add --save-report).
The log (resources\logs\mechassault.log) lists Windows, the CPU, the graphics card and its driver, the settings, each
controller plugged in, and any warnings and errors; a crash adds the crash address and call stack.
If the picture stops for 10 seconds (a freeze), the game notes what it was doing in the log and a small .freeze.dmp
in logs\CrashDumps; the report takes both, so save one after a freeze too.

If the setup says your copy is a release it does not support, it also saves MechAssault-copy-check.txt on your
Desktop with the copy's region, version, build date and fingerprints: send that file. MechAssault.exe --check-copy
makes the same check on any default.xbe, game folder or disc image you choose. It only reads; nothing is changed.

MechAssault is a trademark of Microsoft Corporation. This project is not affiliated with or endorsed by Microsoft,
Day 1 Studios or WizKids.
