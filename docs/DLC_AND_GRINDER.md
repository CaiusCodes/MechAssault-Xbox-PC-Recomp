# Downloadable content and Grinder over System Link (research, issue #8)

Research for [issue #8](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues/8): the Xbox Live content,
and Grinder with more than two players. Rev 1 (`default.xbe` 2003-08-08) addresses throughout. Read from the game's
code (`scripts/rev1/xdis2.py`); nothing here was run with real downloaded content, and no content files were used.

## What was released

From the press at the time and a 2023 community archive listing (13 packages, NTSC; PAL ones were made from them):

| When | Price | Content |
|---|---|---|
| Feb 2003 | free | Maps Hell's Kitchen and Stone Cold; light 'Mechs Raven and Corvus |
| May 2003 | free | Capture the Flag with CTF maps Desert Storm and Midtown Mayhem; heavy 'Mechs Loki and Hellbringer |
| 2003 | free (reported) | Maps Demolition Town and Rock Solid, CTF map Jotenheim; game types Giant Killers, Scout Match, Skirmish |
| Nov 2003 | $4.99, the first paid pack | "Objective Package": maps City Under Siege, Magma Fields, Secret Outpost; game types Check It and Take It |

Free to download was never free to redistribute: the port must not ship any of it. Xbox Live for the original Xbox
closed on 15 April 2010, so the only copies left are on players' own consoles and in archives.

## How Rev 1 finds and checks content

Title ID `4D530017`; `T:` is `E:\TDATA\4D530017`. Each package is a folder `T:\$C\<offering ID, 16 hex digits>\`
holding `ContentMeta.xbx`, `Package.ini` and the package's files.

- `XFindFirstContent("T:\")` 0x23D350 / `XFindNextContent` 0x23D49D list the `$C` folders. They check nothing.
- The package manager (`mgCore\Packages`, singleton 0x21E9B0, scan 0x21EB10) opens each one with
  `XLoadContentSignatures` 0x18DAE, which checks the `ContentMeta.xbx` header: key = HMAC-SHA1(XboxHDKey, title ID)
  (0x18A8B), signature = HMAC-SHA1(key, header from 0x14) (0x18AAA), stored in the header's first 20 bytes. The
  XboxHDKey is the console's own, so a package downloaded on one Xbox fails on another until re-signed.
- Every other file is then checked against its signature in `ContentMeta.xbx` (0x21E510), and `Package.ini` is read:
  `[PackageInfo]` VersionNumber, PackageNumber, and a `common` file list (0x21F0D0).
- A package that passes sets bit PackageNumber-1 of a 64-bit installed mask (0x21EE80, read by 0x21E1B0). One that
  fails goes on the list behind "The downloaded content listed below appears to be damaged".
- Uses of the mask: multiplayer missions (`[Mission]` PackageNumber, IniFilePackageNumber, WorldFile, GameType,
  MapName...; 0xD67C0, checked by 0xCEA10), 'Mechs (`DownloadableMechs\MechSet%02d.ini`, `[Mechs]` PackageNumber,
  TemplateUID, NameUID; 0x11D000), `DLCText.mgText`, and game types (0x1099E0): Giant Killers, Scout Match,
  Skirmish, their team versions and Soccer need a package numbered 9 or more; Assault (probably "Take It") and
  CheckIt 14 or more; Capture the Flag and the disc's modes need none (CTF's maps are all downloaded ones).

Rev 1 is the Xbox Live update build, so every downloadable game type is already in its code and no title update
(`$U`) is needed. The 2002 disc got this code only through that update.

## Where the port stands

- The file system already reaches it: `T:\$C\...` is `hdd\E\TDATA\4d530017\$C\...` (`sdk/runtime/kernel/files.cpp`).
- The port's XboxHDKey (kernel export 323, `sdk/runtime/kernel/xboxkrnl.cpp`) is 16 zero bytes. A package copied
  from a console would fail the header check and show as damaged. Re-signing it for the zero key makes it valid:
  only the header's 20-byte signature changes; the files and their hashes stay as they were.
- Signature checks run in the recompiled XAPI with the port's `XcHMAC`, as the save game signatures already do.
- The in-game "Download Content" entry starts `D:\Downloader.xbe` over Xbox Live, which the port hides.

## System Link with mismatched content

- Each player has an installed-packages property (`user1`); the host's session `user1` is the packages its chosen
  mission needs (0xF11C0 -> 0xCFC00, published at 0x946A2 through 0x1CC620). A disc map needs none.
- The games list flags or leaves out a game that needs packages this player lacks (0x92DC8, 0xA5607). Joining one
  says "you do not have the required downloaded content... you need the following packages:" with their names
  (0x92920). In the lobby, a player without the host's packages gets "You do not have the required downloaded content
  to join this game" (0xA3BC5, 0xA228B).
- The lobby's map and 'Mech choices are cut down to the packages everyone has (0xA5E7E, 0xD5430).

So players without content can play the disc's maps with players who have it; only downloaded maps and modes need
everyone to have the pack. The port's own rule (same port version to see a game) is separate and unchanged.

## Grinder

- Game type 6 on `GRI_Colosseum` and `GRI_RiverCity`. Multiplayer > Local Xbox only: the New Game list (0x93A30)
  skips type 6 unless the session mode (`0x1CB280()` +0x35C) is 2, Local Xbox (1 is Xbox Live; 0x1C3F50 treats mode
  2 as host without a network). Local Xbox is one console and two players; System Link takes up to 8, 2 per console.
- Whether it would work over System Link depends on how the game keeps machines in step, not tested. The signs
  point to every machine running the same simulation: the network library has a lock-step message queue
  (`nal\Src\Messaging\LockStepMessageQueue.cpp`), and the host picks a random seed (`rseed` session property,
  0x1CC848) that every machine reads at mission start (0x1C75F0, from 0x1CDB36). If so, each machine runs the AI
  itself from the same seed and inputs, and Grinder's enemies would match without new network code.
- Test: a `[[hook]]` that lets type 6 through at 0x93A4D (`cmp esi, 6`), a game code rebuild, then
  `scripts/run2.ps1` with a host and a join script on Grinder, Colosseum: the enemy 'Mechs must stand in the same
  places on both screens through several waves; then 3 and 4 instances.
- Risks: Grinder's waves, lives and end of game may assume one or two players. If the game is lock-step, anything
  that differs between machines desyncs it; `sdk/runtime/xdk/crt_math.cpp` computes sin, cos, pow and the rest with
  the host's C library, which can differ in the last bit between Windows (MSVC) and Linux (glibc). That applies to
  System Link today too: a Windows and a Linux player have not played together yet.

## Plan

1. Import DLC: Windows setup gets an Import DLC option; Linux and the Steam Deck pick up a `dlc` folder beside the
   game at launch. Accept a `TDATA\4D530017` folder, a `$C` folder or single package folders; keep packages whose
   `ContentMeta.xbx` names title 4D530017 and whose files match their hashes; copy them to
   `hdd\E\TDATA\4d530017\$C\`, re-sign the header for the port's key, skip `$U`. Never bundle content. Test with a
   real package, then System Link with one side missing it.
2. Grinder over System Link: the two-instance test above before promising it. If enemies stay in step, show Grinder
   in System Link's game types (and check its player count, waves and end of game with more players).
