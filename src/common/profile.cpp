// mechassault-recomp: what the setup screen accepts as the player's copy (GameInfo::profile), shared with the
// profile check (tests/profile_check.cpp): MechAssault (USA) (Rev 1), the main release, and the original 2002 release
// (single player and Local split screen only, issue #11), each run by its own program in the package
#include <string>
#include <vector>

#include "core/game_import.h"

namespace mechassault {

namespace {
// the original 2002 release (MechAssault (USA, Europe), certificate version 1): xbe and code fingerprint
constexpr char k2002Sha1[] = "682ddd1ecda1e5110f9339dab0c31d296d51777b";
constexpr char k2002Code[] = "919910b4f6fe5ba6b169754088dc61b89e77e2c9";
}  // namespace

// the program in the package that runs a release (GameInfo::release_exe): the 2002 release has its own, built from
// config/2002 (CMake MECHASSAULT_RELEASE=2002, put there by release.bat); everything else is the main program's
const wchar_t* ReleaseProgram(const std::vector<uint8_t>& xbe) {
    return gameimport::XbeCodeSha1(xbe) == k2002Code ? L"resources\\runtime\\2002\\MechAssault.exe" : L"MechAssault.exe";
}

// the installer's note on a copy that plays but not in full (GameInfo::release_note, j 2026-12-20); the Linux
// version has no program for the 2002 release, so there the copy is turned down with this note
const wchar_t* ReleaseNote(const std::string& code) {
#ifdef _WIN32
    return code == k2002Code ? L"Original release detected: a Rev 1 copy of the game is required for multiplayer." : nullptr;
#else
    return code == k2002Code ? L"Original release detected: the Linux version needs a Rev 1 copy of the game." : nullptr;
#endif
}

const gameimport::Profile& Profile() {
    static const gameimport::Profile profile = [] {
        gameimport::Profile p;
        p.name = "MechAssault";
        p.title_id = 0x4D530017;  // "MS" 023
        // Rev 1 (2003, the Xbox Live update build), the main release (config/game.toml), and the original 2002 release
        // (config/2002/game.toml), which the package's second program runs (ReleaseProgram); the Linux package has no
        // such program (its executable is Rev 1's), so there the 2002 release is not taken (ReleaseNote says why)
        // the same releases with a patched header (region-free or HDD-ready packs, re-signed or debug-keyed copies):
        // the code fingerprints of the xbes (gameimport::XbeCodeSha1)
#ifdef _WIN32
        p.xbe_sha1 = {"372a01bbe34b0a12c209126b0978784d724d05da", k2002Sha1};
        p.xbe_code_sha1 = {"014624358ee6a930246748eebdcc6e174d769e93", k2002Code};
#else
        p.xbe_sha1 = {"372a01bbe34b0a12c209126b0978784d724d05da"};
        p.xbe_code_sha1 = {"014624358ee6a930246748eebdcc6e174d769e93"};
        (void)k2002Sha1;
#endif
        p.required = {"default.xbe", "Common.mgf", "text.mgf", "movies.mgf", "Audio/Music.d1Bank",
                      "Audio/SFX.d1Bank", "Audio/SFX_English.d1Bank", "media/ArialUni.Ttf", "media/dlcustom.xpr",
                      "Movie/NTSC/MAIntro.bik"};
        for (const char* m : {"01", "02", "03", "04", "05", "06a", "06b", "07a", "07b", "09", "10", "12", "13", "15a",
                              "15b", "17", "18", "19", "20a", "20B"})
            p.required.push_back(std::string("Mission") + m + ".mgf");
        p.required_dirs = {"Audio", "media", "Movie/NTSC", "Movie/PAL"};
        // never needed here: the Xbox Demos disc launcher (its own xbe; the runtime only starts recompiled images),
        // and the Xbox Live dashboard update and downloader images; about 440 MB less to copy
        p.skip = {"XDemos/", "dashupdate.xbe", "update.xbe", "downloader.xbe"};
        return p;
    }();
    return profile;
}

}  // namespace mechassault
