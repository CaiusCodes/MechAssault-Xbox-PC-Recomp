# MechAssault Xbox PC Recomp

Play the original Xbox **MechAssault** natively on Windows. No emulator.

Up to 4K, 60 or 120 FPS, real widescreen (16:9 and 21:9), keyboard and mouse, split-screen and LAN multiplayer.

**Free and open-source.** If you enjoy it, you can [support me on Ko-fi](https://ko-fi.com/caiuscodes).

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/caiuscodes)

![Main menu](docs/screenshots/main-menu.jpg)

> **You need your own copy of MechAssault.** This download contains no game files. The setup copies what it needs from
> your own disc image or game folder.

## How to install

**[Download the latest release](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest)**

1. Extract the **MechAssault** folder anywhere you like (not inside Program Files).
2. Run **MechAssault.exe**.
3. Pick your MechAssault disc image (`.iso`) or game folder, or drag it onto the window.
4. Choose your options and press **Play**.

The first start takes about a minute while it sets the game up for your PC. After that, just run `MechAssault.exe`.

![Setup](docs/screenshots/setup.png)

### What you need

- Windows 10 or 11 (64-bit)
- A graphics card that supports DirectX 12 (laptop graphics work too)
- **MechAssault (USA) Rev 1**, the version most copies are. If the setup says your copy isn't supported, it saves a
  small `MechAssault-copy-check.txt` on your Desktop that tells you which version you have.

## Features

- **Sharp graphics:** up to 4K, anti-aliasing, FSR upscaling and sharpening
- **Smooth:** 60 FPS (the Xbox ran at 30), or 120 FPS, without speeding the game up
- **Real widescreen:** see more of the battlefield at 16:9 or 21:9, with the HUD at the screen's edges
- **Draw distance:** see further than on the Xbox
- **Keyboard and mouse:** mouse look and aim, and you can change every key
- **Controllers:** Xbox and other gamepads work as on the Xbox
- **Unlock the whole campaign:** play any mission from the start (optional)
- **Settings any time:** press **F1** in game, changes apply straight away
- **Updates built in:** F1 > Check for updates

![Gameplay](docs/screenshots/gameplay.jpg)

![Settings menu (F1)](docs/screenshots/settings.jpg)

## Controls (keyboard and mouse)

| Key | Action |
|---|---|
| W A S D | Move |
| Mouse | Turn and aim |
| Left click | Fire |
| Right click, Q or mouse wheel | Change weapon |
| 1, 2, 3 | Energy, ballistic, missile weapon |
| Space | Jump jets |
| Shift or F | Defense |
| Esc | Pause |
| F1 | Settings |

You can change the keys in **F1 > Controls**.

## Multiplayer

- **Split-screen:** two players on one PC (Multiplayer > Local Xbox).
- **LAN or virtual LAN:** play together over a home network, or over the internet with a virtual LAN such as Radmin
  VPN, ZeroTier, Hamachi or Tailscale (Multiplayer > System Link).

To play over a virtual LAN:

1. Everyone uses the same release of this port.
2. Everyone joins the same virtual LAN, then picks it in **F1 > Network**.
3. One player hosts in **Multiplayer > System Link**, and the others join from the games list.

Windows Firewall may ask to allow MechAssault the first time. Xbox Live no longer exists, so it isn't offered.

![Split-screen](docs/screenshots/splitscreen.jpg)

## Something wrong?

[Open an issue](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues) and tell me what happened.

- **After a crash**, the game offers to save a problem report (a zip on your Desktop). Please attach it.
- **Otherwise**, attach `resources\logs\mechassault.log` from the MechAssault folder.
- **Press F8 in game** to mark a bug: it saves a picture and a note in `resources\logs\bugs`.

**Antivirus or SmartScreen warning?** The game isn't code-signed, so Windows may warn you. `ANTIVIRUS.txt` in the
folder explains how to allow it safely.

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
copy on the first start. More notes are in `docs/`.

</details>

## Credits

- [XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp) by TGP482, the Xbox recompilation toolkit this is built on
- The Breakdown Xbox PC port, which shares its setup, renderer, input and updater
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez et al. (anti-aliasing) and AMD FidelityFX Super Resolution 1
  (upscaling)

The port's own code is released under [The Unlicense](LICENSE). The SDK and third-party parts keep their own licences
(`sdk/LICENSE`, `sdk/THIRD_PARTY.txt`).

---

*MechAssault, BattleTech, Xbox and Microsoft are trademarks of their respective owners. This is a fan project and is
not affiliated with or endorsed by them.*
