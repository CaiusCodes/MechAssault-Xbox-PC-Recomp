<div align="center">
  
# MechAssault Xbox PC Recomp

<img src="docs/screenshots/main-menu.jpg" alt="MechAssault title screen in 16:9" width="100%">

A native Windows and Linux port of **MechAssault** for the original Xbox, built with static recompilation.

Widescreen, up to 4x the original resolution, **up to 240 FPS**, and full keyboard and mouse controls.

### [Download&nbsp;for&nbsp;Windows](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault.zip) &nbsp;·&nbsp; [Download&nbsp;for&nbsp;Linux](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz)

<em>You need your own copy of MechAssault for the original Xbox.<br>No game files are included.</em>

Free and open-source.

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/caiuscodes)

</div>

## New in v0.8.10

- **Change the match from the lobby:** the LAN / Virtual LAN host presses B (Settings) to change the game type, map or limits, and the other players follow by themselves. It works after a match too
- **No profile screen for LAN:** it uses the profile you picked last. Back (M on a keyboard) in the games list picks another
- **Esc goes back in menus**, and still pauses in a match
- **Random 'Mech:** Y (2 on a keyboard) in a multiplayer lobby, X (1 on a keyboard) in the campaign's Select 'Mech
- **Freeze report (Windows):** if the picture stops for 10 seconds, the game notes what it was doing, and the problem report includes it
- **Simpler F1 choices:** Internal resolution reads 1x to 4x, and FPS limit lists 30, 60, 120, 144, 240, Unlimited and Display
- **Fixed:** fire and smoke disappearing for the LAN host in busy matches, and gunfire showing as squares with AI textures on
- **From Nikguy321's Android port ([#20](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues/20)):** LAN works without an internet connection, the game's LAN TCP port only listens on your own PC, low disk space is read correctly, and a LAN game you left no longer carries over into the next one

Older versions are on the [Releases page](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases).

## Features

### Graphics

- **Widescreen:** 16:9, 21:9 or your screen's own shape, with the HUD at the screen's edges
- **Resolution:** up to 4x the original
- **Frame rate:** 60 FPS by default, or 30, 120, 144, 240, unlimited or your display's rate, always at normal game speed
- **Image quality:** FXAA or SMAA, FSR 1 upscaling, sharpening, 16x anisotropic filtering and enhanced texture detail
- **Shadows and ground:** softer 'Mech shadows that reach the ground and smoother ground textures, each with an Original setting
- **Lighting:** every light in a scene is drawn, as on the Xbox, so missions are no longer too dark
- **Draw distance:** up to 3x the original
- **Display:** fullscreen, borderless or windowed, with V-Sync, brightness and an FPS counter
- **Remastered HUD (optional):** the weapon gauge, radar and crosshairs redrawn sharp at any resolution
- **AI textures (optional, experimental):** upscales the game's textures 2x or 4x on your own PC
- **Original mode:** one switch in F1 > Display puts everything back to how the game shipped (4:3, 30 FPS, the original HUD, textures, camera and controls), and turning it off gives your own settings back

### Camera

- **Four views:** original, right shoulder, left shoulder and first person. Shots always land on the crosshair
- **Adjustable:** distance, height, field of view and camera shake
- **Split-screen:** each player has their own camera

### Controls

- **Keyboard and mouse:** mouse aim, mouse support in menus, and keys and buttons you can rebind
- **Controllers:** any XInput or SDL controller, with the original console layout and adjustable dead zones, sensitivity and Invert Y
- **Button icons:** Xbox, PlayStation, Nintendo Switch, Steam Deck, keyboard and mouse, or the original art. They match what you used last, or you can pick a set

### Campaign & Extras

- **3D 'Mech previews:** the six 'Mechs that had no video in Select 'Mech now walk in real time
- **Cheats (campaign only):** unlock all missions, any 'Mech in missions, infinite health and ammo, and more
- **Quick restart:** set a key to restart the mission
- **Skip intro:** start straight at the title screen (F1 > Game)
- **Remembered choices:** multiplayer starts with your last 'Mech, skin and host settings
- **Three languages:** English, French and German text and speech
- **Downloadable content:** import the maps, 'Mechs and game types you downloaded on your own Xbox
- **Portable:** saves and settings stay in the game folder

### Multiplayer

- **AI 'Mechs (bots):** fill a match with up to 7 bots, Easy to Expert, in Destruction, Last Man Standing and their team versions, alone, in split-screen or in a LAN game you host. They dodge, take pick-ups and break off to repair when badly hurt
- **Longer matches:** kill limits up to 250 or Unlimited and time limits up to 60 minutes or None, and every 'Mech from the start
- **Split-screen:** two players on one PC, the second with a controller
- **LAN / Virtual LAN** (the Xbox's System Link): play on a home network, or online with a virtual LAN such as Radmin VPN or ZeroTier. See [how to play online](docs/multiplayer.md)
- **Smoother network play:** 'Mechs update 20 times a second instead of 5
- **Better lobbies:** a games list with map, mode, players and ping, pings in the lobby and the scoreboard, games from another version greyed out, join a LAN game with two players on one PC, change the map or game type without anyone rejoining, and return to the lobby when the host quits a match
- **Grinder:** co-op against waves of enemy 'Mechs for up to 4 players, now over LAN too
- **Grinder+:** numbered waves with bosses, repairs and difficulty settings, alone or together. It keeps your best wave

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/screenshots/splitscreen.jpg" alt="Two-player split-screen"></td>
    <td width="50%"><img src="docs/screenshots/river-city.jpg" alt="River City at dusk under its street lights"></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/screenshots/hangar.jpg" alt="Crew in the 'Mech hangar"></td>
    <td width="50%"><img src="docs/screenshots/mission-select.jpg" alt="Select Mission"></td>
  </tr>
</table>

## Installation

1. Download the [Windows](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault.zip) or [Linux](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz) version and extract the **MechAssault** folder anywhere except Program Files.
2. Run `MechAssault.exe` on Windows or `MechAssault` on Linux.
3. Select your copy of the game: a disc image (`.iso`) or a folder of extracted game files. A copy in or next to the MechAssault folder is found automatically.
4. Choose your options and click **Install**. You can change them later in the game.

The first launch prepares the game for your PC, which takes a minute or two (a few minutes on a Steam Deck). Your copy is never changed and isn't needed afterwards.

**To import a different copy:** on Windows, run `MechAssault.exe --setup`. On Linux, delete `resources/game` and start the game again.

On a Steam Deck, see [Steam Deck setup](docs/steam-deck.md).

### Requirements

- **Windows:** 64-bit Windows 10 or 11 and a DirectX 12 graphics card
- **Linux:** 64-bit (x86-64), Vulkan 1.3 drivers and glibc 2.39 or newer
- **Your own copy of MechAssault:**

| Copy | What you can play |
|---|---|
| **Rev 1** (USA, 2003), which most copies are | Everything |
| **Original release** (USA, Europe, 2002) | Campaign and split-screen, without LAN / Virtual LAN, Grinder+, AI 'Mechs, downloadable content or any 'Mech in missions |

Region-free and HDD-ready copies work.

## Controls

Press **F1** at any time for the settings. On a controller, hold **View** (Back) and press **Menu** (Start). The menu has six pages (Game, Display, Graphics, Camera & HUD, Controls and Extras), changes apply straight away, and keys, the mouse and sticks are under **F1 > Controls**.

<img src="docs/screenshots/settings.jpg" alt="The F1 settings menu, Graphics page" width="100%">

<details>
<summary><b>Default keyboard and mouse controls</b></summary>

<br>

| Key | Action |
|---|---|
| W, A, S, D | Move |
| Mouse (or I, J, K, L) | Turn and aim |
| Left Click / Enter | Fire |
| Right Click / Q / Mouse Wheel | Cycle weapons |
| 1, 2, 3 | Energy, ballistic, missile weapon |
| Space (hold) | Jump jets |
| Left Shift / F | Defence |
| Tab | Scoreboard |
| T | Team chat |
| M | Start menu |
| V / C | Change view / other shoulder |
| Arrow Keys | D-pad |
| Enter / Backspace | Confirm / back in menus |
| Esc | Pause in a match, back in menus |
| 1 (X) in Select 'Mech, 2 (Y) in the lobby | A random 'Mech |
| F1 / F2 / F8 | Settings / FPS counter / mark a bug |
| Alt + Enter | Window / fullscreen |

</details>

## Updates

Use **F1 > Check for updates**. Your game, saves and settings are kept. On Windows, setup opens once afterwards: click **Install** to get the game ready again, which takes about a minute. On Linux, this needs `curl` and `tar`, which SteamOS and most desktops include.

**With the 2002 disc on Linux:** if you have v0.8.3 or older, download the [Linux version](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz) once and extract it over your folder. The old updater leaves out a file that disc needs.

## Known Limitations

- Not every campaign mission has been played through on this version yet.
- Linux has mostly been tested on the Steam Deck.
- LAN / Virtual LAN needs the same version of this port on every PC.
- **Online** in the Multiplayer menu is greyed out. Use LAN / Virtual LAN instead.
- Windows SmartScreen or your antivirus may warn about the game because it isn't signed. The `README.txt` in the download explains how to allow it.
- On Windows, Task Manager shows two MechAssault programs. This is normal: the small one waits for the game to close.

## Reporting Issues

Press **F8** the moment a bug happens. It saves a screenshot and a note of where you were. Then close the game and make a ZIP:

- **Windows:** run `MechAssault.exe --save-report`. After a crash, the game offers to do this for you.
- **Linux:** zip the `resources/logs` folder.

[Open a GitHub issue](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues), describe what happened and attach the ZIP. Nothing is ever sent automatically.

For problems with setup or anything else, see [Troubleshooting](docs/troubleshooting.md).

## Building from Source

**Windows:** install Visual Studio 2022 or later with the C++ workload, LLVM clang, CMake and Ninja. Put the files of your own Rev 1 copy in `game_files\MechAssault (USA) (En,Fr,De) (Rev 1)\`, then run:

```
scripts\b.bat cmake --preset release -B out/build/rev1 "-DXBE_ASSETS_DIR=%CD%/game_files/MechAssault (USA) (En,Fr,De) (Rev 1)" -DXBE_GENERATED_DIR=%CD%/generated-rev1
scripts\b.bat cmake --build out/build/rev1 -j 6
release.bat rev1
```

**Linux:** build with CMake and clang through `sdk/cmake/XbeRecompLinux.cmake`, which lists what it needs, then package with `tools/make_linux_release.sh`. See the [Linux notes](docs/LINUX_PORT.md).

Releases contain no game code. Each player's PC builds it from their own copy on the first launch.

## Development & Credits

- [XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp) by TGP482 – Original Xbox static recompilation framework.
- [Breakdown Xbox PC Recomp](https://github.com/CaiusCodes/Breakdown-Xbox-PC-Recomp) – Shared setup, graphics, input, Linux and update code.
- [XbSymbolDatabase](https://github.com/Cxbx-Reloaded/XbSymbolDatabase) by the Cxbx-Reloaded team – Xbox library symbol data.
- [LLVM](https://llvm.org) – Builds the game on your PC.
- [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) and [vkd3d](https://gitlab.winehq.org/wine/vkd3d) – DirectX 12 on Vulkan for the Linux version.
- [Input Prompts](https://kenney.nl/assets/input-prompts) by [Kenney](https://kenney.nl) (CC0) – Button icons.
- [SDL3](https://www.libsdl.org), [Dear ImGui](https://github.com/ocornut/imgui), [toml++](https://github.com/marzer/tomlplusplus), [Zydis](https://github.com/zyantific/zydis), [SMAA](https://github.com/iryoku/smaa), [ncnn](https://github.com/Tencent/ncnn) (with glslang), [stb_dxt](https://github.com/nothings/stb) and Kim2091's [PBRify_UpscalerSPANV4](https://github.com/Kim2091/PBRify_Remix) (CC0), the optional AI texture upscaler.
- [Nikguy321](https://github.com/Nikguy321) – Four fixes from their Android port of this game, and bug reports and fixes.
- AMD FidelityFX Super Resolution 1 – Upscaling algorithm.

The port's own code is released under [The Unlicense](LICENSE). The SDK and third-party components keep their own licences: see [sdk/LICENSE](sdk/LICENSE), [sdk/THIRD_PARTY.txt](sdk/THIRD_PARTY.txt) and the `licenses` folder in the release.

---

*MechAssault and Xbox are trademarks of Microsoft. BattleTech is a trademark of its respective owner. This is an independent fan project and is not affiliated with or endorsed by Microsoft, Day 1 Studios or any trademark holder.*
