// mechassault-recomp patch: the game list client (online.h). One background thread talks to the list service over
// HTTPS (WinHTTP) and opens the host's ports on the router (the Windows UPnP NAT API), so the game's threads never
// wait on the network: a host checks in every kBeatMs while it hosts and is taken off when it stops; a search fetches
// the list at most every kListMs while the game keeps searching, and looks up the join box's code; a host's check-in
// answers with its join code and the PCs searching, which its game's announcements also go to. Every request carries
// how this PC's router maps its game's ports (xnet.cpp's STUN requests from them), for hole punching.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifdef _WIN32
#include <winhttp.h>
#include <natupnp.h>
#include <oleauto.h>
#else
// mechassault-recomp patch (native Linux build): the list service through curl (SteamOS and desktops have it), no
// router ports (no UPnP client here: hole punching, or a host outside the LAN forwards its ports by hand)
#include <stdio.h>
#include <sys/wait.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#include "app/app.h"
#include "core/log.h"
#include "xdk/online.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "oleaut32.lib")

namespace online {
namespace {

// the public list service (tools/lobby/README.md); Settings::lobby_url replaces it, empty here until it is deployed
constexpr const char* kDefaultLobby = "";
constexpr const char* kGame = "ma1pc";
// games of other versions are not listed to each other; 2: join codes and router mappings (hole punching)
constexpr const char* kVersion = "2";
constexpr int kBeatMs = 5000;
constexpr int kListMs = 4000;
constexpr int kSearchMs = 6000;   // a search counts as going on this long after its last broadcast
constexpr int kRouterMs = 60000;  // the router's ports close this long after the last hosting or searching
constexpr int kMappingWaitMs = 2000;  // a new host waits this long for its router's mapping before it is listed
constexpr size_t kMaxPunch = 32;
constexpr const char* kCodeLetters = "ACDEFHJKMNPQRTVWXY3479";  // as tools/lobby/worker.js
// public STUN servers, asked from the game's own ports (two: a router that maps a port differently for each shows
// itself as one hole punching can't get through)
constexpr const char* kStun[2][2] = {{"stun.l.google.com", "19302"}, {"stun.cloudflare.com", "3478"}};

using Clock = std::chrono::steady_clock;

std::mutex g_lock;  // never held while taking app::UiLock (the F1 menu calls in here with it held)
std::condition_variable g_wake;
bool g_started = false;
// wanted state, set by the game's threads
bool g_hosting = false;
uint32_t g_local = 0;
uint16_t g_port = 0, g_search_port = 0;
std::vector<uint16_t> g_ports;
Clock::time_point g_searched{};
// what the thread has done
std::vector<Peer> g_hosts, g_searchers;
std::string g_listed;  // the addr this PC is listed under, empty when it is not
std::atomic<uint32_t> g_public{0};
std::string g_code;  // the join code the service gave this PC's game, kept to ask for again when it lists anew
// the join box's code: the one last looked up, its game (address 0 when not found) and a line on it
std::string g_join_code;
Peer g_join;
std::string g_join_status;
// hole punching: the STUN servers, and what each saw of the game's ports: local -> public address and port
Peer g_stun[2];
std::map<uint16_t, std::pair<uint32_t, uint16_t>> g_mapped[2];
bool g_symmetric = false;

std::string Ip(uint32_t a) {
    char s[32];
    std::snprintf(s, sizeof(s), "%u.%u.%u.%u", a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
    return s;
}

std::string Url() {
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());
    const std::string& u = app::Get().lobby_url;
    return u.empty() ? kDefaultLobby : u;
}

// the join box's text, trimmed and upper case when it is a code; empty otherwise
std::string JoinCode() {
    std::string text;
    {
        std::lock_guard<std::recursive_mutex> ui(app::UiLock());
        text = app::Get().join_ip;
    }
    text.erase(0, text.find_first_not_of(" \t"));
    text.erase(text.find_last_not_of(" \t") + 1);
    for (char& c : text) c = char(std::toupper(static_cast<unsigned char>(c)));
    return IsCode(text) ? text : std::string();
}

bool LocalLobby(const std::string& url) { return url.find("://127.") != std::string::npos; }

#ifndef _WIN32
// one request through curl; the body, or empty on any failure (logged once in a while); status is 200, 404 (curl's
// -f folds every HTTP error into one exit code, 22, taken here as no such thing) or 0 when the service wasn't reached
std::string Request(const std::string& url, const char* method, const std::string& path, int* status = nullptr) {
    if (status) *status = 0;
    std::string full = url + path;
    for (char c : full)  // the address goes into a shell command: only what a URL needs
        if (!std::isalnum(static_cast<unsigned char>(c)) && !std::strchr(":/.-_~?&=%+,@", c)) return {};
    std::string cmd = std::string("curl -s -f -m 5 -A MechAssault-PC/1 -X ") + method + " '" + full + "' 2>/dev/null";
    std::string body;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), p)) > 0) body.append(buf, n);
        int code = pclose(p);
        if (code != 0) {
            LOG_FIRST(20, "online: %s %s failed (curl %d)", method, full.c_str(), code);
            body.clear();
            if (status && WIFEXITED(code) && WEXITSTATUS(code) == 22) *status = 404;
        } else if (status) {
            *status = 200;
        }
    }
    return body;
}
#else
// one request; the body, or empty on any failure (logged once in a while); status is the HTTP status, 0 when the
// service wasn't reached
std::string Request(const std::string& url, const char* method, const std::string& path, int* status = nullptr) {
    if (status) *status = 0;
    std::wstring full(url.begin(), url.end());
    full += std::wstring(path.begin(), path.end());
    URL_COMPONENTS c{sizeof(c)};
    wchar_t host[256] = {}, rest[1024] = {};
    c.lpszHostName = host;
    c.dwHostNameLength = 256;
    c.lpszUrlPath = rest;
    c.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(full.c_str(), 0, 0, &c)) return {};
    std::string body;
    HINTERNET s = WinHttpOpen(L"MechAssault-PC/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    HINTERNET h = s ? WinHttpConnect(s, host, c.nPort, 0) : nullptr;
    std::wstring verb(method, method + std::strlen(method));
    HINTERNET r = h ? WinHttpOpenRequest(h, verb.c_str(), rest, nullptr, nullptr, nullptr,
                                         c.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : nullptr;
    if (s) WinHttpSetTimeouts(s, 5000, 5000, 5000, 5000);
    DWORD code = 0, size = sizeof(code);
    if (r && WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr) &&
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr)) {
        char buf[4096];
        DWORD n = 0;
        while (WinHttpReadData(r, buf, sizeof(buf), &n) && n) body.append(buf, n);
        if (status) *status = int(code);
        if (code != 200) {
            if (code != 404) LOG_FIRST(20, "online: %s %s: %lu %s", method, path.c_str(), code, body.c_str());
            body.clear();
        }
    } else {
        LOG_FIRST(20, "online: %s %s%s failed (%lu)", method, url.c_str(), path.c_str(), GetLastError());
    }
    if (r) WinHttpCloseHandle(r);
    if (h) WinHttpCloseHandle(h);
    if (s) WinHttpCloseHandle(s);
    return body;
}
#endif

// "1.2.3.4" (or "1.2.3.4:5") into a network order address and port
bool Parse(const std::string& text, Peer& p) {
    unsigned b[4], port = 0;
    int n = std::sscanf(text.c_str(), "%u.%u.%u.%u:%u", &b[0], &b[1], &b[2], &b[3], &port);
    if (n < 4 || b[0] > 255 || b[1] > 255 || b[2] > 255 || b[3] > 255 || port > 65535) return false;
    p.address = b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24;
    p.port = htons(uint16_t(port));
    return true;
}

// "21000:51234,21001:51235" into network order pairs; whatever does not parse is left out
void ParseMaps(const std::string& text, Peer& p) {
    std::istringstream in(text);
    std::string pair;
    while (std::getline(in, pair, ',')) {
        unsigned l = 0, pub = 0;
        if (std::sscanf(pair.c_str(), "%u:%u", &l, &pub) == 2 && l && l < 65536 && pub && pub < 65536)
            p.maps.push_back({htons(uint16_t(l)), htons(uint16_t(pub))});
    }
}

// the service's answer, a line at a time: its word, its value and, for a PC, the PC (address, port and mapping)
struct Line {
    std::string word, value;
    Peer peer;
    bool is_peer = false;
};
std::vector<Line> Lines(const std::string& body) {
    std::vector<Line> out;
    std::istringstream in(body);
    std::string text;
    while (std::getline(in, text)) {
        std::istringstream words(text);
        Line l;
        std::string maps;
        if (!(words >> l.word >> l.value)) continue;
        words >> maps;
        l.is_peer = Parse(l.value, l.peer) && l.value.find(':') != std::string::npos;
        if (l.is_peer) ParseMaps(maps, l.peer);
        out.push_back(std::move(l));
    }
    return out;
}

// "you 1.2.3.4" or "ok 1.2.3.4": this PC's public IPv4 address, when the service saw one
void NotePublic(const std::string& word) {
    Peer p{};
    if (!Parse(word, p)) return;
    if (g_public.exchange(p.address) != p.address) LOGI("online: this PC is %s on the internet", Ip(p.address).c_str());
}

// this PC's public IPv4 address from a public STUN server (RFC 5389 binding request), for when the list service saw
// it over IPv6; 0 when none answers
uint32_t Stun() {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(kStun[0][0], kStun[0][1], &hints, &res) != 0 || !res) return 0;
    sockaddr_in server = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;
#ifdef _WIN32
    DWORD timeout = 2000;
#else
    timeval timeout{2, 0};  // mechassault-recomp patch (native Linux build): POSIX takes a timeval
#endif
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), int(sizeof(timeout)));
    uint8_t req[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};  // binding request, magic cookie
    for (int i = 8; i < 20; i++) req[i] = uint8_t(std::rand());
    uint32_t found = 0;
    for (int attempt = 0; attempt < 3 && !found; attempt++) {
        ::sendto(s, reinterpret_cast<const char*>(req), sizeof(req), 0, reinterpret_cast<sockaddr*>(&server), sizeof(server));
        uint8_t buf[512];
        int n = ::recv(s, reinterpret_cast<char*>(buf), sizeof(buf), 0);
        if (n < 20 || buf[0] != 0x01 || buf[1] != 0x01 || std::memcmp(buf + 4, req + 4, 16) != 0) continue;
        for (int at = 20; at + 4 <= n;) {
            int type = buf[at] << 8 | buf[at + 1], len = buf[at + 2] << 8 | buf[at + 3];
            if (at + 4 + len > n) break;
            const uint8_t* v = buf + at + 4;
            if ((type == 0x0020 || type == 0x0001) && len >= 8 && v[1] == 0x01) {  // (XOR-)MAPPED-ADDRESS, IPv4
                uint8_t ip[4] = {v[4], v[5], v[6], v[7]};
                if (type == 0x0020)
                    for (int i = 0; i < 4; i++) ip[i] ^= req[4 + i];
                found = ip[0] | ip[1] << 8 | ip[2] << 16 | uint32_t(ip[3]) << 24;
                if (type == 0x0020) break;
            }
            at += 4 + ((len + 3) & ~3);
        }
    }
    ::closesocket(s);
    return found;
}

// the STUN servers' addresses, looked up again a minute later when a lookup failed
void ResolveStun() {
    static Clock::time_point tried{};
    static bool done = false;
    if (done || Clock::now() - tried < std::chrono::minutes(1)) return;
    tried = Clock::now();
    Peer found[2];
    for (int i = 0; i < 2; i++) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(kStun[i][0], kStun[i][1], &hints, &res) == 0 && res) {
            const auto* a = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
            found[i].address = a->sin_addr.s_addr;
            found[i].port = a->sin_port;
            freeaddrinfo(res);
        }
    }
    std::lock_guard<std::mutex> lock(g_lock);
    for (int i = 0; i < 2; i++) g_stun[i] = found[i];
    done = found[0].address && found[1].address;
}

// with g_lock held: the public port the router maps the game's port to (network order), 0 when no STUN answer came
uint16_t MappedPort(uint16_t local) {
    for (const auto& m : g_mapped)
        if (auto it = m.find(local); it != m.end()) return it->second.second;
    return 0;
}

// with g_lock held: "local:public,..." for the game's ports whose mapping is known (each its own when the list service
// is on this PC: the copies there reach each other on loopback); the service takes four
std::string MapsText(const std::vector<uint16_t>& ports, bool identity) {
    std::string out;
    int n = 0;
    for (uint16_t p : ports) {
        uint16_t pub = identity ? p : MappedPort(p);
        if (!pub || n == 4) continue;
        if (n++) out += ',';
        out += std::to_string(ntohs(p)) + ":" + std::to_string(ntohs(pub));
    }
    return out;
}

// the router's ports for the host's game, opened or closed (UPnP); the router keeps them until they are closed
void RouterPorts(const std::vector<uint16_t>& ports, uint32_t local, bool open) {
    if (ports.empty()) return;
#ifndef _WIN32
    (void)local;
    if (open) LOGI("online: no UPnP on Linux; players outside your network reach your games through hole punching, "
                   "or if UDP %u and up are forwarded to this PC", ntohs(ports.front()));
    return;
#else
    IUPnPNAT* nat = nullptr;
    IStaticPortMappingCollection* maps = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(UPnPNAT), nullptr, CLSCTX_ALL, __uuidof(IUPnPNAT), reinterpret_cast<void**>(&nat))) ||
        FAILED(nat->get_StaticPortMappingCollection(&maps)) || !maps) {
        if (open) LOGI("online: no UPnP router found; players outside your network reach your games through hole "
                       "punching, or if UDP %u and up are forwarded to this PC", ntohs(ports.front()));
        if (nat) nat->Release();
        return;
    }
    std::string ip = Ip(local);
    std::wstring me(ip.begin(), ip.end());
    BSTR proto = SysAllocString(L"UDP"), client = SysAllocString(me.c_str()), name = SysAllocString(L"MechAssault PC");
    for (uint16_t p : ports) {
        long port = ntohs(p);
        if (open) {
            IStaticPortMapping* m = nullptr;
            HRESULT hr = maps->Add(port, proto, port, client, VARIANT_TRUE, name, &m);
            if (m) m->Release();
            LOGI("online: router port UDP %ld to %s: %s", port, Ip(local).c_str(), SUCCEEDED(hr) ? "open" : "refused");
        } else {
            maps->Remove(port, proto);
        }
    }
    SysFreeString(proto);
    SysFreeString(client);
    SysFreeString(name);
    maps->Release();
    nat->Release();
#endif
}

void Thread() {
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    Clock::time_point beat{}, listed{}, asked{}, active_at{}, joined{}, hosting_since{};
    std::vector<uint16_t> opened;
    uint32_t opened_for = 0;
    bool was_hosting = false;
    std::string listed_maps, looked_up;
    std::unique_lock<std::mutex> lock(g_lock);
    for (;;) {
        g_wake.wait_for(lock, std::chrono::milliseconds(500));
        lock.unlock();
        const bool enabled = Enabled();  // takes the UI's lock: not with g_lock held
        const std::string url = Url(), join = JoinCode();
        lock.lock();
        auto now = Clock::now();
        bool hosting = g_hosting && enabled;
        bool searching = now - g_searched < std::chrono::milliseconds(kSearchMs) && enabled;
        uint32_t local = g_local;
        uint16_t port = g_port, search_port = g_search_port;
        std::vector<uint16_t> ports = g_ports;
        std::string code = g_code;
        const bool local_lobby = LocalLobby(url);
        const std::string maps = MapsText(ports, local_lobby);
        const bool mapped = local_lobby || MappedPort(port);
        // where this PC's game port p is reached from the internet: its public address and the port its router maps
        auto at = [&](uint32_t address, uint16_t p) {
            uint16_t pub = local_lobby ? 0 : MappedPort(p);
            return address ? Ip(address) + ":" + std::to_string(ntohs(pub ? pub : p)) : std::string();
        };
        lock.unlock();
        if (hosting && !was_hosting) hosting_since = now;
        was_hosting = hosting;
        if (hosting || searching) {
            active_at = now;
            ResolveStun();
        }
        // the router first, so this PC answers by the time anyone finds it: a host's announcements and a searcher's
        // replies both come back to the game's own ports
        if ((hosting || searching) && !local_lobby) {
            std::vector<uint16_t> more;
            for (uint16_t p : ports)
                if (std::find(opened.begin(), opened.end(), p) == opened.end()) more.push_back(p);
            RouterPorts(more, local, true);
            opened.insert(opened.end(), more.begin(), more.end());
            opened_for = local;
        } else if (!opened.empty() && now - active_at > std::chrono::milliseconds(kRouterMs)) {
            RouterPorts(opened, opened_for, false);
            opened.clear();
        }
        std::string listed_as;
        {
            std::lock_guard<std::mutex> l(g_lock);
            listed_as = g_listed;
        }
        // this PC's public address, which hosting lists and every XNADDR carries (xnet.cpp OwnXnAddr): from the list
        // service's answers, the game's own STUN requests, or a STUN server here when the service saw this PC over
        // IPv6; asked again a beat later
        if ((hosting || searching || !join.empty()) && !local_lobby && !g_public.load() &&
            now - asked > std::chrono::milliseconds(kBeatMs)) {
            asked = now;
            std::string body = Request(url, "GET", std::string("/v1/list?game=") + kGame + "&ver=" + kVersion);
            if (body.rfind("you ", 0) == 0) NotePublic(body.substr(4, body.find('\n') - 4));
            if (!g_public.load())
                if (uint32_t a = Stun()) NotePublic(Ip(a));
        }
        const uint32_t address = local_lobby ? local : g_public.load();
        const std::string addr = at(address, port);
        const std::string with_maps = maps.empty() ? "" : "&maps=" + maps;
        // off the list first when the address changed, so the new listing keeps the code
        if (!listed_as.empty() && (!hosting || addr != listed_as)) {
            Request(url, "POST", std::string("/v1/unhost?game=") + kGame + "&ver=" + kVersion + "&addr=" + listed_as);
            LOGI("online: your game %s is no longer listed", listed_as.c_str());
            listed_as.clear();
        }
        std::vector<Peer> searchers;
        bool beat_done = false;
        // listed once the router's mapping of its port is known (or it did not come), so it is listed where it is
        // reached; again when the mapping of a port changes
        const bool ready = mapped || now - hosting_since > std::chrono::milliseconds(kMappingWaitMs);
        if (hosting && address && ready &&
            (addr != listed_as || maps != listed_maps || now - beat > std::chrono::milliseconds(kBeatMs))) {
            std::string body = Request(url, "POST", std::string("/v1/host?game=") + kGame + "&ver=" + kVersion +
                                                        "&addr=" + addr + with_maps +
                                                        (code.empty() ? "" : "&code=" + code));
            beat = now;
            for (const Line& l : Lines(body)) {
                if (l.word == "ok") {
                    if (addr != listed_as) LOGI("online: your game is listed as %s %s", addr.c_str(), maps.c_str());
                    listed_as = addr;
                    listed_maps = maps;
                } else if (l.word == "code" && IsCode(l.value)) {
                    if (l.value != code) LOGI("online: your game's join code is %s", l.value.c_str());
                    code = l.value;
                } else if (l.word == "searcher" && l.is_peer) {
                    searchers.push_back(l.peer);
                }
            }
            beat_done = true;
        }
        const std::string me = search_port ? at(address, search_port) : "";
        const std::string searching_as = me.empty() ? "" : "&addr=" + me + with_maps;
        std::vector<Peer> hosts;
        bool got = false;
        if (searching && !hosting && now - listed > std::chrono::milliseconds(kListMs)) {
            listed = now;
            std::string body =
                Request(url, "GET", std::string("/v1/list?game=") + kGame + "&ver=" + kVersion + searching_as);
            for (const Line& l : Lines(body)) {
                if (l.word == "you") NotePublic(l.value);
                else if (l.word == "host" && l.is_peer && l.value != listed_as) hosts.push_back(l.peer);
            }
            got = true;
        }
        // the join box's code: looked up as it changes, then again with every list while searching (which lists this
        // PC as searching, so the host sends to it)
        bool join_done = false;
        Peer join_host{};
        std::string join_status;
        if (join != looked_up && join.empty()) join_done = true;
        if (!join.empty() && !hosting &&
            (join != looked_up || (searching && now - joined > std::chrono::milliseconds(kListMs)))) {
            joined = now;
            int status = 0;
            std::string body = Request(url, "GET", std::string("/v1/join?game=") + kGame + "&ver=" + kVersion +
                                                       "&code=" + join + (searching ? searching_as : ""),
                                       &status);
            for (const Line& l : Lines(body)) {
                if (l.word == "you") NotePublic(l.value);
                else if (l.word == "host" && l.is_peer) join_host = l.peer;
            }
            if (join_host.address)
                join_status = "Found the game with code " + join + ": search in Multiplayer > System Link";
            else if (status == 404)
                join_status = "No game has the code " + join + " right now";
            else
                join_status = "Can't reach the online game list";
            if (join != looked_up || !join_host.address)
                LOGI("online: join code %s: %s", join.c_str(),
                     join_host.address ? (Ip(join_host.address) + ":" + std::to_string(ntohs(join_host.port))).c_str()
                                       : join_status.c_str());
            looked_up = join;
            join_done = true;
        }
        if (join.empty()) looked_up.clear();
        lock.lock();
        g_listed = listed_as;
        g_code = code;
        if (got) {
            if (hosts.size() != g_hosts.size()) LOGI("online: %zu games listed", hosts.size());
            g_hosts = hosts;
        }
        if (beat_done) {
            if (searchers.size() != g_searchers.size()) LOGI("online: %zu players searching", searchers.size());
            g_searchers = searchers;
        }
        if (!hosting) g_searchers.clear();
        if (join_done) {
            g_join_code = join;
            g_join = join_host;
            g_join_status = join_status;
        }
    }
}

void Start() {
    if (g_started) return;
    g_started = true;
    std::thread(Thread).detach();
}

}  // namespace

bool Enabled() {
    if (Url().empty()) return false;
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());
    return app::Get().online_games;
}

void Ports(uint32_t local, const std::vector<uint16_t>& ports) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_local = local;
    g_ports = ports;
}

void Hosting(bool on, uint16_t port) {
    if (on && !Enabled()) return;
    std::lock_guard<std::mutex> lock(g_lock);
    if (on == g_hosting && (!on || port == g_port)) return;
    g_hosting = on;
    if (on) g_port = port;
    Start();
    g_wake.notify_all();
}

std::vector<Peer> Hosts(uint16_t port) {
    if (!Enabled()) return {};
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_hosting) return {};
    bool fresh = Clock::now() - g_searched > std::chrono::milliseconds(kSearchMs);
    g_searched = Clock::now();
    g_search_port = port;
    Start();
    if (fresh) g_wake.notify_all();
    return g_hosts;
}

std::vector<Peer> Searchers() {
    if (!Enabled()) return {};
    std::lock_guard<std::mutex> lock(g_lock);
    return g_hosting ? g_searchers : std::vector<Peer>{};
}

uint32_t PublicAddress() { return g_public.load(); }

void Prepare() {
    if (!Enabled()) return;
    std::lock_guard<std::mutex> lock(g_lock);
    g_searched = Clock::now();
    Start();
    g_wake.notify_all();
}

bool Active() {
    if (!Enabled()) return false;
    std::lock_guard<std::mutex> lock(g_lock);
    return g_hosting || Clock::now() - g_searched < std::chrono::milliseconds(kSearchMs);
}

bool StunServer(int i, Peer& server) {
    if (i < 0 || i > 1) return false;
    std::lock_guard<std::mutex> lock(g_lock);
    server = g_stun[i];
    return server.address != 0;
}

void NoteMapping(uint16_t local, uint32_t address, uint16_t port, int server) {
    if (server < 0 || server > 1 || !address) return;
    std::lock_guard<std::mutex> lock(g_lock);
    auto& seen = g_mapped[server][local];
    if (seen.first == address && seen.second == port) return;
    seen = {address, port};
    LOGI("online: the router maps UDP %u to %s:%u (STUN %s)", ntohs(local), Ip(address).c_str(), ntohs(port),
         kStun[server][0]);
    if (!g_public.load()) NotePublic(Ip(address));
    // the other server saw another port for the same one: the router gives each destination its own port, so the
    // mapping a PC lists is not the one another PC would reach; a forwarded port (UPnP) or a virtual LAN still works
    auto& other = g_mapped[1 - server];
    if (auto it = other.find(local); it != other.end() && it->second.second != port && !g_symmetric) {
        g_symmetric = true;
        LOGW("online: your router gives each destination its own port (UDP %u went out as %u and %u): players outside "
             "your network reach your games only through UPnP or a forwarded port", ntohs(local), ntohs(port),
             ntohs(it->second.second));
    }
}

std::vector<Peer> PunchTargets() {
    if (!Enabled()) return {};
    std::lock_guard<std::mutex> lock(g_lock);
    std::vector<Peer> out;
    if (g_hosting) {
        out = g_searchers;
    } else if (Clock::now() - g_searched < std::chrono::milliseconds(kSearchMs)) {
        if (g_join.address) out.push_back(g_join);
        out.insert(out.end(), g_hosts.begin(), g_hosts.end());
    }
    if (out.size() > kMaxPunch) out.resize(kMaxPunch);
    return out;
}

bool IsCode(const std::string& text) {
    if (text.size() != 4) return false;
    for (char c : text)
        if (!std::strchr(kCodeLetters, std::toupper(static_cast<unsigned char>(c)))) return false;
    return true;
}

std::string HostCode() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_hosting && !g_listed.empty() ? g_code : std::string();
}

Peer JoinHost() {
    const std::string join = JoinCode();
    if (join.empty()) return {};
    std::lock_guard<std::mutex> lock(g_lock);
    return join == g_join_code ? g_join : Peer{};
}

std::string JoinStatus() {
    const std::string join = JoinCode();
    if (join.empty()) return {};
    if (Url().empty()) return "Join codes need the online game list, which this build doesn't have yet";
    if (!Enabled()) return "Join codes need Online games, which are off (the setup screen, or online_games in settings.toml)";
    std::lock_guard<std::mutex> lock(g_lock);
    Start();
    if (join != g_join_code) return "Looking up " + join + "...";
    return g_join_status;
}

}  // namespace online
