# MechAssault Xbox PC Recomp

Play the original Xbox **MechAssault** natively on Windows. No emulator.

60 FPS, real widescreen, sharper graphics, keyboard and mouse, split-screen and LAN multiplayer.

**Free and open-source.** If you enjoy it, you can [support me on Ko-fi](https://ko-fi.com/caiuscodes).

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/caiuscodes)

![Main menu](docs/screenshots/main-menu.jpg)

> **You need your own copy of MechAssault for the original Xbox.** This download contains no game files. The setup
> copies what it needs from your own disc image or game folder.

## How to install

**[Download the latest release](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest)**

1. Extract the **MechAssault** folder anywhere you like (not inside Program Files).
2. Run **MechAssault.exe**.
3. Pick your MechAssault disc image (`.iso`) or game folder, or drag it onto the window.
4. Choose your options (fullscreen, desktop shortcut, language, where to keep saves) and press **Play**.

The first start takes about a minute while it sets the game up for your PC. After that, just run `MechAssault.exe`.
Your disc image isn't needed any more.

![Setup](docs/screenshots/setup.png)

### What you need

- Windows 10 or 11 (64-bit)
- A graphics card that supports DirectX 12 (laptop graphics work too)
- **MechAssault (USA) Rev 1**, the version most copies are. Region-free and hard-drive copies work too. If the setup
  says your copy isn't supported, it saves `MechAssault-copy-check.txt` on your Desktop saying which version you have.

![Crew in the 'Mech hangar](docs/screenshots/hangar.jpg)

## Features

- **Smooth:** 60 FPS (the Xbox ran at 30), without speeding the game up. 120 FPS works too.
- **Real widescreen:** see more of the battlefield at 16:9 or 21:9, with the HUD at the screen's edges
- **Sharper:** up to 4x the Xbox's resolution, anti-aliasing, FSR upscaling and sharpening
- **See further:** adjustable draw distance, field of view and brightness
- **Keyboard and mouse:** mouse look and aim, mouse in the menus, and you can change every key
- **Controllers:** Xbox and other gamepads work as on the console
- **English, French or German**, text and speech
- **Unlock the whole campaign:** play any mission from Select Mission (optional)
- **Settings any time:** press **F1**, changes apply straight away
- **Updates built in:** F1 > Check for updates keeps your game, saves and settings

![Gameplay](docs/screenshots/gameplay.jpg)

![Settings menu (F1)](docs/screenshots/settings.jpg)

![A 'Mech under an open sky](docs/screenshots/open-sky.jpg)

## Controls (keyboard and mouse)

| Key | Action |
|---|---|
| W A S D | Move |
| Mouse | Turn and aim |
| Left click | Fire |
| Right click, Q or mouse wheel | Change weapon |
| 1, 2, 3 | Energy, ballistic, missile weapon |
| Space (hold) | Jump jets |
| Shift or F | Defense |
| Tab | Scoreboard |
| Esc | Pause |
| F1 | Settings |
| F2 | FPS counter |
| F8 | Mark a bug |

You can change the keys in **F1 > Controls**. Controllers use the original console controls.

## Multiplayer

- **Split-screen:** two players on one PC (Multiplayer > Local Xbox).
- **LAN or virtual LAN:** play over a home network, or over the internet with a virtual LAN such as Radmin VPN,
  ZeroTier, Hamachi or Tailscale (Multiplayer > System Link).

To play over a virtual LAN:

1. Everyone uses the same version of this port and a Rev 1 copy of the game.
2. Everyone joins the same virtual LAN, then picks it in **F1 > Network**.
3. One player hosts in **Multiplayer > System Link**, and the others join from the games list.

Windows Firewall may ask to allow MechAssault the first time. Xbox Live no longer exists, so it isn't offered.

![Split-screen](docs/screenshots/splitscreen.jpg)

![Select Mission](docs/screenshots/mission-select.jpg)

## Something wrong?

1. If something looks wrong while you play, press **F8** to mark the moment (it saves a picture and a note).
2. After a crash, the game offers to save a problem report on your Desktop. Otherwise, start
   `MechAssault.exe --save-report`.
3. [Open an issue](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues) and attach the report's zip.

Nothing is ever sent automatically.

**Antivirus or SmartScreen warning?** The game isn't code-signed, so Windows may warn you. `ANTIVIRUS.txt` in the
folder explains how to allow it safely.

**Good to know:** only the Rev 1 disc is supported for now (not the original 2002 disc), and not every campaign mission
has been played through on this version yet.

![A 'Mech in flames](docs/screenshots/burning-mech.jpg)

## For developers

<details>
<summary>Building from source</summary>

You need Visual Studio 2022 or later with the C++ workload, LLVM clang, CMake and Ninja. Put your Rev 1 game files in
`game_files\MechAssault (USA) (En,Fr,De) (Rev 1)\` (ignored by git), then:

```
scripts\b.bat cmake --preset release -B out/build/rev1 "-DXBE_ASSETS_DIR=%CD%/game_files/MechAssault (USA) (En,Fr,De) (Rev 1)" -DXBE_GENERATED_DIR=%CD%/generated-rev1
scripts\b.bat cmake --build out/build/rev1 -j 6
release.bat rev1
```

`release.bat rev1` makes the download package. It contains no game code: each player's PC builds it from their own
copy on the first start. A native Linux / Steam Deck build is described in [docs/LINUX_PORT.md](docs/LINUX_PORT.md).
More notes are in the [docs](docs) folder.

</details>

## Credits

- [XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp) by TGP482, the Xbox recompilation toolkit this is built on
- The Breakdown Xbox PC port, which shares its setup, graphics, input and updater
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez et al. (anti-aliasing) and AMD FidelityFX Super Resolution 1
  (upscaling)
- [Dear ImGui](https://github.com/ocornut/imgui) and [SDL](https://github.com/libsdl-org/SDL) (settings menu and
  controllers)

The port's own code is released under [The Unlicense](LICENSE). The SDK and third-party parts keep their own licences
([sdk/LICENSE](sdk/LICENSE), [sdk/THIRD_PARTY.txt](sdk/THIRD_PARTY.txt)).

---

*MechAssault, BattleTech, Xbox and Microsoft are trademarks of their respective owners. This is a fan project and is
not affiliated with or endorsed by them.*
