// mechassault-recomp patch: Online Play (online.h). One thread (Worker) talks to the signalling server and makes and
// ends the game's room and its peer connections; the title's threads only note what they want and send on connections
// already open, so they never wait on the network. Builds without the transport (XBE_ONLINE unset, the Linux build
// for now) never offer Online Play.
//
// By invitation only (j, 2026-12-10): no list of games. A host's room gets a code from the server (HostCode), which
// the game's own Staging screen shows; a player types it in the game's own keyboard screen (LookUp), the room found is
// the one game their System Link search sees, and the title joins it as it would a LAN game.
#if !XBE_RELAY  // else online_relay.cpp has all of this
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "app/app.h"
#include "app/overlay.h"
#include "core/log.h"
#include "xdk/online.h"

#if XBE_ONLINE
#include "session.h"
#include "signal_client.h"
#endif

namespace online {
namespace {

using Clock = std::chrono::steady_clock;

// the public signalling server: kServer (online.h, Online Play's switch); Settings::lobby_url replaces it
constexpr const char* kDefaultServer = kServer;

std::atomic<bool> g_chosen{false};
std::atomic<bool> g_direct{false};    // Settings::online_direct, read once and kept by MenuRows
std::atomic<int> g_asking{0};         // the warning's number while it waits for an answer
std::atomic<bool> g_declined{false};  // "Not now", until the player next chooses Online Play

// what a restart of the game (kernel::Relaunch: a new process, which inherits this one's environment) keeps of
// Online Play: that it was chosen, the code the player last typed and the code this PC last hosted
constexpr const char* kEnvChosen = "MECHASSAULT_ONLINE";
constexpr const char* kEnvCode = "MECHASSAULT_ONLINE_CODE";
constexpr const char* kEnvHosted = "MECHASSAULT_ONLINE_HOSTED";
constexpr const char* kEnvRole = "MECHASSAULT_ONLINE_ROLE";  // HOST or JOIN: what this player last did
void Keep(const char* name, const std::string& value) {
#ifdef _WIN32
    SetEnvironmentVariableA(name, value.empty() ? nullptr : value.c_str());
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}
std::string Kept(const char* name) {
#ifdef _WIN32
    char buf[64] = {};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    std::string v = n > 0 && n < sizeof(buf) ? std::string(buf, n) : std::string();
#else
    const char* e = std::getenv(name);
    std::string v = e && std::strlen(e) < 64 ? e : "";
#endif
    for (char c : v)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return {};  // a code, or "1"
    return v.size() <= 16 ? v : std::string();
}

std::string Server() {
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());
    std::string u = app::Get().lobby_url.empty() ? kDefaultServer : app::Get().lobby_url;
    while (!u.empty() && u.back() == '/') u.pop_back();
    // the server carries each connection's keys (its descriptions' fingerprints): only over TLS (wss://), which the
    // transport verifies, but for a test server on this PC
    bool local = false;
    for (const char* host : {"ws://127.0.0.1", "ws://localhost", "ws://[::1]"}) {
        const size_t n = std::strlen(host);
        if (u.compare(0, n, host) == 0 && (u.size() == n || u[n] == ':' || u[n] == '/')) local = true;
    }
    if (!u.empty() && u.rfind("wss://", 0) != 0 && !local) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) LOGW("online: %s is not a wss:// address: Online Play is off", u.c_str());
        return {};
    }
    return u;
}

const char* Compat() {  // the signalling server takes no spaces in it (limits.ts validCompat)
    static const std::string id = [] {
        const char* c = app::kGame.online_compat ? app::kGame.online_compat() : nullptr;
        std::string s = c ? c : "";
        std::replace(s.begin(), s.end(), ' ', '-');
        return s;
    }();
    return id.empty() ? nullptr : id.c_str();
}

constexpr const char* kWarning =
    "Online Play connects you straight to the other players in each game you host or join (Direct Connection). "
    "Every player in that game can see your IP address, and you can see theirs. With it someone can tell roughly "
    "where you are (your town or internet provider) and could try to flood your connection. Only give your game's "
    "code to people you trust.";

std::atomic<int> g_service{int(ServiceState::Unknown)};  // what the server said last (AskInfo)

#if XBE_ONLINE

// a code's lookup (GET /v1/rooms/<code>): again while its room has no announcement yet, a few times at most (the
// server allows an address 10 a minute)
constexpr auto kLookAgain = std::chrono::seconds(3);
constexpr int kLookTries = 6;
constexpr auto kLookRefresh = std::chrono::seconds(15);    // a room found: looked up again this often while searched
constexpr auto kServerWithin = std::chrono::seconds(8);    // the server not answering by then: a failed lookup
constexpr auto kSearchFor = std::chrono::seconds(6);       // a search goes on this long after the title's last one
constexpr auto kAnnounceEvery = std::chrono::seconds(10);  // the server's BEACON_SPACING_MS
constexpr auto kAnswerWithin = std::chrono::seconds(3);    // a host's game that answers no search by then takes nobody
constexpr auto kOpenWithin = std::chrono::seconds(15);     // a room that does not open by then is given up
constexpr auto kIdleLeave = std::chrono::seconds(60);      // a joined game the title sends nothing to is left
constexpr auto kWaitFor = std::chrono::seconds(5);         // a datagram held for a peer whose connection opens
constexpr auto kRefusedFor = std::chrono::seconds(10);     // a game that refused or dropped this PC: asked again after
constexpr auto kHostAgain = std::chrono::seconds(15);      // a host whose listing failed lists again after
constexpr size_t kMaxWaiting = 32;
// what one player may send this PC, about ten times a 20-updates-a-second match's busiest peer: beyond it their
// datagrams are dropped before the title sees them, so one player cannot bury the title in work
constexpr double kMemberDatagramsPerSecond = 200, kMemberBytesPerSecond = 64 * 1024, kBurstSeconds = 2;
constexpr auto kInfoEvery = std::chrono::minutes(5);  // the server's switch (AskInfo), read again this often
// each datagram between players: its source and destination ports (the title's own numbers, big endian), then the
// title's bytes
constexpr int kHeader = 4;
const uint32_t kAsker = htonl(0x0AFFFF00);  // 10.255.255.0: who a host's own search for its announcement comes from

struct Game {  // the game a code found
    std::string id;
    uint32_t addr = 0;  // its host's stand-in, network order
    uint16_t port = 0;  // its announcement's port
    std::vector<uint8_t> announcement;
};

struct Waiting {
    uint32_t addr;
    std::vector<std::byte> frame;
    Clock::time_point at;
};

std::mutex g_lock;  // everything below
std::condition_variable g_wake;
uint32_t g_standin = 0;
std::string g_standin_text;
std::vector<Game> g_games;  // the room the player's code found (one at most): what the title's searches see
Clock::time_point g_searched_at{};
std::unordered_map<std::string, Clock::time_point> g_refused;  // room code -> when it refused this PC
std::string g_code;            // the code the player typed (LookUp), "" for none
Lookup g_lookup = Lookup::None;
int g_look_tries = 0;
Clock::time_point g_look_next{}, g_look_asked{};
std::string g_host_code;       // the code of the room this PC hosts, once the server gave one
std::string g_last_host_code;  // and the last one it had, asked for again by its next game
Clock::time_point g_announced_at{};  // the host's game last announced its game (answering a search)
bool g_hosting = false;  // the title hosts (Hosting)
bool g_left = false;     // the title left the game it joined (Left)
std::string g_join;      // the code's game the title sent to while in none: its room, to join
std::deque<Waiting> g_waiting;
std::shared_ptr<Session> g_session;                   // the room's connections while in one
std::unordered_map<uint32_t, std::string> g_routes;  // a member's stand-in -> its tag in the room
std::unordered_map<std::string, uint32_t> g_tags;    // and back
Clock::time_point g_sent_at{};                        // the title last sent to its game's players
std::vector<uint8_t> g_announcement;                  // the host's game's latest announcement (Send)
uint16_t g_announcement_port = 0;
bool g_announcement_new = false;
std::string g_status = "Not used yet this run";
std::atomic<bool> g_info_stale{false};  // the server turned a room away for its switch: read /v1/info again

void Wake() { g_wake.notify_all(); }

void Status(std::string text) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (text != g_status) LOGI("online: %s", text.c_str());
    g_status = std::move(text);
}

std::string Base64Url(const std::vector<uint8_t>& in) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t v = uint32_t(in[i]) << 16 | uint32_t(in[i + 1]) << 8 | in[i + 2];
        for (int s = 18; s >= 0; s -= 6) out += k[(v >> s) & 63];
    }
    if (i + 1 == in.size()) {
        uint32_t v = uint32_t(in[i]) << 16;
        out += k[(v >> 18) & 63];
        out += k[(v >> 12) & 63];
    } else if (i + 2 == in.size()) {
        uint32_t v = uint32_t(in[i]) << 16 | uint32_t(in[i + 1]) << 8;
        for (int s = 18; s >= 6; s -= 6) out += k[(v >> s) & 63];
    }
    return out;
}

bool FromBase64Url(const std::string& in, std::vector<uint8_t>& out) {
    out.clear();
    uint32_t v = 0;
    int bits = 0;
    for (char c : in) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '-' ? 62 : c == '_' ? 63 : -1;
        if (d < 0) return false;
        v = v << 6 | uint32_t(d);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(uint8_t(v >> bits));
        }
    }
    return true;
}

uint32_t Parse(const std::string& text) {
    in_addr a{};
    return inet_pton(AF_INET, text.c_str(), &a) == 1 ? a.s_addr : 0;
}

// the player's guest key, kept beside the settings (the server derives a guest id from it, so a dropped player gets
// their seat back; it is never shown to the other players). A second copy on the same PC (--instance 2, as its hdd2)
// has its own, or the server would take it for the first one coming back
std::string GuestKey() {
    const std::string name = app::Instance() > 1 ? "online_guest-" + std::to_string(app::Instance()) + ".key"
                                                  : "online_guest.key";
    const std::filesystem::path file = app::Paths().settings / name;
    std::string key;
    if (std::ifstream in(file); in) std::getline(in, key);
    while (!key.empty() && (key.back() == '\r' || key.back() == ' ')) key.pop_back();
    if (ValidGuestKey(key)) return key;
    key = NewGuestKey();
    if (std::ofstream out(file, std::ios::trunc); out) out << key << '\n';
    return key;
}

ClientIdentity Identity() {
    static const ClientIdentity identity = [] {
        ClientIdentity id;
        id.product.clear();
        for (const wchar_t* p = app::kGame.name; p && *p; p++)
            if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) id.product += char(*p);
        id.product += "-Recomp";
        id.guestKey = GuestKey();
        id.build = app::kGame.online_build;
        return id;
    }();
    return identity;
}

// a datagram for the other players: the header, then the title's bytes
std::vector<std::byte> Frame(uint16_t src_port, uint16_t port, const uint8_t* data, int size) {
    std::vector<std::byte> f(size_t(kHeader + size));
    f[0] = std::byte(src_port >> 8);
    f[1] = std::byte(src_port);
    f[2] = std::byte(port >> 8);
    f[3] = std::byte(port);
    std::memcpy(f.data() + kHeader, data, size_t(size));
    return f;
}

// a datagram from a player of the title's game (the worker's thread, from Session::Tick)
// a player's allowance: datagrams and bytes, refilled each second up to kBurstSeconds' worth
struct Budget {
    double datagrams = kMemberDatagramsPerSecond * kBurstSeconds, bytes = kMemberBytesPerSecond * kBurstSeconds;
    Clock::time_point at = Clock::now(), warned{};
    uint64_t dropped = 0;
};
std::unordered_map<std::string, Budget> g_budgets;  // a member's tag -> its allowance (g_lock)

void OnData(const std::string& from, const std::byte* data, size_t size) {
    if (size <= size_t(kHeader)) return;
    uint32_t addr = 0;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (auto it = g_tags.find(from); it != g_tags.end()) addr = it->second;
        if (!addr) return;
        Budget& b = g_budgets[from];
        const auto now = Clock::now();
        const double s = std::chrono::duration<double>(now - b.at).count();
        b.at = now;
        b.datagrams = std::min(kMemberDatagramsPerSecond * kBurstSeconds, b.datagrams + s * kMemberDatagramsPerSecond);
        b.bytes = std::min(kMemberBytesPerSecond * kBurstSeconds, b.bytes + s * kMemberBytesPerSecond);
        if (b.datagrams < 1 || b.bytes < double(size)) {
            b.dropped++;
            if (now - b.warned > std::chrono::minutes(1)) {
                b.warned = now;
                LOGW("online: %s sends more than a game does: %llu datagrams dropped so far", from.c_str(),
                     (unsigned long long)b.dropped);
            }
            return;
        }
        b.datagrams -= 1;
        b.bytes -= double(size);
    }
    const auto* p = reinterpret_cast<const uint8_t*>(data);
    const uint16_t src_port = uint16_t(p[0] << 8 | p[1]), port = uint16_t(p[2] << 8 | p[3]);
    xnet::Inject(port, addr, src_port, p + kHeader, int(size) - kHeader);
}

struct Room {
    std::unique_ptr<SignalClient> signal;
    std::shared_ptr<Session> session;
    bool host = false;
    std::string id;  // the joined game's room
    Clock::time_point opened{}, searched{}, announced{};
    std::vector<uint8_t> listed;  // the announcement last given the room, fitted to a fixed search
    std::vector<uint8_t> search;  // this room's own search, asked of its own game
    std::string phase = "lobby";  // what the room was last told of the host's game (takes players or not)
};

struct Info {
    bool known = false, ready = false;
    std::vector<std::string> stun;
    Clock::time_point asked{};
};

// the server's line for players: printable ASCII, 160 characters at most (it is shown as plain text)
std::string NoticeOf(const Json& answer) {
    std::string notice, out;
    if (answer.contains("notice") && answer["notice"].is_string()) notice = answer["notice"].get<std::string>();
    for (char c : notice)
        if (c >= 0x20 && c <= 0x7E && out.size() < 160) out += c;
    return out;
}

// what the server offers (GET /v1/info): ready once it is set up, on (its emergency switch) and this build is not
// older than it lets play; Direct Connection's STUN servers. Read again every few minutes outside a game and after
// each game ends, so a pause reaches every copy
void AskInfo(Info& info, bool in_room) {
    const auto now = Clock::now();
    if (info.known && (in_room || now - info.asked < kInfoEvery)) return;
    if (!info.known && now - info.asked < std::chrono::seconds(20)) return;
    info.asked = now;
    auto answer = Snapshot(Server() + "/v1/info", std::chrono::seconds(5), Identity());
    if (!answer) {
        if (!info.known) {
            Status("Can't reach the Online Play server");
            g_service = int(ServiceState::Unreachable);
        }
        return;
    }
    Info fresh;
    fresh.asked = now;
    fresh.known = true;
    if ((*answer)["features"].is_array())
        for (const auto& f : (*answer)["features"])
            if (f.is_string() && f.get<std::string>() == "codes") fresh.ready = true;
    if ((*answer)["stun"].is_array())
        for (const auto& s : (*answer)["stun"])
            if (s.is_string()) fresh.stun.push_back(s.get<std::string>());
    const std::string notice = NoticeOf(*answer);
    const bool paused = answer->value("status", "on") == "paused";
    const int min_build = (*answer)["min_build"].is_number_integer() ? (*answer)["min_build"].get<int>() : 0;
    if (paused) {
        fresh.ready = false;
        Status("Online Play is paused" + (notice.empty() ? std::string() : ": " + notice));
    } else if (app::kGame.online_build < min_build) {
        fresh.ready = false;
        Status("This version can't play online any more: update the game" +
               (notice.empty() ? std::string() : ". " + notice));
    } else if (!fresh.ready) {
        Status("The Online Play server is not set up yet");
    }
    g_service = int(fresh.ready ? ServiceState::Ready : paused ? ServiceState::Paused
                    : app::kGame.online_build < min_build ? ServiceState::Update : ServiceState::Unreachable);
    if (info.ready != fresh.ready || !info.known)
        LOGI("online: the server %s", fresh.ready ? "is on" : paused ? "is paused" : "is not open to this build");
    info = std::move(fresh);
}

// what a lookup's refusal means for the player (the game's own message for each: src/game/online_menu.cpp)
Lookup LookupOf(const std::string& reason) {
    if (reason == "no-room") return Lookup::NoRoom;
    if (reason == "closed" || reason == "expired") return Lookup::Closed;
    if (reason == "full") return Lookup::Full;
    if (reason == "started") return Lookup::Started;
    if (reason == "version") return Lookup::Version;
    if (reason == "limit") return Lookup::Limit;
    if (reason == "paused") return Lookup::Paused;
    if (reason == "update") return Lookup::Update;
    return Lookup::Failed;
}

// the room of the player's code (GET /v1/rooms/<code>): the one game the title's searches see once its host's game
// has announced it
void Look(const std::string& code) {
    const char* compat = Compat();
    if (!compat) return;
    auto answer = Snapshot(Server() + "/v1/rooms/" + UrlEncode(code) + "?compat=" + UrlEncode(compat),
                           std::chrono::seconds(4), Identity());
    Game game;
    std::string reason;
    if (!answer) {
        reason = "unreachable";
    } else if (answer->value("type", "") == "room" && (*answer)["room"].is_object()) {
        const Json& r = (*answer)["room"];
        game.id = r.value("id", "");
        game.addr = Parse(r.value("addr", ""));
        if (r["beacon"].is_object()) {
            game.port = uint16_t(r["beacon"].value("port", 0));
            if (!FromBase64Url(r["beacon"].value("data", ""), game.announcement)) game.announcement.clear();
        }
        if (game.id != code || !game.addr) reason = "bad-answer";
    } else {
        reason = answer->value("reason", "bad-answer");
    }
    std::lock_guard<std::mutex> lock(g_lock);
    if (code != g_code) return;  // the player gave up or typed another meanwhile
    const auto now = Clock::now();
    g_look_tries++;
    if (reason.empty() && (!game.port || game.announcement.empty() || game.addr == g_standin)) {
        // its host's game has not announced it yet: again shortly, a few times
        g_games.clear();
        g_lookup = g_look_tries >= kLookTries ? Lookup::NoAnswer : Lookup::Waiting;
        g_look_next = now + kLookAgain;
    } else if (reason.empty()) {
        g_games = {std::move(game)};
        g_lookup = Lookup::Found;
        g_look_next = now + kLookRefresh;
    } else {
        g_games.clear();
        g_lookup = reason == "unreachable" ? Lookup::Unreachable : LookupOf(reason);
        if (reason == "paused" || reason == "update") g_info_stale = true;
    }
    if (g_lookup != Lookup::Waiting && g_lookup != Lookup::Found)
        LOGI("online: the code the player typed found no game (%s)", reason.empty() ? "no answer" : reason.c_str());
    else if (g_lookup == Lookup::Found && g_look_tries == 1)
        LOGI("online: the code the player typed found its game");
}

void Close(Room& room, const char* why) {
    if (!room.signal) return;
    LOGI("online: %s the game%s%s", room.host ? "stopped hosting" : "left", why ? ": " : "", why ? why : "");
    std::shared_ptr<Session> old;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        old = std::exchange(g_session, nullptr);
        g_routes.clear();
        g_tags.clear();
        g_budgets.clear();
        g_waiting.clear();
        if (room.host) g_host_code.clear();
        if (!room.host) {
            // the title's next datagram to it joins again, after a pause (the server limits joins)
            if (why) g_refused[room.id] = Clock::now();
            g_join.clear();
            g_left = false;
        }
    }
    if (old) {
        old->Close();
        // the title's threads hold it only for a send: the last one goes here, not on theirs
        for (int i = 0; i < 100 && old.use_count() > 2; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    old.reset();
    room.session.reset();
    xnet::ClearOnline();  // nothing its players sent reaches the next game's sockets
    room.signal->Close();
    room = Room{};
}

void Open(Room& room, bool host, const std::string& id) {
    const char* compat = Compat();
    if (!compat) return;
    std::string addr;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        addr = g_standin_text;
    }
    // the server's nickname for the player, which no game shows (the title's own name for it travels in its
    // datagrams)
    // a host's room seats the game's own System Link limit, 8; XBE_ONLINE_SEATS (2 to 8) seats fewer, for the
    // developers' tests of a full room
    int seats = 8;
    if (const char* v = std::getenv("XBE_ONLINE_SEATS")) seats = std::clamp(std::atoi(v), 2, 8);
    // a host asks for the code it had last (this run, or before the game restarted after a match): the server gives
    // it back to the same player for a while, so the players it invited type the same code
    std::string again;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        again = g_last_host_code;
    }
    std::string url = Server() +
                      (host ? "/v1/host?mode=system-link&seats=" + std::to_string(seats) + "&"
                            : "/v1/join/" + UrlEncode(id) + "?") +
                      "name=Player&compat=" + UrlEncode(compat) + "&addr=" + addr +
                      (host && !again.empty() ? "&reopen=" + UrlEncode(again) : "");
    room.signal = std::make_unique<SignalClient>(url, Identity(), Wake);
    room.host = host;
    room.id = id;
    room.opened = Clock::now();
    Status(host ? "Hosting: asking for your game's code" : "Joining a game");
}

// the room's news, its connections' data, and a host's announcement given its room
bool Service(Room& room, const Info& info) {
    while (auto m = room.signal->Next(std::chrono::milliseconds(0))) {
        const std::string type = m->value("type", "");
        if (!room.session) {
            if (type == "error") {
                const std::string reason = m->value("reason", "");
                LOGW("online: the server refused %s: %s", room.host ? "hosting" : "joining", reason.c_str());
                if (!room.host) {
                    std::lock_guard<std::mutex> lock(g_lock);
                    g_refused[room.id] = Clock::now();
                }
                Status(reason == "full" ? "That game is full" : reason == "limit" ? "Too many tries: wait a minute"
                                                                                  : "The server refused: " + reason);
                if (!room.host) {
                    std::lock_guard<std::mutex> lock(g_lock);
                    if (room.id == g_code) g_lookup = reason == "full" || reason == "started" || reason == "closed"
                                                          ? LookupOf(reason) : Lookup::Failed;
                }
                if (reason == "paused" || reason == "update") g_info_stale = true;  // read the switch again
                return false;
            }
            if (type != "hosted" && type != "welcome") continue;
            SessionConfig config;
            config.stunServers = info.stun;
            config.wake = Wake;
            room.session = Session::Create(*room.signal, config, *m);
            room.session->OnData(OnData);
            std::lock_guard<std::mutex> lock(g_lock);
            g_session = room.session;
            g_sent_at = Clock::now();
            if (type == "hosted") {
                const std::string code = m->value("room", "");
                g_host_code = code.size() <= 16 ? code : "";
                if (!g_last_host_code.empty())
                    LOGI("online: hosting; %s", g_host_code == g_last_host_code ? "the same code as last time"
                                                                                : "a new code");
                g_last_host_code = g_host_code;
                Keep(kEnvHosted, g_host_code);
                Keep(kEnvRole, "HOST");
                LOGI("online: hosting; the server gave the game its code");
                // the code itself only for the developers' network log (xnet.cpp), which the local tests read
                if (std::getenv("XBE_NETLOG")) LOGI("online: (XBE_NETLOG) the game's code is %s", g_host_code.c_str());
            }
            continue;
        }
        if (type == "beacon" && m->value("error", "") == "too-soon") room.announced = Clock::now();
        if (!room.session->Handle(*m)) return false;
    }
    if (!room.session) return !room.signal->Closed() && Clock::now() - room.opened < kOpenWithin;
    room.session->Tick();
    for (const std::string& line : room.session->TakeLog()) LOGI("online: %s", line.c_str());
    if (room.signal->Closed()) return false;

    const std::vector<Member> members = room.session->Members();
    size_t open = 0;
    std::vector<Waiting> ready;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_routes.clear();
        g_tags.clear();
        for (const Member& m : members) {
            if (uint32_t a = Parse(m.addr); a && a != g_standin) {
                g_routes[a] = m.id;
                g_tags[m.id] = a;
            }
            if (m.open) open++;
        }
        const auto now = Clock::now();
        for (auto it = g_waiting.begin(); it != g_waiting.end();) {
            if (now - it->at > kWaitFor) {
                it = g_waiting.erase(it);
            } else if (auto r = g_routes.find(it->addr); r != g_routes.end()) {
                ready.push_back(*it);
                it = g_waiting.erase(it);
            } else {
                ++it;
            }
        }
        if (!room.host && now - g_sent_at > kIdleLeave) return false;
    }
    for (Waiting& w : ready) {
        std::string tag;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            if (auto r = g_routes.find(w.addr); r != g_routes.end()) tag = r->second;
        }
        if (!room.session->Send(tag, w.frame.data(), w.frame.size())) {
            std::lock_guard<std::mutex> lock(g_lock);
            if (g_waiting.size() < kMaxWaiting) g_waiting.push_back(std::move(w));  // its connection opens soon
        }
    }
    const std::string players = std::to_string(open) + (open == 1 ? " other player" : " other players");
    Status(room.host ? "Hosting: " + players + " connected" : "In a game: " + players + " connected");

    if (room.host && app::kGame.make_search && app::kGame.answer_search) {
        const auto now = Clock::now();
        // ask the title for its announcement, as a search from the LAN would (it answers by broadcast: Send)
        if (room.search.empty()) room.search = app::kGame.make_search();
        if (now - room.searched >= kAnnounceEvery && !room.search.empty()) {
            room.searched = now;
            // from an address no player has (a stand-in never ends in 0), in case the title passes over its own
            xnet::Inject(app::kGame.games_port, kAsker, app::kGame.games_port, room.search.data(), int(room.search.size()));
        }
        std::vector<uint8_t> announcement;
        uint16_t port = 0;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            if (g_announcement_new && now - room.announced >= kAnnounceEvery) {
                g_announcement_new = false;
                announcement = g_announcement;
                port = g_announcement_port;
            }
        }
        // sent again only when it changed: each costs the server a write
        std::vector<uint8_t> fitted = announcement;
        if (announcement.empty()) {
        } else if (!app::kGame.answer_search(room.search.data(), int(room.search.size()), g_standin, fitted)) {
            LOG_FIRST(5, "online: your game's announcement (%zu bytes) is not in the game's own shape: not given",
                      announcement.size());
        } else if (fitted != room.listed) {
            room.listed = fitted;
            room.announced = now;
            room.signal->Send({{"type", "beacon"}, {"port", port}, {"data", Base64Url(announcement)}});
            LOGI("online: your game's announcement went to its room (%zu bytes)", announcement.size());
        }
        // a host's game that answers no search takes no players (its match is under way): the room takes nobody
        // new until it answers again, so a player with its code hears so at once
        if (room.searched != Clock::time_point{} && now - room.searched >= kAnswerWithin) {
            Clock::time_point announced;
            {
                std::lock_guard<std::mutex> lock(g_lock);
                announced = g_announced_at;
            }
            const char* phase = announced >= room.searched ? "lobby" : "playing";
            if (room.phase != phase) {
                room.phase = phase;
                room.signal->Send({{"type", "state"}, {"phase", phase}});
                LOGI("online: your game %s", room.phase == "lobby" ? "takes players" : "takes no more players");
            }
        }
    }
    return true;
}

void Worker() {
    Room room;
    Info info;
    Clock::time_point host_again{};
    for (;;) {
        bool hosting, left, look_due;
        std::string join, code;
        {
            std::unique_lock<std::mutex> lock(g_lock);
            g_wake.wait_for(lock, std::chrono::milliseconds(room.signal ? 25 : 250));
            hosting = g_hosting;
            left = g_left;
            join = g_join;
            code = g_code;
            const auto now = Clock::now();
            const bool searching = now - g_searched_at < kSearchFor;
            look_due = !code.empty() && now >= g_look_next &&
                       (g_lookup == Lookup::Waiting || (g_lookup == Lookup::Found && searching));
        }
        const bool on = Enabled() && g_direct.load();
        if (g_info_stale.exchange(false)) info.known = false, info.asked = {};
        if (on) AskInfo(info, room.signal != nullptr);
        const bool ready = on && info.ready;
        const bool want_host = ready && hosting;
        const bool want_join = ready && !hosting && !join.empty() && !left;
        if (room.signal && ((room.host && !want_host) || (!room.host && (!want_join || join != room.id))))
            Close(room, nullptr);
        if (!room.signal && want_host && Clock::now() >= host_again) Open(room, true, "");
        else if (!room.signal && want_join) Open(room, false, join);
        if (room.signal) {
            if (!Service(room, info)) {
                if (room.host) host_again = Clock::now() + kHostAgain;
                Close(room, "its connection ended");
                info.known = false;  // the switch may have closed it: asked again before anything opens
                info.asked = {};
            }
        } else if (ready && look_due) {
            Look(code);
        } else if (!ready && !code.empty()) {
            // a lookup the server cannot take: it fails with what the server said, after a moment to answer
            const auto service = ServiceState(g_service.load());
            std::lock_guard<std::mutex> lock(g_lock);
            if (g_code == code && g_lookup == Lookup::Waiting && Clock::now() - g_look_asked >= kServerWithin)
                g_lookup = service == ServiceState::Paused ? Lookup::Paused
                           : service == ServiceState::Update ? Lookup::Update : Lookup::Unreachable;
        }
    }
}

void Start() {
    static std::once_flag once;
    std::call_once(once, [] {
        {
            std::lock_guard<std::recursive_mutex> ui(app::UiLock());
            g_direct = app::Get().online_direct;
        }
        {
            std::lock_guard<std::mutex> lock(g_lock);
            g_standin_text = NewStandIn();
            g_standin = Parse(g_standin_text);
        }
        LOGI("online: this PC is %s in Online Play games", g_standin_text.c_str());
        std::thread(Worker).detach();
    });
}

// the title sent before the player accepted Direct Connection: nothing leaves this PC. The game's own Online Play
// screen asks first (src/game/online_menu.cpp), so this is only a guard
void Ask() {
    LOG_FIRST(3, "online: Direct Connection not accepted yet: nothing is sent");
}

#endif  // XBE_ONLINE

}  // namespace

bool Offered() {
#if XBE_ONLINE
    if (!Compat() || !app::kGame.games_port || Server().empty()) return false;
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());
    return app::Get().online_games;
#else
    return false;
#endif
}

void Choose(bool internet) {
    Keep(kEnvChosen, internet ? "1" : "");
    if (g_chosen.exchange(internet) == internet) return;
    xnet::ClearOnline();
    LOGI("online: %s", internet ? "Online Play: System Link over the internet" : "System Link: this network only");
#if XBE_ONLINE
    if (internet) {
        g_declined = false;
        Enabled();  // its answer kept here, so xnet's receives never wait on the settings' lock for it
        Start();
    }
    Wake();
#endif
}

bool Enabled() {
    if (!g_chosen.load()) return false;
    static std::atomic<int> offered{-1};  // asked once: its settings change only in the setup and settings file
    int o = offered.load();
    if (o < 0) offered = o = Offered() ? 1 : 0;
    return o == 1;
}

#if XBE_ONLINE

uint32_t StandIn() {
    Start();
    std::lock_guard<std::mutex> lock(g_lock);
    return g_standin;
}

void Send(uint16_t src_port, uint32_t address, uint16_t port, const uint8_t* data, int size) {
    if (size <= 0 || size + kHeader > int(kMaxGameMessage)) return;
    Start();
    if (!g_direct.load()) {  // nothing leaves this PC before the warning is answered
        Ask();
        return;
    }
    const bool broadcast = address == INADDR_BROADCAST;
    std::vector<Game> answers;
    std::shared_ptr<Session> session;
    std::string tag;
    uint32_t self;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        self = g_standin;
        if (!broadcast && address != self) {
            if (auto r = g_routes.find(address); r != g_routes.end() && g_session) {
                session = g_session;
                tag = r->second;
                g_sent_at = Clock::now();
            } else if (!g_session && !g_hosting) {
                // the code's game: join it; the datagram waits for its connection
                auto game = std::find_if(g_games.begin(), g_games.end(), [&](const Game& g) { return g.addr == address; });
                auto refused = game != g_games.end() ? g_refused.find(game->id) : g_refused.end();
                if (game == g_games.end() || (refused != g_refused.end() && Clock::now() - refused->second < kRefusedFor))
                    return;
                if (g_join != game->id) {
                    char text[INET_ADDRSTRLEN] = "?";
                    inet_ntop(AF_INET, &address, text, sizeof(text));
                    LOGI("online: joining the game at %s", text);
                }
                g_join = game->id;
                g_left = false;
                g_sent_at = Clock::now();
                if (g_waiting.size() < kMaxWaiting) g_waiting.push_back({address, Frame(src_port, port, data, size), Clock::now()});
                g_wake.notify_all();
                return;
            } else {
                // a member whose connection is not up yet
                if (g_session && g_waiting.size() < kMaxWaiting)
                    g_waiting.push_back({address, Frame(src_port, port, data, size), Clock::now()});
                return;
            }
        } else if (broadcast) {
            session = g_session;
            if (g_hosting && src_port == app::kGame.games_port) {
                // the host's game's announcement (an answer to a search, by broadcast): given its room by the worker
                g_announced_at = Clock::now();
                g_announcement.assign(data, data + size);
                g_announcement_port = port;
                g_announcement_new = true;
                g_wake.notify_all();
            } else if (!g_session && !g_hosting && port == app::kGame.games_port) {
                // a search: answered with the code's game's announcement, fitted to it
                g_searched_at = Clock::now();
                for (const Game& g : g_games)
                    if (g.port == port) answers.push_back(g);
            }
        }
    }
    if (address == self) {
        xnet::Inject(port, self, src_port, data, size);
        return;
    }
    for (Game& g : answers) {
        if (app::kGame.answer_search && app::kGame.answer_search(data, size, g.addr, g.announcement))
            xnet::Inject(port, g.addr, g.port, g.announcement.data(), int(g.announcement.size()));
        else
            LOG_FIRST(5, "online: the code's announcement (%zu bytes) does not answer the title's search (%d bytes)",
                      g.announcement.size(), size);
    }
    if (!session) return;
    const std::vector<std::byte> frame = Frame(src_port, port, data, size);
    if (broadcast) session->Broadcast(frame.data(), frame.size());
    else if (!session->Send(tag, frame.data(), frame.size())) {
        std::lock_guard<std::mutex> lock(g_lock);
        if (g_waiting.size() < kMaxWaiting) g_waiting.push_back({address, frame, Clock::now()});
    }
}

void Hosting(bool on) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_hosting = on;
    if (!on) g_announcement_new = false;
    g_wake.notify_all();
}

void Left() {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_join.empty()) return;
    g_left = true;
    g_wake.notify_all();
}

std::string HostCode() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_host_code;
}

bool HostingNow() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_hosting;
}

void LookUp(const std::string& code) {
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const auto now = Clock::now();
        g_code = code;
        g_games.clear();
        g_lookup = code.empty() ? Lookup::None : Lookup::Waiting;
        g_look_tries = 0;
        g_look_next = g_look_asked = now;
        if (!code.empty()) g_refused.erase(code);  // typed again: tried again at once
    }
    if (!code.empty()) {
        Keep(kEnvCode, code);
        Keep(kEnvRole, "JOIN");
    }
    if (!code.empty()) Start();
    g_wake.notify_all();
}

Lookup LookupState() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_lookup;
}

#else

uint32_t StandIn() { return 0; }
void Send(uint16_t, uint32_t, uint16_t, const uint8_t*, int) {}
// mechassault-recomp patch (j, 2026-12-18): without Online Play this PC's System Link hosting is still known (LAN /
// Virtual LAN's return to the lobby after a match tells host from player by it: src/game/online_menu.cpp)
std::atomic<bool> g_lan_hosting{false};
void Hosting(bool on) { g_lan_hosting = on; }
void Left() {}
std::string HostCode() { return {}; }
bool HostingNow() { return g_lan_hosting.load(); }
void LookUp(const std::string&) {}
Lookup LookupState() { return Lookup::None; }

#endif  // XBE_ONLINE

bool Resumed(std::string& code, bool& host) {
    host = false;
    static std::atomic<bool> taken{false};
    if (taken.exchange(true)) return false;
    if (!app::Relaunched() || Kept(kEnvChosen) != "1") return false;  // mechassault-recomp patch: Linux too
    code = Kept(kEnvCode);
    host = Kept(kEnvRole) == "HOST";
#if XBE_ONLINE
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_last_host_code = Kept(kEnvHosted);
    }
#endif
    LOGI("online: the game restarted out of Online Play: back to its screen");
    return true;
}

bool HostAway() { return false; }
bool HostLost() { return false; }
void Goodbye() {}
void HandOver() {}
bool CanRemove() { return false; }
bool Remove(uint32_t, const std::string&, bool) { return false; }
bool WasRemoved() { return false; }

int Asking() { return g_asking.load(); }

ServiceState ServerState() { return ServiceState(g_service.load()); }

void KeepForRestart(const char* name, const std::string& value) { Keep(name, value); }
bool Relaunched() { return app::Relaunched(); }  // mechassault-recomp patch: Linux too
std::string KeptFromRestart(const char* name) {
    // any short printable text (a LAN game's row), unlike Kept's codes
#ifdef _WIN32
    char buf[64] = {};
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    std::string v = n > 0 && n < sizeof(buf) ? std::string(buf, n) : std::string();
#else
    const char* e = std::getenv(name);
    std::string v = e && std::strlen(e) < 64 ? e : "";
#endif
    for (char c : v)
        if (c < 32 || c > 126) return {};
    return v;
}
bool DirectAccepted() {
    if (g_direct.load()) return true;
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());  // before Start has read it
    return app::Get().online_direct;
}

void AcceptDirect() {
    {
        std::lock_guard<std::recursive_mutex> ui(app::UiLock());
        app::Get().online_direct = true;
        app::Save();
    }
    g_direct = true;
    g_declined = false;
    LOGI("online: Direct Connection accepted");
#if XBE_ONLINE
    Wake();
#endif
}

void NotNow() {
    if (!g_asking.exchange(0)) return;
    g_declined = true;
    LOGI("online: Direct Connection not now: Online Play makes no connections");
}

void MenuRows() {
    if (!Offered()) return;
    app::Settings& s = app::Get();  // the menu holds UiLock
    app::Heading("Online Play");
    if (g_asking.load()) {
        app::Note(kWarning);
        app::Row("Direct Connection");
        if (app::Button("##online-yes", "I understand, connect me")) {
            s.online_direct = true;
            g_direct = true;
            g_asking = 0;
            app::Save();
            LOGI("online: Direct Connection accepted");
            if (app::MenuOpen()) app::ToggleMenu();
        }
        app::Hint("Online Play then connects you to the players of the games you host or join. You can turn this off "
                  "here at any time.");
        app::Row("");
        if (app::Button("##online-no", "Not now")) {
            NotNow();
            if (app::MenuOpen()) app::ToggleMenu();
        }
        app::Hint("Online Play makes no connections. Your games stay on this network through LAN / Virtual LAN.");
        return;
    }
    app::Row("Direct Connection");
    if (app::Toggle("##online-direct", s.online_direct)) {
        g_direct = s.online_direct;
        app::Save();
    }
    app::Hint("On: Online Play connects you straight to the players of each game you host or join, and they can see "
              "your IP address (you can see theirs). Off: Online Play makes no connections.");
#if XBE_ONLINE
    std::string status;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        status = g_status;
    }
    app::Note(status.c_str());
#endif
}

}  // namespace online
#endif  // !XBE_RELAY
