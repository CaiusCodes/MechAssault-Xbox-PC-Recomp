// mechassault-recomp patch: Online Play through a relay server (online/relay/README.md), compiled in the place of online.cpp's
// direct connections with -DMECHASSAULT_RELAY=ON. From Nikguy321's Android port (issue #20, net/online.cpp), MIT: online/relay/
// LICENSE.txt; the app's own parts are left out, and Windows' are in.
//
// Everything goes through the server and no player's address goes to another, unless the player turns Direct play on in the
// F1 menu, after a warning (Settings::online_direct), and the other one has too: then these two talk directly while that works
// (relay/direct.h). The warning of the direct connections' own version never comes up here (DirectAccepted). Until messages are encrypted and a host can kick and block, no build for players has
// this: the option is off, and no server is named here.
#if XBE_RELAY

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "app/app.h"
#include "app/overlay.h"
#include "core/log.h"
#include "kernel/kernel.h"
#include "relay/session.h"
#include "xdk/lan_ping.h"
#include "xdk/online.h"

namespace online {
namespace {

// Ours: one up when copies of the game from before and after a change must not meet.
// 2: upstream's v0.8.7. Each copy makes the host's computer-controlled 'Mechs itself, so one that knows none would play another match
// 3: v0.8.10 (its lobby and bots since v0.8.7), and the messages locked between players (relay/secret.h). Agreed with Nikguy321: Android goes to 3 with the same
constexpr uint32_t kNetwork = 3;
// the program, in the highest 8 bits of the build's number (client.h): 0 Android, 1 this one
constexpr uint32_t kProgram = 1u << 24;

std::atomic<net::Session*> g_session{nullptr};  // from the first visit to online play on, till the program ends
std::atomic<bool> g_chosen{false}, g_hosting{false};

// What a restart of the game hands on (restart.cpp, kernel::Relaunch): that online play was chosen, the code the player last typed, the
// one his own match last had, with the server's proof of that, and which of the two he did last. Only the game's own thread writes these
constexpr const char* kEnvChosen = "MECHASSAULT_ONLINE";
constexpr const char* kEnvCode = "MECHASSAULT_ONLINE_CODE";
constexpr const char* kEnvHosted = "MECHASSAULT_ONLINE_HOSTED";
constexpr const char* kEnvProof = "MECHASSAULT_ONLINE_PROOF";
constexpr const char* kEnvRole = "MECHASSAULT_ONLINE_ROLE";  // HOST or JOIN

void Keep(const char* name, const std::string& value) {
    const char* now = std::getenv(name);
    if (value == (now ? now : "")) return;
#ifdef _WIN32
    _putenv_s(name, value.c_str());  // this program's own copy, and what a restart hands on
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

std::string Kept(const char* name) {
    const char* e = std::getenv(name);
    const std::string v = e && std::strlen(e) < 64 ? e : "";
    for (const char c : v)
        if (c < 32 || c > 126) return "";
    return v;
}

// A test names its server here, and reads the match's code in the log
constexpr const char* kEnvServer = "MA_ONLINE_SERVER";
bool Tested() { return std::getenv(kEnvServer) != nullptr; }

std::string Server() {
    if (Tested()) return std::getenv(kEnvServer);
    std::string s;
    {
        std::lock_guard<std::recursive_mutex> ui(app::UiLock());
        s = app::Get().lobby_url;
    }
    if (s.find('/') != std::string::npos) {  // a server of upstream's, from a settings file of the PC version
        LOG_FIRST(1, "online: lobby_url in the settings is none of our servers: passed over");
        s.clear();
    }
    if (s.empty()) s = kServer;
    return s;
}

// This device's own key, by which the server gives a host his code back once the game has restarted itself, and a player his seat. A
// second copy on one computer has its own, or the server would take it for the first one coming back
// "online": the key the server knows this device by. "online_player": what the player's lasting key is made from, which
// goes to nobody (relay/secret.h)
std::array<uint8_t, 16> Key(const char* what) {
    const std::string name = std::string(what) + (app::Instance() > 1 ? "-" + std::to_string(app::Instance()) : "") + ".key";
    const std::filesystem::path file = app::Paths().settings / name;
    std::array<uint8_t, 16> key{};
    char* bytes = reinterpret_cast<char*>(key.data());
    if (std::ifstream in(file, std::ios::binary); in.read(bytes, std::streamsize(key.size()))) return key;
    net::Session::Random(key.data(), key.size());
    std::ofstream(file, std::ios::binary | std::ios::trunc).write(bytes, std::streamsize(key.size()));
    return key;
}

// Players this PC's host has blocked: a line for each, the lasting key they prove (relay/secret.h) in 64 letters and the
// name they had. And those sent out of the match with the code he has now, which goes through the game's restarts
struct Blocked {
    net::Secret::Key who;
    std::string name;
};
std::mutex g_out_lock;
std::vector<Blocked> g_blocked;
std::vector<net::Secret::Key> g_sent_out;
constexpr const char* kEnvOut = "MECHASSAULT_ONLINE_OUT";  // the first 8 of them
constexpr size_t kMostBlocked = 500;

std::string Hex(const net::Secret::Key& k) {
    std::string s;
    for (const uint8_t b : k) s += "0123456789abcdef"[b >> 4], s += "0123456789abcdef"[b & 15];
    return s;
}
bool UnHex(const std::string& s, net::Secret::Key& k) {
    if (s.size() < 64) return false;
    for (size_t i = 0; i < 64; i++) {
        const char* const digits = "0123456789abcdef";
        const char* d = s[i] ? std::strchr(digits, s[i]) : nullptr;
        if (!d) return false;
        k[i / 2] = uint8_t(k[i / 2] << 4 | (d - digits));
    }
    return true;
}
std::filesystem::path BlockedFile() {
    return app::Paths().settings / (app::Instance() > 1 ? "online_blocked-" + std::to_string(app::Instance()) + ".txt" : "online_blocked.txt");
}
void ReadBlocked() {  // once, by whoever needs it first: Online Play or the settings menu; with the lock held
    static bool read = false;
    if (std::exchange(read, true)) return;
    std::ifstream in(BlockedFile());
    for (std::string line; std::getline(in, line) && g_blocked.size() < kMostBlocked;) {
        Blocked b;
        if (UnHex(line, b.who)) b.name = line.size() > 65 ? line.substr(65, 64) : "", g_blocked.push_back(b);
    }
    if (const char* e = std::getenv(kEnvOut); e && app::Relaunched()) {
        net::Secret::Key k;
        for (std::string s = e; s.size() >= 64 && UnHex(s, k); s.erase(0, 64)) g_sent_out.push_back(k);
    }
}
bool WriteBlocked() {
    std::ofstream out(BlockedFile(), std::ios::trunc);
    for (const Blocked& b : g_blocked) out << Hex(b.who) << ' ' << b.name << '\n';
    out.flush();
    return bool(out);
}
void TellOut(net::Session& s) {  // with the lock held
    std::vector<net::Secret::Key> all = g_sent_out;
    for (const Blocked& b : g_blocked) all.push_back(b.who);
    s.Out(all);
    std::string e;
    for (size_t i = g_sent_out.size() > 8 ? g_sent_out.size() - 8 : 0; i < g_sent_out.size(); i++) e += Hex(g_sent_out[i]);
    if (const char* now = std::getenv(kEnvOut); e == (now ? now : "")) return;
#ifdef _WIN32
    _putenv_s(kEnvOut, e.c_str());
#else
    if (e.empty()) unsetenv(kEnvOut);
    else setenv(kEnvOut, e.c_str(), 1);
#endif
}

uint32_t Hash(const char* text) {  // FNV-1a
    uint32_t h = 2166136261u;
    for (; *text; text++) h = (h ^ uint8_t(*text)) * 16777619u;
    return h;
}

void Start() {
    static std::once_flag once;
    std::call_once(once, [] {
        net::Client::Identity id;
        id.key = Key("online");
        const std::array<uint8_t, 16> own = Key("online_player");
        id.version.game = Hash(app::kGame.online_compat());
        id.version.network = kNetwork;
        id.build = kProgram | uint32_t(app::kGame.online_build);
        uint8_t b[3];
        do net::Session::Random(b, sizeof(b));
        while (!b[2]);  // none ends in 0: a host's own game is asked from such a one (session.cpp)
        id.standin = 10u << 24 | uint32_t(b[0]) << 16 | uint32_t(b[1]) << 8 | b[2];
        net::GameSide game;
        game.games_port = app::kGame.games_port;
        game.make_search = app::kGame.make_search;
        game.answer_search = app::kGame.answer_search;
        // byte 18 of an announcement: how many play; 19: how many more may come in
        game.full = [](const std::vector<uint8_t>& a) { return xnet::LanPing::IsAnnouncement(a.data(), int(a.size())) && !a[19]; };
        game.inject = [](uint16_t port, uint32_t address, uint16_t from, const uint8_t* data, int size) {
            xnet::Inject(port, address, from, data, size);
            return true;
        };
        game.forget = [] {
            xnet::ClearOnline();
            return true;
        };
        game.log = [](const char* line) { LOGI("%s", line); };
        auto* session = new net::Session(Server(), id, game, &own);
        session->LastCode(Kept(kEnvHosted), std::strtoull(Kept(kEnvProof).c_str(), nullptr, 16));
        {
            std::lock_guard<std::mutex> lock(g_out_lock);
            ReadBlocked();
            TellOut(*session);
        }
        {
            std::lock_guard<std::recursive_mutex> ui(app::UiLock());
            session->PlayDirect(app::Get().online_direct);
        }
        g_session = session;
    });
}

}  // namespace

bool Offered() {
    if (!app::kGame.online_compat || !app::kGame.online_compat() || !app::kGame.games_port || Server().empty()) return false;
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());
    return app::Get().online_games;
}

void Choose(bool internet) {  // the Multiplayer menu says it anew at every picture
    Keep(kEnvChosen, internet ? "1" : "");
    if (g_chosen == internet) return;
    if (internet) {
        if (!Offered()) return;
        Start();  // before anything of the game's asks it
    }
    g_chosen = internet;
    g_session.load()->Choose(internet);
    xnet::ClearOnline();
    LOGI("online: %s", internet ? "chosen" : "left");
}

bool Enabled() { return g_chosen; }

uint32_t StandIn() {
    net::Session* s = g_session;
    return s ? s->StandIn() : 0;
}

void Send(uint16_t src_port, uint32_t address, uint16_t port, const uint8_t* data, int size) {
    if (net::Session* s = g_session) s->Send(src_port, address, port, data, size);
}

void Hosting(bool on) {
    g_hosting = on;  // over System Link too: the way back to the lobby after a match asks it (online_menu.cpp)
    if (net::Session* s = g_session) s->Hosting(on);
}

void Left() {
    if (net::Session* s = g_session) s->Left();
}

bool HostingNow() { return g_hosting; }

std::string HostCode() {  // at every picture of a host's Staging screen
    net::Session* s = g_session;
    const std::string code = s ? s->HostCode() : "";
    if (code.empty()) return code;
    if (const std::string before = Kept(kEnvHosted); !before.empty() && before != code) {  // another code: nobody was sent out of it
        std::lock_guard<std::mutex> lock(g_out_lock);
        g_sent_out.clear();
        TellOut(*s);
    }
    if (static std::string said; Tested() && code != said) LOGI("online: (a test) the match's code is %s", (said = code).c_str());
    Keep(kEnvHosted, code);
    char proof[17];
    std::snprintf(proof, sizeof(proof), "%016llx", static_cast<unsigned long long>(s->HostProof()));
    Keep(kEnvProof, proof);
    Keep(kEnvRole, "HOST");
    return code;
}

void LookUp(const std::string& code) {
    if (!code.empty()) {
        Keep(kEnvCode, code);
        Keep(kEnvRole, "JOIN");
    }
    if (net::Session* s = g_session) s->LookUp(code);
}

Lookup LookupState() {
    net::Session* s = g_session;
    if (!s) return Lookup::None;
    net::Reason why;
    switch (s->found(why)) {
    case net::Session::Found::None: return Lookup::None;
    case net::Session::Found::Waiting: return Lookup::Waiting;
    case net::Session::Found::Yes: return Lookup::Found;
    case net::Session::Found::No: break;
    }
    switch (why) {
    case net::Reason::NoRoom: return Lookup::NoRoom;
    case net::Reason::Closed:
    case net::Reason::HostLeft: return Lookup::Closed;
    case net::Reason::Full: return Lookup::Full;
    case net::Reason::Started: return Lookup::Started;
    case net::Reason::Version: return Lookup::Version;
    case net::Reason::Limit: return Lookup::Limit;
    case net::Reason::Paused: return Lookup::Paused;
    case net::Reason::Update: return Lookup::Update;
    case net::Reason::Unreachable: return Lookup::Unreachable;
    case net::Reason::NoAnswer: return Lookup::NoAnswer;
    case net::Reason::Removed: return Lookup::Removed;
    default: return Lookup::Failed;
    }
}

bool HostAway() {
    net::Session* s = g_session;
    return s && s->HostAway();
}

bool HostLost() {
    net::Session* s = g_session;
    return s && s->HostLost();
}

bool CanRemove() { return g_chosen && g_hosting && g_session.load(); }

bool Remove(uint32_t address, const std::string& name, bool block) {
    net::Session* s = g_session;
    net::Secret::Key who;
    if (!s || !s->Remove(address, who)) return false;
    std::lock_guard<std::mutex> lock(g_out_lock);
    g_sent_out.push_back(who);
    bool known = false;
    for (const Blocked& b : g_blocked) known = known || b.who == who;
    if (block && !known && g_blocked.size() < kMostBlocked) {
        std::string plain;
        for (const char c : name)
            if (uint8_t(c) >= 32 && c != 127 && plain.size() < 64) plain += c;
        g_blocked.push_back({who, plain});
        if (!WriteBlocked()) LOGW("online: the list of blocked players could not be written");
    }
    TellOut(*s);
    LOGI("online: a player was sent out%s (%zu blocked)", block ? " and blocked" : "", g_blocked.size());
    return true;
}

bool WasRemoved() {
    net::Session* s = g_session;
    return s && s->Removed();
}

void Goodbye() {
    if (net::Session* s = g_session) s->Goodbye();
}

void HandOver() {
    if (net::Session* s = g_session) s->HandOver();
}

ServiceState ServerState() {
    net::Session* s = g_session;
    switch (s ? s->service() : net::Client::Service::Unknown) {
    case net::Client::Service::Ready: return ServiceState::Ready;
    case net::Client::Service::Paused: return ServiceState::Paused;
    case net::Client::Service::Update: return ServiceState::Update;
    case net::Client::Service::Unreachable: return ServiceState::Unreachable;
    default: return ServiceState::Unknown;
    }
}

bool Relaunched() { return app::Relaunched(); }

bool Resumed(std::string& code, bool& host) {
    host = false;
    static std::atomic<bool> taken{false};
    if (taken.exchange(true)) return false;
    if (!app::Relaunched() || Kept(kEnvChosen) != "1") return false;
    code = Kept(kEnvCode);
    host = Kept(kEnvRole) == "HOST";
    LOGI("online: the game restarted out of online play: back to its screen");
    return true;
}

void KeepForRestart(const char* name, const std::string& value) { Keep(name, value); }
std::string KeptFromRestart(const char* name) { return Kept(name); }

// the warning of the direct connections' own version, before Online Play's screen: here it stands in the menu alone
bool DirectAccepted() { return true; }
void AcceptDirect() {}
int Asking() { return 0; }
void NotNow() {}

void MenuRows() {  // on the menu's page Online, with the settings' lock held
    if (!Offered()) return;
    app::Heading("Online play");
    net::Session* s = g_session;
    // the entries as the game's menu shows them (upstream's multiplayer_menu.cpp and online_menu.cpp)
    app::Note(s && g_chosen ? s->Status().c_str()
                             : "In the game's own menu: MULTIPLAYER, then ONLINE. HOST GAME gives you a code, and your friends type it in "
                               "under JOIN GAME.");
    app::Settings& set = app::Get();
    static bool warn = false;  // its switch was pressed, and the warning not answered yet: it stays off till then
    bool on = set.online_direct;
    app::Row("Direct play");
    if (app::Toggle("##online-direct", on)) {
        warn = on && !warn;
        if (!on) {
            set.online_direct = false;
            if (s) s->PlayDirect(false);
            app::Save();
            LOGI("online: direct play is off");
        }
    }
    app::Hint("Players who both turn this on send their game to each other instead of through the server, which is often faster. "
              "When it doesn't work, the server is used as always.");
    if (warn) {
        app::Note("The other players who have it on can then see your IP address, and you theirs. Turn it on only when you play with "
                  "people you trust.");
        app::Row("");
        if (app::Button("##online-direct-yes", "I understand, turn it on")) {
            warn = false;
            set.online_direct = true;
            if (s) s->PlayDirect(true);
            app::Save();
            LOGI("online: direct play is on");
        }
    }
    std::lock_guard<std::mutex> lock(g_out_lock);
    ReadBlocked();
    if (g_blocked.empty()) return;
    app::Row(g_blocked.size() == 1 ? "1 blocked player" : (std::to_string(g_blocked.size()) + " blocked players").c_str());
    if (app::Button("##online-unblock", "Unblock everyone")) {
        g_blocked.clear();
        WriteBlocked();
        if (s) TellOut(*s);
    }
    std::string names;
    for (const Blocked& b : g_blocked) names += (names.empty() ? "" : ", ") + (b.name.empty() ? std::string("?") : b.name);
    app::Hint(("They can't join the games you host: " + names).c_str());
}

}  // namespace online
#endif  // XBE_RELAY
