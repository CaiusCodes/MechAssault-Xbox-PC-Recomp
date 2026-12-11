# Downloadable content and Grinder over System Link (research, issue #8)

Research for [issue #8](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/issues/8): the Xbox Live content,
and Grinder with more than two players. Rev 1 (`default.xbe` 2003-08-08) addresses throughout. Read from the game's
code (`scripts/rev1/xdis2.py`). The importer (below) was tested with made-up packages (`tests/make_dlc.py`) and,
on 2026-12-11, with a player's own copy of all 13 packs (a community installer's folder); no content is in the
repository.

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

- `XFindFirstContent("T:\")` 0x23D350 / `XFindNextContent` 0x23D49D list the `$C` folders whose header region flags
  (`ContentMeta.xbx` +0x30) share a bit with the console's game region (0x23D2D6; the game passes its region at
  0xCB0C4). They check no signatures. The scan runs on entering multiplayer (0xCB040 -> 0x21EB10), so a package
  added while the game runs shows from the next time the player opens Multiplayer.
- The package manager (`mgCore\Packages`, singleton 0x21E9B0, scan 0x21EB10) opens each one with
  `XLoadContentSignatures` 0x18DAE, which checks the `ContentMeta.xbx` header: key = HMAC-SHA1(XboxHDKey, title ID)
  (0x18A8B), signature = HMAC-SHA1(key, header from 0x14) (0x18AAA), stored in the header's first 20 bytes. The
  XboxHDKey is the console's own, so a package downloaded on one Xbox fails on another until re-signed.
- The files the game reads are checked against their signatures in `ContentMeta.xbx` as it reads them (0x21E510),
  not the whole package up front, and `Package.ini` is read:
  `[PackageInfo]` VersionNumber, PackageNumber, and a `common` file list (0x21F0D0).
- A package that passes sets bit PackageNumber-1 of a 64-bit installed mask (0x21EE80, read by 0x21E1B0). One that
  fails goes on the list behind "The downloaded content listed below appears to be damaged".
- Uses of the mask: multiplayer missions (`[Mission]` PackageNumber, IniFilePackageNumber, WorldFile, GameType,
  MapName...; 0xD67C0, checked by 0xCEA10), 'Mechs (`DownloadableMechs\MechSet%02d.ini`, `[Mechs]` PackageNumber,
  TemplateUID, NameUID; 0x11D000), `DLCText.mgText`, and game types (0x1099E0): Giant Killers, Scout Match,
  Skirmish, their team versions and Soccer need a package numbered 9 or more; Assault (probably "Take It") and
  CheckIt 14 or more; Capture the Flag and the disc's modes need none (CTF's maps are all downloaded ones).

`ContentMeta.xbx`, little endian (read from Rev 1's XAPI; some community notes say big endian, which is wrong here):

| Offset | Field |
|---|---|
| 0x00 | signature, 20 bytes: HMAC-SHA1(HMAC-SHA1(XboxHDKey, title ID as 4 LE bytes), file[0x14 .. header size]) |
| 0x14 | `XCSF` |
| 0x18 / 0x1C / 0x20 | header size (0x88), content type, flags (bit 0: download finished) |
| 0x24 / 0x28 / 0x2C / 0x30 | title ID, offering ID low and high, region flags |
| 0x34 / 0x50 / 0x6C | sections, each {offset, length, SHA-1}: names (UTF-16 ini, `[EN]` or `[Default]` `Name=`), table of contents, unused |

Table of contents: u32 N, u32 M, u32 tree offset, N 20-byte signatures, M {size, offset}, then a binary tree of file
names from the tree offset: {u16 left, u16 right, u16 ranges, u16 name length, u32 file size, ranges x {u32 start,
u32 size}, ranges x u16 signature index, name}; 0 is no child. Signature index i < M points into the table, i >= M at
data + 0xC + i x 20. Each is a plain SHA-1 of that range of the file.

Rev 1 is the Xbox Live update build, so every downloadable game type is already in its code and no title update
(`$U`) is needed. The 2002 disc got this code only through that update.

## Where the port stands

- The file system already reaches it: `T:\$C\...` is `hdd\E\TDATA\4d530017\$C\...` (`sdk/runtime/kernel/files.cpp`).
- The port's XboxHDKey (kernel export 323, `sdk/runtime/kernel/xboxkrnl.cpp`) is 16 zero bytes. A package copied
  from a console fails the header check and is ignored. Re-signing it for the zero key makes it valid: only the
  header's signature changes; the files and their hashes stay as they were.
- The port reports game region 1 (North America) in English and 4 (Europe) in French or German
  (`GameRegion()` in `xboxkrnl.cpp`), so a North American package would vanish in French and a European one in
  English. The importer adds both bits to the region flags before signing.
- Signature checks run in the recompiled XAPI with the port's `XcHMAC`, as the save game signatures already do.
- The in-game "Download Content" entry starts `D:\Downloader.xbe` over Xbox Live, which the port hides.

## Import (built)

Two ways in, both on a background thread so the window keeps drawing:

- Setup (Windows): a "Downloadable content" row under the save location, with an Import... button and the packs
  already imported. Play waits until an import finishes. If the save location changes afterwards, the imported packs
  are copied to the new one.
- F1 menu, Game page: a "Downloadable content" row with an Import... button, progress, the result, and the packs
  imported. On Windows it opens a folder picker; on Linux and the Steam Deck it reads a `dlc` folder beside the game
  (created, with a message, if empty), since there is no picker over the game there.

The importer (`sdk/runtime/core/dlc_import.cpp`, platform-neutral; `sdk/runtime/app/dlc.cpp` runs it):

1. Finds packages under the chosen folder: a `TDATA\4D530017` folder, a `$C` folder, a single package folder, or
   anything up to 5 levels above them. A folder with `ContentMeta.xbx` is a package. Packages for other titles and
   title updates (`$U`, or a header with no offering ID or a folder with a `default.xbe`, as a community installer's
   `content\u` is) are counted and left out. Of a pack's region copies (the same `Package.ini` PackageNumber, other
   offering IDs: the North American one and the European one) the first good one by offering ID is kept.
2. Checks each fully: the table of contents' hash, then every file's size and range hashes. Not the header signature,
   which is the old console's. A damaged package is left out and named with its first problem.
3. Copies the good ones to `hdd\E\TDATA\4d530017\$C\<offering ID>` (`hdd2...` for a second instance) through a
   temporary folder, adds both region bits, re-signs the header for the port's key, and swaps it in (an older copy
   of the same pack is replaced). The chosen folder is never changed.

Tested (Windows, made-up packages from `tests/make_dlc.py`, one good, one damaged, one signed with a fake console
key; `XBE_DLC_SOURCE` stands in for the picker):

- `tests/dlc_import_test.cpp` (in `tests/run.sh`): finding, damage, other titles, `$U`, signature and region after
  import, source untouched, no temporary folders left, re-import in place and replacing an older copy.
- In game with `XBE_OPENLOG=1`: F1 import kept the good pack and left out the damaged one. On entering Multiplayer the
  game opened the unimported console-signed pack's `ContentMeta.xbx` and stopped there, and opened the imported
  pack's `ContentMeta.xbx` and then its `Package.ini`, so it accepted it.
- Setup: the Import button imported the good pack and named the damaged one.
- The folder picker over the running game, windowed, borderless and fullscreen at a changed resolution: it opens
  in front, owned by the game (which waits, disabled), and cancelling hands the game back. In fullscreen the game
  used to minimize as the picker took the focus (a changed display mode steps aside for the desktop), which hid
  the picker with it and crashed the menu (a row with no table, `app::Row`); now it stays up while the picker is
  open, and a row skips itself when the menu has no room.

Real packages (Windows, 2026-12-11, a player's folder from a community installer: `content\c` with all 13 packs
in both regions, `content\u` a title update; read only, imported into a test folder):

- The import found 26 packs, every file matching its hash. It first took the title update in as a pack (offering ID
  0) and both region copies of each; now it leaves out the update and the second copies: 13 packs, 221 MB.
- On entering Multiplayer the game called every pack damaged. Rev 1's check (0x21EB10) lists a pack's files with
  `FindFirstFile("<pack>\*.*")` and needs their count to match the table of contents; the XAPI passes `*.*` to
  `NtQueryDirectoryFile` as an empty pattern, which an Xbox reads as every file and the port read as none. The port
  now does what the Xbox does (`sdk/runtime/kernel/files.cpp`), and the game opens and checks every file of every
  pack. (The made-up packs above were never checked this far: the earlier test stopped at `Package.ini`.)
- New Game (System Link): game types Capture the Flag, Scout Match, Team Scout Match, Skirmish, Team Skirmish,
  Giant Killers and Take It!; maps Hell's Kitchen, Stone Cold, Demolition Town and Rock Solid (Destruction), Desert
  Storm, Midtown Mayhem and Jotenheim (Capture the Flag), City under Siege, Magma Fields and Secret Outpost (Take
  It!). The lobby lists Corvus, Hellbringer and Loki among the 'Mechs (Raven not seen: the list was not scrolled
  past Prometheus). With both region copies installed the lists were the same, each map once.
- Two copies over System Link played Hell's Kitchen, one in a Loki and one in a Hellbringer.
- Not offered: Check It!. Pack 14 holds three CheckIt missions beside the three Assault (Take It!) ones, and the
  game type's own check (0x1099E0: types 13 and 15 both need a pack numbered 14 or more) passes, so something else
  in the New Game list leaves it out. Not found yet.

Not yet tested: a whole match to its end on a downloaded map, and the Linux build.

## System Link with mismatched content

- Each player has an installed-packages property (`user1`); the host's session `user1` is the packages its game
  needs (0xF11C0 -> 0xCFC00, published at 0x946A2 through 0x1CC620): the mission's pack, the game type's
  (`IniFilePackageNumber`) and the pack of every 'Mech in the host's lists (0xCF610 on each).
- The games list flags or leaves out a game that needs packages this player lacks (0x92DC8, 0xA5607). Joining one
  shows a box naming the packages (0x92920). In the lobby, a player without the host's packages is turned away too
  (0xA3BC5, 0xA228B).
- The lobby's map and 'Mech choices are cut down to the packages everyone has (0xA5E7E, 0xD5430).

Measured (2026-12-11, two copies over System Link, one with all 13 packs and one with none):

- Host with the packs, on Hell's Kitchen: the other player is turned away; the box asks for packs 01, 02, 04, 07 and
  08 (the map and the four 'Mechs). Continue goes back to the games list. No crash.
- Host with the packs, on Colosseum (a disc map): still turned away, asked for 02, 04, 07 and 08. The host offers the
  downloaded 'Mechs, so its game needs them, whatever the map.
- Host without packs, on Colosseum: the player with them joins, is offered the disc 'Mechs only, and the match plays.

So a group where someone has no packs plays when that player hosts, or when the host turns its packs off (below).
The port's own rule (same port version to see a game) is separate and unchanged.

## Mixed groups: the box's advice, turning packs off, removing them (j 2026-12-11)

- The missing-content box says what to do: host the game yourself, or ask the host to turn off downloaded content in
  the F1 menu, then the packs needed. Rev 1 builds the box from string 0x20000 (0x84DB6 reads it from a table of
  three at 0x3709E4: English, German, French), a line break and the numbers; before the game starts, the port points
  that table at its own text (`src/common/game_info.cpp`, `GameRelease::missing_content`), so the game code is not
  rebuilt. The game's font has no no-break space (U+00A0 draws as a box), so the text avoids needing one. Tested in
  English and German: it fits the box.
- F1 > Game > Use downloaded content (`use_downloaded_content` in settings.toml, on by default). Off, opening the
  title's `T:\$C` folder fails (`ContentHidden`, `sdk/runtime/kernel/files.cpp`), so the next time the game looks
  (entering Multiplayer) it finds no packs. Only the folder: files in it still open, so a pack listed before the
  switch went off works until then. Tested: a host with all 13 packs and the switch off offered the disc 'Mechs only,
  the player without packs joined, and the match on Colosseum played.
- F1 > Game > Remove downloaded content: Remove..., then Press again to remove (the question goes after 6 seconds or
  with the menu). The `$C` folder is renamed aside, then deleted, so a pack in use is never half removed: during a
  match on Hell's Kitchen the game holds the map's `.mgf` open, Windows refuses the rename, and the menu says to leave
  the match first (tested; the match went on). From the main menu all 13 packs went (tested). The folder they were
  imported from is never touched. Not tested: removing while in Multiplayer's menus and then choosing a removed map
  before leaving Multiplayer (the game listed it already; its files are gone).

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

1. Import DLC: built and tested with real packages, mixed groups included (above). Left: why Check It! is not
   offered, a match to its end on a downloaded map, Linux. Maybe a setup row on Linux too. Never bundle content.
2. Grinder over System Link: the two-instance test above before promising it. If enemies stay in step, show Grinder
   in System Link's game types (and check its player count, waves and end of game with more players).
