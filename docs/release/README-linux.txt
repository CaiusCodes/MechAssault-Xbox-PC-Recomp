Breakdown - native Linux version (unofficial)
=============================================

This is a native Linux version of Namco's Breakdown (original Xbox, 2004), made by static recompilation. It runs
without Wine or Proton: the picture goes through Vulkan (vkd3d-proton's Direct3D 12 on Vulkan, built as a Linux
library), the sound through PipeWire or PulseAudio, controllers through SDL.
It contains no game code and no game files. You need your own copy of the original Xbox game.

Needs: a 64-bit Linux with Vulkan 1.3 drivers (Mesa RADV for AMD, the NVIDIA driver, Mesa ANV for Intel) and a
recent glibc (2.39 or newer: SteamOS 3.7 and later, CachyOS, Arch, Fedora 40, Ubuntu 24.04 and later).

First start
-----------
1. Extract this folder anywhere you can write to, for example ~/Games/Breakdown.
2. Start ./Breakdown (double click it in the file manager, or run it in a terminal).
3. The setup window asks for your game: a disc image made from your original disc (.iso: a full disc dump or an
   xiso), or the folder with the extracted game files (default.xbe and the romdata and stream folders). A copy beside
   this folder is found by itself. Breakdown (USA) is the release this version supports. Your own image or folder is
   only read, never changed. Without a desktop (Steam Deck Game Mode) import once from desktop mode, or run
   ./Breakdown --import /path/to/your/copy
4. The game's code is then built for your PC from your copy (a few minutes on a Steam Deck; this happens once), and
   the game starts.

Steam Deck
----------
Add it to Steam in desktop mode: Steam > Games > Add a Non-Steam Game > Browse > this folder's Breakdown. It then
starts from Game Mode with the Deck's controls. Do the first start (step 3) in desktop mode.

Keys, settings and folders
--------------------------
As in the Windows version: F1 opens the settings (on a controller hold Back and press Start), F2 the FPS counter,
F8 marks a bug. Settings are in resources/settings/settings.toml, saves in resources/saves, logs in resources/logs
(breakdown.log), the compiler and the game code built on your PC in resources/runtime.
Run in a terminal, ./Breakdown prints a crash's call stack; the log has it too.

Breakdown is a trademark of Bandai Namco Entertainment. This project is not affiliated with or endorsed by Bandai
Namco or Microsoft.
