#pragma once
// mechassault-recomp patch: the player's own downloadable content from an original Xbox, checked and brought into the
// port's hard disk (T:\$C, E:\TDATA\<title>\$C), the way gameimport brings in the game. Platform neutral, so the unit
// test runs the same code as the setup and the F1 menu. Never writes to the source.
//
// A package is a folder named by its offering ID (16 hex digits) holding ContentMeta.xbx and its files.
// ContentMeta.xbx (little endian, read by the XAPI the game links, Rev 1 0x18B82 and 0x18C74):
//   0x00 signature, 20 bytes: HMAC-SHA1(key, bytes 0x14 to the header's end), key = HMAC-SHA1(the console's hard disk
//        key, the title ID's 4 bytes). The port's hard disk key is 16 zero bytes, so a package from a console is
//        signed again for it; nothing else changes
//   0x14 "XCSF"   0x18 header size   0x1C content type   0x20 flags (bit 0 set)   0x24 title ID
//   0x28 offering ID, low and high dwords   0x30 category flags
//   0x34 sections, each {offset, length, SHA-1 of the bytes}: 0 the names (UTF-16 ini text, [EN] or [Default] Name=),
//        1 the table of contents, 2 optional
// The table of contents: N, M, the name tree's offset, N 20-byte SHA-1 signatures, M {size, offset} variable ones, and
// the tree: nodes {left, right, ranges, name length (16 bits each), file size, ranges x {start, size}, ranges x a
// 16-bit signature index, the name}; each range's signature is the SHA-1 of those bytes of the file (0x18F67).
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "core/game_import.h"  // Progress, Utf8

namespace dlcimport {

struct Package {
    std::filesystem::path dir;  // where it is
    std::string folder;         // its folder under $C: the offering ID, 16 hex digits
    std::string name;           // UTF-8, from ContentMeta.xbx ("Hell's Kitchen & Stone Cold"), else the folder
    uint32_t files = 0;         // in its folder, ContentMeta.xbx included
    uint64_t bytes = 0;
    bool ok = false;            // every file it lists matches its hash
    std::string problem;        // when not ok, for the player
    int number = 0;             // Package.ini's PackageNumber (the game's pack 1 to 14), 0 when it has none
};

struct Found {
    std::vector<Package> packages;  // this title's, ok or not, one per offering ID
    uint32_t other_titles = 0;      // packages of other games, left out
    uint32_t updates = 0;           // title updates ($U, or no offering ID): left out, Rev 1 needs none
    uint32_t copies = 0;            // a pack's other region copies (same PackageNumber, ok): left out, the game
                                    // lists a pack once and the port shows either region's
    bool truncated = false;         // the search stopped at its limit (a whole drive chosen)
};

// the packages in source: a package's folder, a $C folder, the title's TDATA folder, TDATA or a copy of the Xbox's E
// drive (a few levels down at most), each checked against its ContentMeta.xbx. progress (may be null) counts the bytes
// hashed; total is set first
Found Find(const std::filesystem::path& source, uint32_t title_id, gameimport::Progress* progress = nullptr);

// copies the ok packages into content (the $C folder, made if missing), each through a temporary folder beside its
// place so an interrupted copy leaves what was there, and signs each for the port; a package already there is
// replaced. False with the reason at the first one that could not be written
bool Import(const std::vector<Package>& packages, const std::filesystem::path& content, uint32_t title_id,
            gameimport::Progress& progress, std::string& error);

// what content holds, by name (ok: its header is signed for the port; the files are not hashed again)
std::vector<Package> Installed(const std::filesystem::path& content, uint32_t title_id);

// the header signature for a hard disk key: false when meta is no ContentMeta.xbx
bool Signature(const std::vector<uint8_t>& meta, uint32_t title_id, const uint8_t hd_key[16], uint8_t out[20]);
// signs meta for a hard disk key (the port's is 16 zero bytes)
bool Sign(std::vector<uint8_t>& meta, uint32_t title_id, const uint8_t hd_key[16]);

// a short line for the player: "3 packs: Hell's Kitchen & Stone Cold, Raven & Corvus, Objective Pack"
std::string Summary(const std::vector<Package>& packages);

}  // namespace dlcimport
