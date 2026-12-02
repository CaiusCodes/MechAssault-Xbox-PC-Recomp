# MechAssault on Linux and the Steam Deck: status

Branch `linux-deck` (local only). Work of 2026-12-01/02, done without the Steam Deck: everything below was either
tested on the Windows PC or only written and reasoned about, and says which.

## Ported from Breakdown

| Breakdown change | MechAssault | Tested |
|---|---|---|
| a4d1623 `1.#INF` written `asfloat(0x7F800000u)` (Wine's HLSL compiler) | ported | PC: builds and draws. Wine's compiler itself: not run (no vkd3d-shader on Windows) |
| a4d1623 release zip with `/` names and Unix modes (`tools/make_zip.ps1`) | ported | PC: zip checked, 41 entries, no `\`, dirs 0755, files 0644 |
| a4d1623 XBE_SHADER_SOURCES dump, XBE_PERF long-frame log | ported | PC: 39 shaders dumped (menus, a splitscreen match, SMAA), long frames logged |
| 7a4f755 shaders compiled ahead, pipeline recipes per stage | ported; stage = the level's `z:\<hex>.cache` file (MechAssault loads levels from the utility drive cache, not the .mgf) through a new `GameInfo::file_opened` hook | PC: first Colosseum visit recorded 52 recipes in 3 stages, the second built the map's 37 pipelines on workers as it loaded |
| 7a4f755 Wine: updater offers Download, setup's shortcut off | ported to MechAssault's own updater and setup (`app::OnWine`) | not under Wine yet |
| 25cbaf2 Steam's virtual pad under Wine (no SteamVirtualGamepadInfo, WGI off, XInput on) | ported | not under Wine yet |
| 25cbaf2 / 2fa0bc2 F1 menu Exit game; Right or A into a page | Exit game added to the menu's foot; the page fix not needed (MechAssault's pages are tabs changed with LB/RB) | PC: builds; Exit not clicked yet |
| 3d0c432 to 4963faf title thread frame log, HLE call times, cheaper push buffer recording, copy arena, SelectVertexShader without allocations | ported (Breakdown's later push buffer correctness fixes that MechAssault never had are left out) | PC: menus and a splitscreen match draw as before; frame log works |
| 2ff5294, 3656f57, 7e5907e native Linux build | brought over and adapted (below) | not compiled: no Linux toolchain on the PC |

PC frame log (XBE_PERF, Windows, 60 fps cap): title thread work per frame 0.5 to 0.7 ms in menus, 1.9 to 2.6 ms
average in a two-player splitscreen match on Colosseum, no frame over 16.7 ms in play. MechAssault's title thread is far
lighter than Breakdown's (which was 3.5 to 10 ms on the Deck), so the Deck's limit is more likely the GPU or Wine's
shader and pipeline building than the title thread. Only the Deck can say.

## Native Linux build: MechAssault's own pieces (written, never compiled)

- `src/common/app_build.h` MECHASSAULT_APP; keyboard_pad.cpp takes it; mouse_aim.cpp uses SDL's relative mouse on Linux.
- Windows only on Linux: the PC button prompts (GDI+; the game's controller icons stay), `--check-copy`, the problem
  report zip, updates in place (the release page opens instead), UPnP router ports (the lobby goes through curl).
- settings monitors and the menu's desktop size through SDL; network adapters through getifaddrs; F8 pictures through SDL.
- Linux host names from GameInfo (`libMechAssault-code.so`, `resources/mechassault.png`); the player's game code is
  recompiled from the entry config (main.toml) as on Windows; saves from SavesDir(); no test mode (MechAssault's
  tests use environment variables), XBE_BACKGROUND keeps the window from being raised.
- `tools/make_linux_release.sh`, `docs/release/README-linux.txt`, `res/mechassault.png`.

## Needs the Deck

1. Proton 10/11/Experimental with `MechAssault-PC-linux-deck-test.zip`: setup from folder and .iso, the game code build
   under Wine, desktop and Game Mode, controller, sound, missions, multiplayer menus, frame times.
2. The 39 dumped shaders through Wine's compiler (`hlslcheck.exe` from Breakdown's rig, copied into `~/ma-test`).
3. A recipe sweep of every mission and map for `config/pipelines.txt`, and before/after first-visit freezes.
4. The native build in its own distrobox: compile, fix, test from the tarball; System Link between two copies
   (Linux SO_REUSEADDR differs from Windows for two copies on one machine) and Deck plus PC; splitscreen with four
   pads; voice line finishing and the Bink intro's pacing under SDL audio.
5. Rev 1 only, as the Windows release (config/2002 is not packaged on either).
