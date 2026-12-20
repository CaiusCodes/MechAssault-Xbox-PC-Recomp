// Any 'Mech in the campaign (issue #9; setup extra / F1 > Cheats): the campaign's own Select 'Mech screen, shown before
// a mission whose campaign.ini node says levelsetup = true, offers every 'Mech the multiplayer arenas offer, after the
// mission's own. Rev 1 only: it uses the Xbox Live update's way of playing a level whose archive lacks the 'Mechs.
//
// How the game does it (Rev 1 addresses; 2002: not looked for). The level setup (a singleton, its pointer at 0x3B3B00,
// 0x140 bytes) keeps the level's .wdf name at +0, its archive at +0xC, each player's chosen 'Mech (a template id) at
// +0xB4 (4 of them) and the 'Mechs on offer at +0x134 (a std::vector of template ids: first, last, end). The level's
// settings load (0xD9620, thiscall on the setup's +0x130, the .wdf name its argument) reads the level's world settings,
// whose 21 'Mech slots (the arenas fill all of them, a mission one to ten: Mission 1 only the Cougar, Mission 2 the
// Puma and the Cougar) give a vector at the world's +0x98, and copies it to the setup's +0x134. Select 'Mech's barrel
// (0xBD0B0) lists the vector's 'Mechs, found by template id in the game's templates (all 21 are in
// Templates\GlobalEntities.wdf, in Common.mgf), and stores the one picked in +0xB4.
//
// A level's models are in its own archive (Mission01.mgf has only the Cougar's and the Elementals' of the 'Mechs), which
// the level load (0x12E30) has copied to the Z: cache and mounted. For a downloaded map the update added a flag
// (setup +0x90, from the mission table) that makes the same function also mount d:\GRI_Colosseum.mgf, the Grinder
// Colosseum's archive, which holds every 'Mech's models, animations and effects, so the map's own archive needs none.
//
// A 'Mech's model is chosen by its skin (the 'Mech's +0x9B0, a string): its folder's skins.ini names, for each skin, the
// node file and model folder (kitfox_low_MP01.node and Model_Low_MP01 for "MP01"), and a skin it does not list loads
// the default node (kitfox.node and Model). The level load (0x14B70) makes each player's 'Mech from the one picked and
// gives it the skin of the 'Mech the level placed (Mission 1's Cougar: none, so the default, the campaign's own model).
// GRI_Colosseum.mgf holds only the multiplayer skins (MP01 to MP12, the player colours, which the arenas give by
// player: 0x100AB0), so a 'Mech from outside the mission with the default skin had no model: its init failed and its
// first update read through a null pointer (0xF1950).
//
// Three [[hook]]s (config/mechassault.toml):
// - after the settings load (0xD97CF, where its success and failure paths meet; edi the setup or 0, the .wdf name at
//   [esp+0x138]): for a campaign level (\Missions\...), the 'Mechs the arenas offer that the mission does not are added
//   to the setup's vector with the game's own push_back (0x13830), so Select 'Mech shows them after the mission's own
//   and the mission's first stays the first;
// - in the level load, where it checks the flag a second time (0x12EB6; esi the setup): when the 'Mech picked is not
//   one of the mission's own, the hook's true jumps to the mount of GRI_Colosseum.mgf (0x12EC0), as for a downloaded
//   map. The mission's archive was mounted first, so its own files are found first;
// - in the level load, after the player's 'Mech took the placed 'Mech's skin (0x14C5E; esi the 'Mech, edi the player):
//   a 'Mech from outside the mission gets the multiplayer skin MP01 (the game's own 0x100AB0), which the archive has.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
bool g_any_mech = false;  // settings.toml any_mech
}

namespace {

// the template ids (GlobalEntities.wdf) of the 'Mechs the arenas offer, in the templates file's order, light to assault
struct Mech {
    uint32_t id;
    const char* name;
};
constexpr Mech kMechs[] = {
    {0x7E33, "Elemental"}, {0x6A85, "Uller"},      {0x6D04, "Kit Fox"},     {0x6A89, "Owens"},    {0x6D18, "Hackman"},
    {0x6A81, "Cougar"},    {0x6CE0, "Puma"},       {0x6A7D, "Uziel"},       {0x6CCC, "Belial"},   {0x6A79, "Vulture"},
    {0x6CB4, "Mad Dog"},   {0x6A93, "Catapult"},   {0x6C9A, "Bowman"},      {0x6A8B, "Thor"},     {0x6C8A, "Summoner"},
    {0x6A8F, "Mad Cat"},   {0x6C6E, "Timber Wolf"}, {0x6A95, "Atlas"},      {0x6C43, "Prometheus"}, {0x6E2E, "Ragnarok"},
    {0x7B92, "Ymir"},
};

const char* Name(uint32_t id) {
    for (const Mech& m : kMechs)
        if (m.id == id) return m.name;
    return "?";
}

constexpr uint32_t kSetupPtr = 0x3B3B00;  // the level setup singleton's pointer (Rev 1)
constexpr uint32_t kPushBack = 0x13830;   // std::vector<uint32_t>::push_back(const uint32_t&), thiscall (Rev 1)
constexpr uint32_t kMultiplayerSkin = 0x100AB0;  // 'Mech: skin = "MP%02d" of (player + 1), thiscall (Rev 1)
constexpr uint32_t kRev1Text = 0x247130;  // Rev 1's .text size (common/release.cpp)

bool Rev1() { return mechassault::Current().text_size == kRev1Text; }

// a guest C string, at most n bytes, or "" when it is not in committed memory
std::string Text(uint32_t va, size_t n = 260) {
    std::string s;
    if (!va || !mem::IsCommitted(va)) return s;
    for (size_t i = 0; i < n && mem::IsCommitted(va + uint32_t(i)); i++) {
        const char c = static_cast<char>(kernel::G<uint8_t>(va + uint32_t(i)));
        if (!c) break;
        s += c;
    }
    return s;
}

// a campaign level's .wdf: \Missions\<file> (the campaign's and the level loader's), not \Multiplay\...
bool CampaignLevel(const std::string& wdf) {
    std::string s = wdf;
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s.rfind("\\missions\\", 0) == 0 || s.rfind("missions\\", 0) == 0;
}

std::vector<uint32_t> Ids(uint32_t vec) {
    std::vector<uint32_t> ids;
    const uint32_t first = kernel::R32(vec), last = kernel::R32(vec + 4);
    if (!first || last < first || last - first > 64 * 4 || !mem::IsCommitted(first)) return ids;
    for (uint32_t p = first; p < last; p += 4) ids.push_back(kernel::R32(p));
    return ids;
}

std::string List(const std::vector<uint32_t>& ids) {
    std::string s;
    for (uint32_t id : ids) s += std::string(s.empty() ? "" : ", ") + Name(id);
    return s;
}

// the level whose settings were last loaded, and the 'Mechs it offers itself
std::string g_level;
std::vector<uint32_t> g_own;

}  // namespace

// the level's settings are loaded (or failed to): edi the setup, or 0 on failure
void MechAssaultCampaignMechs(X86Context& ctx, uint8_t*) {
    g_level.clear();
    g_own.clear();
    if (!Rev1()) return;
    const uint32_t setup = ctx.edi;
    if (!setup || setup != kernel::R32(kSetupPtr) || !mem::IsCommitted(setup + 0x13C)) return;
    const std::string wdf = Text(kernel::R32(ctx.esp + 0x138));
    if (!CampaignLevel(wdf)) return;
    g_level = wdf;
    g_own = Ids(setup + 0x134);
    if (!mechassault::g_any_mech || g_own.empty()) return;
    static uint32_t value = 0;  // push_back's argument, in guest memory
    if (!value) value = mem::AllocSystem(16);
    if (!value) return;
    std::vector<uint32_t> added;
    const uint32_t ecx = ctx.ecx;
    for (const Mech& m : kMechs) {
        if (std::find(g_own.begin(), g_own.end(), m.id) != g_own.end()) continue;
        kernel::W32(value, m.id);
        ctx.ecx = setup + 0x134;
        kernel::CallGuest(ctx, kPushBack, {value});
        added.push_back(m.id);
    }
    ctx.ecx = ecx;
    LOGR("mechassault: any 'Mech: %s offers %s; added %zu more", wdf.c_str(), List(g_own).c_str(), added.size());
}

// the level load, about to mount GRI_Colosseum.mgf for a downloaded map (esi the setup): true mounts it now
bool MechAssaultMechArchive(X86Context& ctx, uint8_t*) {
    if (!Rev1() || !mechassault::g_any_mech) return false;
    const uint32_t setup = ctx.esi;
    if (!setup || setup != kernel::R32(kSetupPtr) || !mem::IsCommitted(setup + 0x13C)) return false;
    if (kernel::G<uint8_t>(setup + 0x90)) return false;  // the game mounts it itself
    const std::string wdf = Text(kernel::R32(setup));
    if (!CampaignLevel(wdf)) return false;
    const uint32_t picked = kernel::R32(setup + 0xB4);
    if (!picked) return false;
    if (wdf != g_level) {
        // this level's settings were not seen in this process, so the 'Mechs it offers are unknown: the archive is
        // mounted, so that a 'Mech from outside it is not left without its models
        LOGW("mechassault: any 'Mech: %s's settings not seen, mounting GRI_Colosseum.mgf for the %s", wdf.c_str(),
             Name(picked));
        return true;
    }
    if (std::find(g_own.begin(), g_own.end(), picked) != g_own.end()) return false;
    LOGR("mechassault: any 'Mech: the %s is not one of %s's own: mounting GRI_Colosseum.mgf for its models",
         Name(picked), wdf.c_str());
    return true;
}

// the level load has made the player's 'Mech from the one picked and given it the skin of the 'Mech the level placed
// (esi the 'Mech, edi the player): a 'Mech from outside the mission gets the first multiplayer skin instead
void MechAssaultMechSkin(X86Context& ctx, uint8_t*) {
    if (!Rev1() || !mechassault::g_any_mech) return;
    const uint32_t setup = kernel::R32(kSetupPtr);
    if (!setup || !mem::IsCommitted(setup + 0x13C)) return;
    if (kernel::G<uint8_t>(setup + 0x91)) return;  // multiplayer: the game gives each player a multiplayer skin itself
    const std::string wdf = Text(kernel::R32(setup));
    if (!CampaignLevel(wdf)) return;
    const uint32_t player = ctx.edi, mech = ctx.esi;
    if (player >= 4 || !mech || !mem::IsCommitted(mech + 0x9B4)) return;
    const uint32_t picked = kernel::R32(setup + 0xB4 + player * 4);
    if (!picked) return;
    if (wdf == g_level && std::find(g_own.begin(), g_own.end(), picked) != g_own.end()) return;
    const std::string skin = Text(kernel::R32(mech + 0x9B0), 32);
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = mech;
    kernel::CallGuest(ctx, kMultiplayerSkin, {0});
    ctx.ecx = ecx;
    LOGR("mechassault: any 'Mech: the %s wears %s, not the mission's skin \"%s\"", Name(picked),
         Text(kernel::R32(mech + 0x9B0), 32).c_str(), skin.c_str());
}

// Select 'Mech's profile movie (Rev 1). The movie panel is a sprite tied to the barrel (0xACF80): it takes the picked
// 'Mech's profile number (the barrel item's +0x10, the 'Mech's +0x4C0; the same number picks MechStat%.2d.ggf, the Y
// stats page) and 0xACE80 swaps its sprite file's last two digits for it: mech_profile16.mgv becomes
// mech_profileNN.mgv, which the sprite load (0x224710) at 0xACF47 reads from movies.mgf (the path at 0x3AEF88). An
// .mgv is a small ini: [movie], type = movie (a .bik) or sprite, and file = "x.tif" lines. movies.mgf has 15 of them;
// the Hackman (01), Owens (02), Kit Fox (03), Mad Dog (07), Bowman (11) and Ymir (20) have none, on the disc or in any
// download, so the load finds nothing and the panel stays black (in a multiplayer game's Select 'Mech too).
//
// For those the panel shows the 'Mech's picture from its stats page (Common.mgf \Sprites\MechStat\mech images\): the
// game's own placeholder, the 'Mech's name on grey (the Mad Dog's is a picture). The game only reads .mgv files from
// its archives, and there is none for that picture, so the load is pointed at mech_profile16.mgv, which is there, and
// once the ini reader (0x21BEF0) has read that file into its buffer (0x21BFA5; esi the reader, +4 the buffer, +8 its
// size) the text is swapped for a one-frame sprite of the picture.
namespace {
std::string g_still;  // the sprite ini the next ini read gets, or "" (the menu thread's)
// the card the picture that sprite loads gets (mech_cards.cpp), while its load runs
struct Card {
    const char* name = nullptr;  // nullptr: none
    bool picture = false;        // the stats page has a real picture: kept beside the name
};
Card g_card;
}  // namespace

namespace mechassault {
bool DrawMechCard(const char* name, bool picture, bool stage, uint16_t* px, int w, int h, int pitch);  // mech_cards.cpp
bool PreviewOn();  // mech_preview.cpp: the 3D 'Mech is drawn over the picture
}

void MechAssaultProfileMovie(X86Context&, uint8_t*) {
    g_still.clear();
    g_card = {};
    if (!Rev1()) return;
    constexpr uint32_t kPath = 0x3AEF88;  // the path buffer 0xACE80 made (MAX_PATH)
    const std::string path = Text(kPath);
    static const std::string kStem = "mech_profile";
    std::string low = path;
    for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    const size_t at = low.rfind(kStem);
    if (at == std::string::npos || low.size() != at + kStem.size() + 6 || low.compare(low.size() - 4, 4, ".mgv")) return;
    const char d0 = low[at + kStem.size()], d1 = low[at + kStem.size() + 1];
    if (!std::isdigit(static_cast<unsigned char>(d0)) || !std::isdigit(static_cast<unsigned char>(d1))) return;
    const int n = (d0 - '0') * 10 + (d1 - '0');
    constexpr int kOnDisc[] = {4, 5, 6, 8, 9, 10, 12, 13, 14, 15, 16, 17, 18, 19, 21};  // movies.mgf's mech_profileNN
    if (std::find(std::begin(kOnDisc), std::end(kOnDisc), n) != std::end(kOnDisc)) return;
    const char* still = "MechStat_ Unknown";
    Card card{"UNKNOWN", false};
    switch (n) {
        case 1: still = "MechStat_Hackman"; card = {"HACKMAN", false}; break;
        case 2: still = "MechStat_Owens"; card = {"OWENS", false}; break;
        case 3: still = "MechStat_Kitfox"; card = {"KIT FOX", false}; break;
        case 7: still = "MechStat_Maddog"; card = {"MAD DOG", true}; break;
        case 11: still = "MechStat_Bowman"; card = {"BOWMAN", false}; break;
        case 20: still = "MechStat_Ymir"; card = {"YMIR", false}; break;
    }
    g_card = card;
    const std::string stand_in = path.substr(0, at) + "mech_profile16.mgv";  // the Cougar's, on every disc
    for (size_t i = 0; i <= stand_in.size(); i++)
        kernel::G<uint8_t>(kPath + uint32_t(i)) = uint8_t(i < stand_in.size() ? stand_in[i] : 0);
    // a one-frame sprite, as the menus' own .mgv sprites are written; size is the picture's (the panel stretches it)
    g_still = std::string("[movie]\r\ntype = sprite\r\nPlay = true\r\nLoop = true\r\nFrameRate = 10\r\n"
                          "size = 154,222\r\nfile = \"\\Sprites\\MechStat\\mech images\\") +
              still + ".tif\"\r\n";
    LOGR("mechassault: Select 'Mech: no %s on the disc, showing %s.tif", path.c_str(), still);
}

// the ini reader has read a file into its buffer (esi the reader): the stand-in .mgv's text becomes the sprite's
void MechAssaultProfileStill(X86Context& ctx, uint8_t*) {
    if (g_still.empty()) return;
    const std::string text = std::move(g_still);
    g_still.clear();
    const uint32_t buf = kernel::R32(ctx.esi + 4), size = kernel::R32(ctx.esi + 8);
    if (!buf || size < text.size() || size > 4096 || !mem::IsCommitted(buf) || !mem::IsCommitted(buf + size - 1)) return;
    for (size_t i = 0; i < text.size(); i++) kernel::G<uint8_t>(buf + uint32_t(i)) = uint8_t(text[i]);
    kernel::W32(ctx.esi + 8, uint32_t(text.size()));
}

// the picture reader (0x21A1E0) has read a .tif's pixels straight into its new texture (esi the texture: +0x10 width,
// +0x14 height, +0x18 bytes per row, +0x2C the pixels; RGB565 for these pictures): during the stand-in's load, the
// stats page's picture becomes the card
void MechAssaultProfileBits(X86Context& ctx, uint8_t*) {
    if (!g_card.name) return;
    const Card card = g_card;
    g_card = {};
    const uint32_t tex = ctx.esi;
    if (!tex || !mem::IsCommitted(tex + 0x30)) return;
    const uint32_t w = kernel::R32(tex + 0x10), h = kernel::R32(tex + 0x14), pitch = kernel::R32(tex + 0x18);
    const uint32_t px = kernel::R32(tex + 0x2C);
    if (!(ctx.eax & 0xFF) || w != 154 || h != 222 || pitch < w * 2 || pitch > 4096 || !px || !mem::IsCommitted(px) ||
        !mem::IsCommitted(px + pitch * h - 1))
        return;
    std::vector<uint16_t> host(size_t(pitch / 2) * h);
    for (size_t i = 0; i < host.size(); i++) host[i] = kernel::G<uint16_t>(px + uint32_t(i * 2));
    if (!mechassault::DrawMechCard(card.name, card.picture, mechassault::PreviewOn(), host.data(), int(w), int(h),
                                    int(pitch / 2)))
        return;
    for (size_t i = 0; i < host.size(); i++) kernel::G<uint16_t>(px + uint32_t(i * 2)) = host[i];
}

// the sprite load is over: a sprite ini or card not taken (the read failed) is dropped
void MechAssaultProfileDone(X86Context&, uint8_t*) {
    g_still.clear();
    g_card = {};
}
