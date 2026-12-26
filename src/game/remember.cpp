// What the player last chose in multiplayer, kept between games and launches (F1 > Game; settings\remembered.toml,
// beside settings.toml): each profile's 'Mech and skin, and the host's New Game choices.
//
// Both work on the game's own menus and through its own functions, so what the game does not allow (a locked 'Mech, a
// map whose downloaded content is gone, a 'Mech the host's rules refuse) is never set: the game's own choice stays.
//
// 'Mech and skin: Staging (MAMenuNetLanLobby, vtable 0x315298) is the one screen that picks them, for Local games
// (split screen, Grinder) and LAN alike. Once a pad's player has a 'Mech there, theirs from last time is asked for with
// the calls the game's pad handler 0xA5E20 makes; from then on what they change is kept. The campaign has a screen of
// its own (Select 'Mech), which this never touches. In a team game the skin is the team, so only the 'Mech counts.
//
// Hosting: New Game (MAMenuNetNewGame, vtable 0x313A18) keeps each choice in a barrel, a widget with a vector of
// choices at +0x98 (0x18 bytes each, the value at +0xC) and the chosen one's index at +0x150:
//   +0x12C game type   +0x128 map (the value: the map's entry, its .wdf name first)   +0x130 score   +0x134 time
//   +0x13C open places +0x138 private places (System Link and Live only)
// Its open (0x93EC0) puts all of them back to the first or the default, and picking a game type refills the maps and
// both limits (0x93BD0). So the last hosted type goes in when the screen opens, and a type's own map and limits
// whenever that type comes up. They are kept once the game they made reaches Staging with this PC as its host: a look
// through the choices, or joining someone else's game, keeps nothing.
//
// The original 2002 release has the same screens for its Local games (split screen; no System Link here, issue #11),
// with the session's fields 4 bytes earlier and no rights to 'Mechs: there a 'Mech is allowed when the game's own step
// from one to the next (0xC8560) comes to it.
#include <toml++/toml.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>

#include "app/app.h"
#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault {
bool g_remember_mech = true;     // settings.toml remember_mech
bool g_remember_hosting = true;  // settings.toml remember_hosting
void ViewMenuUp(uint32_t menu);  // first_person.cpp: a menu is up (every menu's update comes by here)
}  // namespace mechassault

namespace mechassault::plus {
// src/game/grinder_plus_menu.cpp: Grinder+ is New Game's second entry of the Grinder type
bool MenuIsPlus(uint32_t self);  // it is the type chosen there now
bool MenuOptionsUp();  // New Game's rows are its wave options
void MenuPick(X86Context& ctx, uint32_t self);
}  // namespace mechassault::plus

namespace {

using kernel::R32;
using Clock = std::chrono::steady_clock;

using mechassault::ByRelease;
using mechassault::Rev1;
#define kSession ByRelease(0x1CB280, 0x1B0600)      // cdecl () -> the network session
#define kKind ByRelease(0x35C, 0x358)               // session: 2 a Local game
#define kState ByRelease(0x358, 0x354)              // session: 4 in Staging, 5 as its game launches
#define kGameType ByRelease(0x354, 0x350)           // session: the game type
#define kSessionPad ByRelease(0x368, 0x364)         // session: player 1's pad
#define kSessionHost ByRelease(0x1C3F50, 0x1A9E20)  // thiscall (session) -> this PC hosts
constexpr uint32_t kTeams = 0x109DD0;       // cdecl (game type) -> played in teams (Rev 1)
constexpr uint32_t kTeamSkins = 0xFE400;    // cdecl (game type) -> the skins to choose from: 12, fewer in teams (2002)
constexpr uint32_t kSessionGame = 0x1C53C0; // thiscall (session) -> the game it joined, or 0
constexpr uint32_t kGameValue = 0x1E4250;   // thiscall (game; name, out 8 bytes): one of its settings
constexpr uint32_t kRightsName = 0x3139C4;  // "user1": the 'Mechs a joining player may pick
#define kPadMask ByRelease(0x376F3C, 0x34E19C)      // the pads playing on this console
#define kName1 ByRelease(0x3AEDC8, 0x384078)        // the two players' profile names (wide)
#define kName2 ByRelease(0x3AED48, 0x383FF8)
#define kMechOf ByRelease(0x1C5F30, 0x1ABB20)       // thiscall (session; pad)
#define kSkinOf ByRelease(0x1C5EF0, 0x1ABAE0)
#define kSetMech ByRelease(0x1C9D20, 0x1AF0A0)      // thiscall (session; pad, 'Mech, 1)
#define kSetSkin ByRelease(0x1C9FA0, 0x1AF320)      // thiscall (session; pad, skin)
#define kMechs ByRelease(0xD4B80, 0xCB000)          // cdecl () -> the 'Mechs
constexpr uint32_t kMechAllowed = 0xD55E0;  // thiscall ('Mechs; 'Mech, rights lo, hi, skin, guest) (Rev 1)
constexpr uint32_t kMechStep = 0xC8560;     // thiscall ('Mechs; 'Mech, 1 next / 0 back, guest) -> 0 past the end (2002)
constexpr uint32_t kSkins = 0xF0F90, kSkinCount = 0xF0BB0;  // cdecl () -> the skins; thiscall (skins) -> how many
constexpr uint32_t kColumn = 0x124, kLeaving = 0x160;       // Staging: each pad's column (0 'Mech, 1 Skin); on its way out
#define kBoxUp ByRelease(0x847C0, 0x86320)          // thiscall (screen) -> a message box is up over it

#define kNewGameVt ByRelease(0x313A18, 0x2F2450)
constexpr uint32_t kType = 0x12C, kMap = 0x128, kScore = 0x130, kTime = 0x134, kOpen = 0x13C, kPrivate = 0x138;
constexpr uint32_t kChoices = 0x98, kChosen = 0x150, kChoiceSize = 0x18, kChoiceValue = 0xC;
#define kChoose ByRelease(0xBE430, 0xB8B60)         // thiscall (barrel; index, 1 tell the screen)

uint32_t CallThis(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }

// --- the file

std::recursive_mutex g_lock;  // F1's Forget can come from another thread

std::filesystem::path File() {
    const int n = app::Instance();
    return app::Paths().settings / (n > 1 ? "remembered-" + std::to_string(n) + ".toml" : std::string("remembered.toml"));
}
toml::table& Kept() {
    static toml::table t = [] {
        toml::table read;
        std::error_code ec;
        if (!std::filesystem::exists(File(), ec)) return read;
        try {
            std::ifstream in(File(), std::ios::binary);
            read = toml::parse(in);
        } catch (const std::exception& e) {
            LOGW("remembered choices: not readable, starting afresh (%s)", e.what());
        }
        return read;
    }();
    return t;
}
void Write() {
    // a new file in the old one's place, so a crash while writing leaves one of the two whole
    std::filesystem::path part = File();
    part += ".new";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << "# What was last chosen in multiplayer (F1 > Game). Delete this file to forget it.\n" << Kept() << "\n";
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(part, File(), ec);
    if (ec) LOG_FIRST(3, "remembered choices: not written (%s)", ec.message().c_str());
}
toml::table& Sub(toml::table& in, const std::string& key) {
    if (!in[key].is_table()) in.insert_or_assign(key, toml::table{});
    return *in[key].as_table();
}

// --- 'Mech and skin

std::string Utf8Name(uint32_t va) {
    std::string s;
    for (uint32_t i = 0; i < 32 && Ok(va + 2 * i, 2); i++) {
        const uint32_t c = kernel::G<uint16_t>(va + 2 * i);
        if (!c) break;
        if (c < 0x80) s += char(c);
        else if (c < 0x800) (s += char(0xC0 | c >> 6)) += char(0x80 | (c & 63));
        else if (c < 0xD800 || c > 0xDFFF) ((s += char(0xE0 | c >> 12)) += char(0x80 | (c >> 6 & 63))) += char(0x80 | (c & 63));
    }
    return s;
}

// by profile, the second split screen player's apart: both can play the same profile
constexpr const char* kGroup[2] = {"mechs", "mechs_player_2"};

struct Rights {
    uint32_t lo = 0, hi = 0;
};
// the 'Mechs a player may pick, as 0xA5E20 works them out: any for the host, else the joined game's "user1"
Rights RightsOf(X86Context& ctx, uint32_t session) {
    if (CallThis(ctx, session, kSessionHost, {}) & 0xFF) return {0xFFFFFFFFu, 0xFFFFFFFFu};
    const uint32_t game = CallThis(ctx, session, kSessionGame, {});
    static uint32_t out = 0;
    if (!out) out = mem::AllocSystem(16);
    if (!game || !out) return {};
    kernel::W32(out, 0);
    kernel::W32(out + 4, 0);
    CallThis(ctx, game, kGameValue, {kRightsName, out});
    return {R32(out), R32(out + 4)};
}

// the game lets this player have that 'Mech and skin in the game being set up; mech: the one they have
bool Allowed(X86Context& ctx, uint32_t session, uint32_t mech, uint32_t want, uint32_t skin, uint32_t guest) {
    const uint32_t mechs = kernel::CallGuest(ctx, kMechs, {});
    if (!mechs) return false;
    if (Rev1()) {
        const uint32_t skins = kernel::CallGuest(ctx, kSkins, {});
        if (!skins || skin >= CallThis(ctx, skins, kSkinCount, {})) return false;
        const Rights r = RightsOf(ctx, session);
        return CallThis(ctx, mechs, kMechAllowed, {want, r.lo, r.hi, skin, guest}) & 0xFF;
    }
    if (skin >= kernel::CallGuest(ctx, kTeamSkins, {R32(session + kGameType)})) return false;
    for (uint32_t way = 0; way < 2; way++)
        for (uint32_t m = mech, i = 0; m && i < 64; i++, m = CallThis(ctx, mechs, kMechStep, {m, way, guest}))
            if (m == want) return true;
    return false;
}

struct Seat {
    enum { kNew, kAsked, kFollow } step = kNew;
    uint32_t mech = 0, skin = 0;  // asked for, then last seen
    Clock::time_point since{};
};
Seat g_seats[4];
Clock::time_point g_staging_seen{};

void StagingSeat(X86Context& ctx, uint32_t self, uint32_t session, uint32_t pad) {
    Seat& s = g_seats[pad];
    const uint32_t mech = CallThis(ctx, session, kMechOf, {pad}), skin = CallThis(ctx, session, kSkinOf, {pad});
    if (!mech) return;  // the game gives the first one it allows on its next update
    const auto now = Clock::now();
    const bool second = R32(session + kSessionPad) != pad;
    std::string who = Utf8Name(second ? kName2 : kName1);
    const uint32_t type = R32(session + kGameType);
    const bool teams = Rev1() ? (kernel::CallGuest(ctx, kTeams, {type}) & 0xFF) != 0
                              : kernel::CallGuest(ctx, kTeamSkins, {type}) != 12;
    if (who.empty()) who = second ? "(player 2)" : "(player 1)";
    if (s.step == Seat::kNew) {
        s.step = Seat::kFollow;
        s.mech = mech;
        s.skin = skin;
        const toml::table* t = Kept()[kGroup[second]][who].as_table();
        // a second player's profile that has only played first
        if (!t && second && who != Utf8Name(kName1)) t = Kept()[kGroup[0]][who].as_table();
        if (!t) return;
        const uint32_t want = uint32_t((*t)["mech"].value_or(int64_t(0)));
        // in teams the skin is the team, for the players there to share out
        uint32_t want_skin = teams ? skin : uint32_t((*t)["skin"].value_or(int64_t(0)));
        if (!want || (want == mech && want_skin == skin)) return;
        if (want_skin != skin && !Allowed(ctx, session, mech, want, want_skin, second ? 1 : 0)) want_skin = skin;
        if (!Allowed(ctx, session, mech, want, want_skin, second ? 1 : 0)) {
            LOGR("remembered 'Mech %X, skin %u: not allowed in this game, the game's own choice stays", want, want_skin);
            return;
        }
        if (want_skin != skin) CallThis(ctx, session, kSetSkin, {pad, want_skin});
        CallThis(ctx, session, kSetMech, {pad, want, 1});
        s.step = Seat::kAsked;
        s.mech = want;
        s.skin = want_skin;
        s.since = now;
        LOGR("remembered 'Mech %X, skin %u for player %d (was %X, %u)", want, want_skin, second ? 2 : 1, mech, skin);
        return;
    }
    if (s.step == Seat::kAsked) {
        // in a joined game the host answers first; one that refuses leaves its own, which is not the player's choice
        if ((mech == s.mech && skin == s.skin) || now - s.since > std::chrono::seconds(3)) {
            s.step = Seat::kFollow;
            s.mech = mech;
            s.skin = skin;
        }
        return;
    }
    if (mech == s.mech && skin == s.skin) return;
    s.mech = mech;
    s.skin = skin;
    if (R32(self + kColumn + 4 * pad) > 1) return;  // the team column: a change the game made, not the player
    toml::table& t = Sub(Sub(Kept(), kGroup[second]), who);
    t.insert_or_assign("mech", int64_t(mech));
    if (!teams) t.insert_or_assign("skin", int64_t(skin));
    Write();
}

// --- hosting

uint32_t Count(uint32_t barrel) { return (R32(barrel + kChoices + 4) - R32(barrel + kChoices)) / kChoiceSize; }
uint32_t ValueAt(uint32_t barrel, uint32_t i) { return R32(R32(barrel + kChoices) + i * kChoiceSize + kChoiceValue); }
std::optional<uint32_t> Value(uint32_t barrel) {
    const uint32_t i = R32(barrel + kChosen);
    if (i >= Count(barrel)) return std::nullopt;
    return ValueAt(barrel, i);
}
std::string MapName(uint32_t entry) {
    const uint32_t name = Ok(entry, 0x30) ? R32(entry) : 0;
    return Ok(name, 1) ? kernel::ReadCString(name, 128) : std::string();
}

bool Same(const std::string& a, const std::string& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        return std::tolower(x) == std::tolower(y);
    });
}

struct Hosting {
    bool plus = false;  // the type is Grinder+ (6 as Grinder, src/game/grinder_plus_menu.cpp)
    int64_t type = -1, score = -1, time = -1, open = -1, closed = -1;
    std::string map;
    bool local = false;
};
std::optional<Hosting> g_pending;  // New Game as it stood when it was last up

Hosting Read(uint32_t self, bool local) {
    Hosting h;
    h.local = local;
    const auto value = [&](uint32_t at) {
        const auto v = Value(R32(self + at));
        return v ? int64_t(*v) : int64_t(-1);
    };
    h.type = value(kType);
    h.plus = mechassault::plus::MenuIsPlus(self);
    h.score = value(kScore);
    h.time = value(kTime);
    h.open = value(kOpen);
    h.closed = value(kPrivate);
    if (const auto map = Value(R32(self + kMap))) h.map = MapName(*map);
    return h;
}
bool Choose(X86Context& ctx, uint32_t barrel, int64_t value) {
    if (value < 0) return false;
    for (uint32_t i = 0; i < Count(barrel); i++) {
        if (ValueAt(barrel, i) != uint32_t(value)) continue;
        if (R32(barrel + kChosen) != i) CallThis(ctx, barrel, kChoose, {i, 1});
        return true;
    }
    return false;
}
const char* Group(bool local) { return local ? "local" : "lan"; }
std::string TypeKey(uint32_t type, bool plus) { return "type_" + std::to_string(type) + (plus ? "_plus" : ""); }

// the map and limits last hosted with the type now chosen
void ChooseForType(X86Context& ctx, uint32_t self, bool local, uint32_t type, bool plus) {
    const toml::table* t = Kept()["hosting"][Group(local)][TypeKey(type, plus)].as_table();
    if (!t) return;
    const std::string map = (*t)["map"].value_or(std::string());
    const uint32_t maps = R32(self + kMap);
    bool found = map.empty();
    for (uint32_t i = 0; i < Count(maps) && !found; i++) {
        const uint32_t entry = ValueAt(maps, i);
        if (!Same(MapName(entry), map)) continue;
        if (R32(maps + kChosen) != i) CallThis(ctx, maps, kChoose, {i, 1});
        found = true;
    }
    if (!found) LOGR("remembered hosting: %s is not on this PC any more, the game's first map stays", map.c_str());
    Choose(ctx, R32(self + kScore), (*t)["score"].value_or(int64_t(-1)));
    Choose(ctx, R32(self + kTime), (*t)["time"].value_or(int64_t(-1)));
    LOGR("remembered hosting: game type %u%s, map %s", type, plus ? "+" : "", found ? map.c_str() : "(the first)");
}

}  // namespace

namespace mechassault {

// New Game, each frame before its update (MechAssaultMenuFrame, src/game/online_menu.cpp, for every menu)
void RememberNewGame(X86Context& ctx, uint32_t self) {
    ViewMenuUp(self);
    const std::lock_guard<std::recursive_mutex> lock(g_lock);
    static Clock::time_point seen{};
    static uint32_t type = ~0u;  // with Grinder+ as 0x106
    if (!g_remember_hosting || !self || R32(self) != kNewGameVt || !R32(self + 0x50)) return;
    for (uint32_t at : {kType, kMap, kScore, kTime, kOpen, kPrivate}) {
        const uint32_t w = R32(self + at);
        if (!Ok(w, 0x1A4) || R32(w + kChoices + 4) < R32(w + kChoices) || Count(w) > 1024) return;
    }
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    if (!session) return;
    const bool local = R32(session + kKind) == 2;
    const auto now = Clock::now();
    const bool opened = now - seen > std::chrono::milliseconds(500);
    seen = now;
    if (mechassault::plus::MenuOptionsUp()) return;  // the rows are Grinder+'s options for now
    // the rows are the AI 'MECHS options for now (src/game/bots_menu.cpp): every choice there has the value 0, which is
    // no game type (the game's list leaves 0 out, Rev 1 0x93A3B). Read as a type, closing them came back as a change of type
    // and put the type's remembered map and limits over the ones just chosen
    if (const auto t = Value(R32(self + kType)); t && *t == 0) return;
    if (opened) {
        type = ~0u;
        const toml::node_view<toml::node> kept = Kept()["hosting"][Group(local)];
        Choose(ctx, R32(self + kType), kept["type"].value_or(int64_t(-1)));
        if (kept["plus"].value_or(false)) mechassault::plus::MenuPick(ctx, self);
        if (!local) {
            // places this PC's own players leave free, as the game bounds the barrel (+0x198 to +0x19C)
            const uint32_t open = R32(self + kOpen);
            const int64_t places = kept["open"].value_or(int64_t(-1));
            if (places >= int32_t(R32(open + 0x198)) && places <= int32_t(R32(open + 0x19C))) Choose(ctx, open, places);
        }
    }
    const auto chosen = Value(R32(self + kType));
    const bool plus = mechassault::plus::MenuIsPlus(self);
    if (chosen && (*chosen | (plus ? 0x100u : 0u)) != type) {
        type = *chosen | (plus ? 0x100u : 0u);
        ChooseForType(ctx, self, local, *chosen, plus);
    }
    g_pending = Read(self, local);
}

// Staging, each frame after its update; next: the screen it goes on to (0: staying)
void RememberStaging(X86Context& ctx, uint32_t self, uint32_t next) {
    const std::lock_guard<std::recursive_mutex> lock(g_lock);
    const auto now = Clock::now();
    if (now - g_staging_seen > std::chrono::milliseconds(1500))
        for (Seat& s : g_seats) s = {};
    g_staging_seen = now;
    const uint32_t session = kernel::CallGuest(ctx, kSession, {});
    if (!session || next || kernel::G<uint8_t>(self + kLeaving)) return;
    if (g_pending && g_remember_hosting && (CallThis(ctx, session, kSessionHost, {}) & 0xFF)) {
        const Hosting& h = *g_pending;
        if (h.type >= 0) {
            toml::table& t = Sub(Sub(Kept(), "hosting"), Group(h.local));
            t.insert_or_assign("type", h.type);
            t.insert_or_assign("plus", h.plus);
            if (!h.local && h.open >= 0) t.insert_or_assign("open", h.open);
            toml::table& by = Sub(t, TypeKey(uint32_t(h.type), h.plus));
            by.insert_or_assign("map", h.map);
            by.insert_or_assign("score", h.score);
            by.insert_or_assign("time", h.time);
            Write();
            LOGR("remembered hosting: kept game type %d, map %s, score %d, time %d", int(h.type), h.map.c_str(),
                 int(h.score), int(h.time));
        }
    }
    g_pending.reset();
    if (!g_remember_mech || (CallThis(ctx, self, kBoxUp, {}) & 0xFF)) return;
    if (R32(session + kKind) != 2 && R32(session + kState) != 4) return;  // still joining, or launching
    const uint32_t pads = R32(kPadMask);
    for (uint32_t pad = 0; pad < 4; pad++)
        if (pads & (1u << pad)) StagingSeat(ctx, self, session, pad);
}

// F1 > Game: forget one of the two
void ForgetRemembered(bool mechs) {
    const std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (mechs) {
        for (const char* group : kGroup) Kept().erase(group);
    } else {
        Kept().erase("hosting");
        g_pending.reset();
    }
    Write();
}

}  // namespace mechassault

// the 2002 release's own hooks: every menu's base update (0x86BA0) and Staging's update (0xA0C80), each as it starts;
// Rev 1's are shared with the LAN and Online Play menus (src/game/online_menu.cpp)
void MechAssaultRememberMenu(X86Context& ctx, uint8_t*) { mechassault::RememberNewGame(ctx, ctx.ecx); }
void MechAssaultRememberStaging(X86Context& ctx, uint8_t*) { mechassault::RememberStaging(ctx, ctx.ecx, 0); }
