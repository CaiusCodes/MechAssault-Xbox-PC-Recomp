<div align="center">
  
# MechAssault Xbox PC Recomp

<img src="docs/screenshots/main-menu.jpg" alt="MechAssault title screen in 16:9" width="100%">

A native Windows and Linux PC port of **MechAssault** for the original Xbox, built using static recompilation.

Widescreen, up to 4x the original resolution, **up to 240 FPS**, full keyboard and mouse controls.

### [Download&nbsp;for&nbsp;Windows](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault.zip) &nbsp;·&nbsp; [Download&nbsp;for&nbsp;Linux](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz)

<em>Requires your own copy of MechAssault for the original Xbox.<br>No original game files or assets are included.</em>

Free and open-source.

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/caiuscodes)

</div>

## New in v0.8.5

- **New:** Alt+Enter switches between the window and fullscreen
- **New:** F1 > Game > Skip intro starts the game at the title screen (off by default)
- **Changed:** all four camera views are in one place, F1 > Camera > View, and V or D-pad up goes through them all; the shoulder views have a camera distance of their own
- **Fixed:** a crash that could happen while the game started, mostly on its very first start
- **Fixed:** the camera no longer jitters when you turn quickly with W, A, S and D
- **Fixed:** in windowed mode, the title bar moves the window again during a mission instead of sending it to the bottom of the screen
- **Fixed:** the game's restart at the end of a mission no longer looks like the game closing to the program that started it. RecompLauncher ended the play session there and could take the focus, in the movie after a mission. On Windows, Task Manager now shows two MechAssault programs: the game, and a small one that stays open until you quit

### v0.8.4

- **New:** Grinder+, first-person and over-the-shoulder views, camera settings, a remastered HUD option, stick and button icon settings, a restart mission key, remembered 'Mech and hosting choices, and the original 2002 disc on Linux and the Steam Deck
- **Fixed:** hollow or inside-out 3D 'Mechs in Select 'Mech ([#14](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues/14))
- **Fixed:** on a wide screen, the ammo number, weapon level bars, jump jet symbol and defence arc now stay with the weapon gauge at the screen's edge

Details of every version are on the [Releases page](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases).

## Features

### Graphics & Performance

- **Real widescreen:** 16:9, 21:9 or your screen's own shape and the HUD at the screen's edges
- **Render scaling:** 2x, 3x or 4x the original resolution
- **High frame rates:** 60 FPS by default or 120, 144, 165, 240 or uncapped at the game's normal speed
- **Image quality:** FXAA or SMAA, FSR 1 upscaling, sharpening, anisotropic filtering (16x by default) and enhanced texture detail
- **Softer look, same art:** soft edges on 'Mech shadows and smooth filtering of the stretched ground textures, each with an Original setting
- **AI textures (optional, experimental):** F1 > Textures > AI 2x or AI 4x upscales the game's textures on your own PC from your own game files, and keeps them for next time
- **Draw distance:** up to 3x the original with adjustable field of view and brightness
- **Camera (F1 > Camera):** distance from 50% to 200% (the original and the shoulder view each keep their own), height and camera shake, each player in split-screen with their own; 100% is the original view
- **First-person and over-the-shoulder views (F1 > Camera > View):** look from the 'Mech's head or over its shoulder, with aim that still lands where the crosshair is; V or D-pad up switches, C or D-pad left/right picks the shoulder; the original view is the default
- **Remastered HUD (optional):** F1 > Display > HUD style redraws the weapon gauge, radar and crosshairs sharp at any resolution, in the original's places; the original HUD stays the default
- **Display options:** fullscreen, borderless or windowed, V-Sync, FPS limit and FPS counter

### Controls & Quality of Life

- **Keyboard and mouse:** mouse look and aim, fully rebindable keys and mouse buttons, and mouse support in menus
- **Button icons that match what you hold:** the original Xbox art, or Xbox, PlayStation, Nintendo Switch, Steam Deck or keyboard and mouse icons, picked automatically from what you used last or set in F1 > Controls
- **3D 'Mechs in Select 'Mech:** the six 'Mechs that had no video walk on the spot in real time instead of a black panel
- **Controller support:** any XInput or SDL controller, with the original console layout; separate dead zones and horizontal and vertical sensitivity for the sticks, with a live view of them; right stick up looks up (F1 > Controls > Invert Y to change it)
- **Remembers your choices:** multiplayer starts with your last 'Mech and skin, and New Game with the settings you last hosted with
- **Quick restart:** a key of your choice opens the pause menu's Restart Mission question
- **Settings at any time:** press F1, and changes apply straight away
- **Built-in updater** and **Exit Game** on the title menu
- **Portable installation:** saves and settings stay in the game folder

### Multiplayer & Extras

- **Split-screen:** two players on one PC, the second with a controller
- **LAN / Virtual LAN** (the Xbox's System Link): over a home network, or online with a virtual LAN (Radmin VPN, ZeroTier, Hamachi: no settings needed; Tailscale with a join address) or direct address ([how to play online](docs/multiplayer.md)); 'Mechs update 20 times a second instead of 5
- **A friendlier games list:** your profile is asked for once, each game shows its ping, X searches again at once, and the lobby shows how many players are in. Two players on one PC can join a LAN game together (second controller), and when the host quits a match everyone gets back into a lobby with the same settings. In the lobby, click your 'Mech or Skin to change it
- **Grinder for up to 4 players:** the co-op mode against waves of enemy 'Mechs, now over LAN / Virtual LAN too
- **Grinder+:** Grinder in numbered waves, alone or together, with a start wave, number of enemies, difficulty, respawns, repairs and bosses of your choice; it keeps your best wave (Rev 1 only)
- **Cheats (F1 > Cheats):** unlock the whole campaign, any 'Mech in missions, infinite health and ammo, upgraded weapons, instant weapon charge and no weapon cooldown. Campaign only, never in multiplayer
- **Three languages:** text and speech in English, Français and Deutsch
- **Downloadable content:** import the multiplayer maps, 'Mechs and game types you downloaded on your own Xbox, from setup or F1 > Game (none is included)

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/screenshots/splitscreen.jpg" alt="Two-player split-screen"></td>
    <td width="50%"><img src="docs/screenshots/open-sky.jpg" alt="A 'Mech under an open sky"></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/screenshots/hangar.jpg" alt="Crew in the 'Mech hangar"></td>
    <td width="50%"><img src="docs/screenshots/mission-select.jpg" alt="Select Mission"></td>
  </tr>
</table>

## Download & Installation

1. Download the [Windows](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault.zip) or [Linux](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz) release and extract the **MechAssault** folder anywhere you can write to (not Program Files).
2. Run `MechAssault.exe` on Windows or `MechAssault` on Linux.
3. Select your copy of the game: a disc image (`.iso`) or a folder of extracted game files. A copy inside or next to the MechAssault folder is found automatically.
4. Choose your options and click **Install** (all options are also in the in-game settings).

The first launch prepares the game for your PC. It takes a minute or two (a few minutes on a Steam Deck) and only happens once. Your original copy is never changed and isn't needed afterwards.

**To reopen setup:** on Windows, start `MechAssault.exe --setup`. On Linux, setup only imports the game; to import a different copy, delete `resources/game` and launch again.

Playing on a Steam Deck? See [Steam Deck setup](docs/steam-deck.md).

### System Requirements

- **Windows:** Windows 10 or 11 (64-bit) with a DirectX 12 compatible graphics card
- **Linux:** 64-bit (x86-64) with Vulkan 1.3 drivers and glibc 2.39 or newer
- Your own copy of **MechAssault (USA) Rev 1**, the 2003 reissue most copies are. Region-free and HDD-ready copies work. The original 2002 disc, MechAssault (USA, Europe), also plays the campaign and split screen, on Windows and Linux; LAN / Virtual LAN, Grinder+, downloadable content and any 'Mech in missions need Rev 1

## Controls

Press **F1** at any time to open the PC settings, or on a controller hold **View** (Back) and press **Menu** (Start). Keys, mouse buttons, sensitivity, dead zones and button icons are under **F1 → Controls**; controllers use the original console layout.

<img src="docs/screenshots/settings.jpg" alt="The F1 settings menu" width="100%">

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
| Esc | Pause |
| F1 / F2 / F8 | Settings / FPS counter / mark a bug |
| Alt + Enter | Window / fullscreen |

</details>

## Updates

Use **F1 → Check for updates**. The update installs in a click and keeps your game, saves and settings. On Linux it needs `curl` and `tar`, which SteamOS and most desktops include.

**Using the 2002 disc on Linux?** The updater in v0.8.3 and older doesn't know about the 2002 disc's program and leaves it out. Download the [Linux release](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz) once and extract it over your folder. Rev 1 copies can update in the game as usual.

## Known Limitations

- Not every campaign mission has been played through on this version yet.
- The Linux version has mostly been tested on the Steam Deck. A 2002 copy plays the campaign and Local split screen there too.
- LAN / Virtual LAN only finds games hosted with the same version of this port.
- LAN / Virtual LAN is the supported way to play together over a network. Online in the Multiplayer menu is greyed out and not part of this build.
- Windows SmartScreen or your antivirus may warn about the unsigned executable; the release's `README.txt` explains how to allow it.

## Reporting Issues

Press **F8** the moment a bug happens. It saves a screenshot and a note of where you were and what you were doing. Then close the game and:

- **Windows:** after a crash, the game offers to save a problem report ZIP on your Desktop. To make one at any time, start `MechAssault.exe --save-report`.
- **Linux:** zip the `resources/logs` folder.

[Open a GitHub Issue](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues), describe what happened and attach the ZIP. Nothing is ever sent automatically.

Setup won't accept your copy, or something else isn't working? See [Troubleshooting](docs/troubleshooting.md).

## Building from Source

**Windows:** you'll need Visual Studio 2022 or later with the C++ workload, LLVM clang, CMake, Ninja and your own Rev 1 copy of the game. Put the game files in `game_files\MechAssault (USA) (En,Fr,De) (Rev 1)\`, then run:

```
scripts\b.bat cmake --preset release -B out/build/rev1 "-DXBE_ASSETS_DIR=%CD%/game_files/MechAssault (USA) (En,Fr,De) (Rev 1)" -DXBE_GENERATED_DIR=%CD%/generated-rev1
scripts\b.bat cmake --build out/build/rev1 -j 6
release.bat rev1
```

**Linux:** the native version builds with CMake and clang through `sdk/cmake/XbeRecompLinux.cmake`, which lists what it needs, and `tools/make_linux_release.sh` packages it. See the [Linux notes](docs/LINUX_PORT.md).

Releases contain no game code: each player's PC builds it from their own copy on the first launch.

## Development & Credits

- [XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp) by TGP482 – Original Xbox static recompilation framework.
- [Breakdown Xbox PC Recomp](https://github.com/CaiusCodes/Breakdown-Xbox-PC-Recomp) – Shared setup, graphics, input, Linux and update code.
- [XbSymbolDatabase](https://github.com/Cxbx-Reloaded/XbSymbolDatabase) by the Cxbx-Reloaded team – Xbox library symbol data.
- [LLVM](https://llvm.org) – Builds the game on your PC.
- [vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) and [vkd3d](https://gitlab.winehq.org/wine/vkd3d) – DirectX 12 on Vulkan for the Linux version.
- [Input Prompts](https://kenney.nl/assets/input-prompts) by [Kenney](https://kenney.nl) (CC0) – Button icons.
- [SDL3](https://www.libsdl.org), [Dear ImGui](https://github.com/ocornut/imgui), [toml++](https://github.com/marzer/tomlplusplus), [Zydis](https://github.com/zyantific/zydis), [SMAA](https://github.com/iryoku/smaa), [ncnn](https://github.com/Tencent/ncnn) (with glslang), [stb_dxt](https://github.com/nothings/stb) and Kim2091's [PBRify_UpscalerSPANV4](https://github.com/Kim2091/PBRify_Remix) (CC0), the optional AI texture upscaler.
- AMD FidelityFX Super Resolution 1 – Upscaling algorithm.

The port's own code is released under [The Unlicense](LICENSE). The SDK and third-party components keep their own licences: see [sdk/LICENSE](sdk/LICENSE), [sdk/THIRD_PARTY.txt](sdk/THIRD_PARTY.txt) and the `licenses` folder in the release.

---

*MechAssault and Xbox are trademarks of Microsoft. BattleTech is a trademark of its respective owner. This is an independent fan project and is not affiliated with or endorsed by Microsoft, Day 1 Studios or any trademark holder.*
