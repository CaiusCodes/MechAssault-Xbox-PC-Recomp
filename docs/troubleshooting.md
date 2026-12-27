# Troubleshooting

## Setup won't accept my copy

This version supports **MechAssault (USA) Rev 1**, the 2003 reissue most copies are. The original 2002 disc, MechAssault (USA, Europe), plays the campaign and Local split screen; LAN / Virtual LAN, Grinder+, downloadable content and any 'Mech in missions need Rev 1. Copies patched by a mod pack or dump tool (region-free, HDD-ready, re-signed) are fine as long as the game code is unchanged.

Setup accepts a disc image made from your original disc (`.iso`: a full disc dump or an xiso), or a folder of extracted game files with `default.xbe` and the `.mgf` files beside it.

If setup says your copy isn't supported, it saves `MechAssault-copy-check.txt` on your Desktop with the copy's region, version, build date and fingerprints. Attach that file to a [GitHub Issue](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues). On Windows, you can run the same check on any copy with `MechAssault.exe --check-copy`. It only reads your files.

## My 2002 disc doesn't start on Linux after an update

If it says the program for your copy could not start, the update came from v0.8.3 or older, whose updater leaves that program out. Download the [Linux release](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz) and extract it over your MechAssault folder. Your game, saves and settings are kept.

## Windows SmartScreen or my antivirus blocks the game

The game isn't code-signed, so Windows and some antivirus programs may warn about it. `README.txt` in the MechAssault folder explains how to allow it safely.

## Motion isn't smooth

The game runs at 60 FPS by default. On a display whose refresh rate 60 doesn't divide evenly (100 or 144 Hz, for example), use G-Sync or FreeSync, set the display to 60 or 120 Hz, or raise the FPS limit under **F1 → Display**. In fullscreen, **Refresh rate** marks the rates that suit 60 FPS.

## A new display mode went wrong

A new display mode or resolution asks to be kept, and goes back by itself after 15 seconds if you don't confirm it. **Reset** at the bottom of the F1 menu puts every Display and Graphics setting back to its default.

## System Link can't find a game

- Everyone needs the same version of this port and a Rev 1 copy of the game.
- On a virtual LAN, if games still don't show up, put its IP address in `lan_adapter` in `resources\settings\settings.toml` on every PC.
- Allow MechAssault through Windows Firewall when it asks.
- To join over the internet without a virtual LAN, the host forwards UDP ports 21000 to 21002 and turns on **F1 → Game → Internet play → Allow internet players**, and the others enter the host's address under **F1 → Game → Internet play → Join address**. With that switch off, the host does not hear players from outside its own networks.

## Reopening setup

On Windows, start `MechAssault.exe --setup` to open setup again. To import a different copy on either platform, delete the `resources/game` folder and launch the game again. Your saves and settings stay.

On Linux without a desktop (Steam Deck Game Mode), import from a terminal with `./MechAssault --import /path/to/your/copy`.

## Where things are kept

| Folder | Contents |
|---|---|
| `resources/game` | Your imported game |
| `resources/settings` | `settings.toml` |
| `resources/saves` | Saved games and the game's cache (the console's hard disk) |
| `resources/logs` | Logs, crash dumps and F8 bug marks |
| `resources/runtime` | The compiler and the game code built on your PC |
| `licenses` | Licences of the included software |
