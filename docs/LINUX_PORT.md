# MechAssault on Linux and the Steam Deck: status

Branch `linux-deck` (local only). Work of 2026-12-01 to 2026-12-03. "Seen" means tested and read from logs or
screenshots; "reasoned" means written and checked by reading only.

## Steam Deck results (SteamOS 3.8, RADV, desktop mode)

| Test | Result |
|---|---|
| Wine's HLSL compiler (Proton 10) on the 39 shaders dumped on the PC (menus, splitscreen, SMAA) | seen: all compile, 0.9 s in all, worst 0.3 s |
| Test zip under Proton 10: unzip, setup from the Rev 1 .iso, game code build under Wine | seen: zip unpacks (`/` names, modes), import 8 s, game code 70 s |
| Under Proton: controller, sound, menus, two-player splitscreen on Colosseum | seen: Steam Deck pad found, sound peaks logged, 60 fps; title thread 6.2 to 7.0 ms of work a frame, renderer 3.7 ms |
| Native build (own `ma-build` distrobox, clang 20, vkd3d-proton 3.1 copied from Breakdown's build) | seen: 11 compile errors fixed, runs on Wayland, splitscreen at 60 fps; title thread 5.2 to 5.5 ms, renderer 2.5 ms |
| Native release tarball (138 MB, LLVM release clang/ld.lld) | seen: unpacks, `--import <iso>` imports and builds the game code in 68 s and exits, the game starts and plays |
| Pipeline recipes on a fresh install (native, fresh Mesa and shader caches, splitscreen) | seen: freezes after the map appears 250 + 570 + 457 ms without, 130 + 329 ms with `config/pipelines.txt` |
| System Link | seen: fails on Linux, native and Proton: UDP 1000/1001 are below 1024, which Linux keeps for root (`bind ... failed (10013)`) |
| Game Mode, launched by Steam from two test shortcuts ("MechAssault (Proton test)", "MechAssault (native test)"), Deck otherwise idle | seen 2026-12-05: Proton 10 gets Steam Input's virtual pad as XInput Controller #1 (28DE:11FF), sound plays, splitscreen on Colosseum at 60 fps, title thread 5.9 to 6.6 ms, 0 frames over 16.7 ms; native gets "Steam Deck Controller" (28DE:1205, SDL type unknown), sound stream open, splitscreen at 60 fps, title thread 5.6 to 5.9 ms, 0 over |
| Stick and button mapping with a person's hands, j listening to the native sound | not done |
| Proton first start (zip at 367cfe1) | one crash (C0000005 in guest function 0001A036, a write to 0x200000000) right after the game code build, while another project compiled on all cores; eight later starts ran fine, four with a full rebuild and two of those with all eight cores loaded (1 in 9). Not understood yet (runs/deck-proton-crash-gp1.log, since lost). 0x1A036 is the XAPI heap's free-block coalescing: the write is its free-list unlink (`mov [ecx+4], edx` at 0x1A083 or 0x1A0F2) with a neighbour block's list pointer 0xFFFFFFFC, which lands just past the 4 GB guest space in the guard. So the heap was already damaged (a block freed twice, written after it was freed, or used by two threads at once); the crash only shows where it was found. Needs the guest stack from another occurrence |

## Ported from Breakdown (all on the PC too)

| Breakdown change | MechAssault |
|---|---|
| a4d1623 `1.#INF` as `asfloat(0x7F800000u)`, zip with `/` names, XBE_SHADER_SOURCES, long-frame log | ported |
| 7a4f755 shaders compiled ahead, pipeline recipes, Wine updater/shortcut | ported; stage = the level's `z:\<hex>.cache` file through a new `GameInfo::file_opened` hook; `config/pipelines.txt` holds 1,391 recipes in 23 stages (all 20 missions, the front end, Colosseum) |
| 25cbaf2 Steam's virtual pad under Wine; Exit game | ported |
| 3d0c432 to 4963faf frame log, HLE call times, cheaper push buffer recording | ported |
| 2ff5294, 3656f57, 7e5907e native Linux build | ported and adapted (below) |

## Native build: MechAssault's own pieces

- `src/common/app_build.h` MECHASSAULT_APP; keyboard_pad.cpp takes it; mouse_aim.cpp uses SDL's relative mouse.
- The button prompts draw without GDI+ since the Kenney icons (`src/game/prompt_canvas.cpp`), so the native build has
  them too; not seen on a Deck yet.
- Windows only for now: `--check-copy`, the problem report zip, updates in place (the release page opens). The lobby goes through curl.
- Monitors through SDL, network adapters through getifaddrs, F8 pictures through SDL.
- `--import` imports, builds the game code and exits. Rev 1 only, as the Windows release.

## Test aids

- `XBE_CAMPAIGN_NODE=LEVEL05` makes that campaign node the one being played. `runs/sweep.ps1` (not in git) plays
  every mission from Select Mission: the left stick moves the list there (`ly 300 -32767`); scripted d-pad presses don't.
- `XBE_OPENLOG=1` logs every file the title opens.

## Left

1. System Link: done (ports below 1024 moved up by 20000 in every build, 77084df).
2. The one-off Proton first-start crash; the multiplayer maps' recipes beyond Colosseum; Proton 11 and Experimental;
   j's own play (sticks under Steam Input, mouse, keys, sound) on both builds.
