// System link on host Winsock. The game reaches the network only through the XNet winsock thunks, replaced
// here. The title's XNet object stays null, so the XNet calls not replaced (Live QoS and the like) fail with
// WSANOTINITIALISED on their own, and the XOnline calls with XONLINE_E_NOT_INITIALIZED.
// Addresses: an XNADDR's ina is the peer's real IPv4, so secure addresses map to IPs one to one.
// With --instance N the game binds 127.0.0.N and a broadcast goes to the other loopback instances.
// Join IP (a host past the LAN): the system link search's broadcasts also go to that address, and the host's
// broadcasts (a LAN discovery may answer every search with one, to 255.255.255.255) go to the public addresses
// that have reached it. With one peer (co-op) a LAN address in an XNADDR, which only means something on its
// owner's LAN, stands for the peer's public one: the join address on the client, the address its packets come
// from on the host. Ports a NAT rewrote are answered on the port the peer's packets came from.
// mechassault-recomp patch: hole punching (online.h). While this PC hosts or searches online, each port the game bound
// asks two public STUN servers how the router maps it, and the list service passes that mapping on; both PCs then
// send small punch datagrams from every game port to the other's mapped ports, so each router has seen this PC's
// packets go out to the other and lets the other's in. The game never sees STUN answers or punches (Control).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>

#include "app/app.h"
#include "xdk/hle.h"
#include "xdk/online.h"  // mechassault-recomp patch

using kernel::HostPtr;
using kernel::R32;
using kernel::W32;

namespace {

// XNADDR: ina, inaOnline, wPortOnline, abEnet[6], abOnline[20]
constexpr uint32_t kXnAddrSize = 0x24;
constexpr uint32_t kXnAddrOnline = 0x04;
constexpr uint32_t kXnAddrEnet = 0x0A;
// WSAOVERLAPPED: Internal, InternalHigh, Offset, OffsetHigh, hEvent
constexpr uint32_t kOvlStatus = 0x00;
constexpr uint32_t kOvlBytes = 0x04;
constexpr uint32_t kOvlEvent = 0x10;
constexpr uint32_t kOvlPending = 0x103;
// XNDNS: iStatus, cina, aina[8]
constexpr uint32_t kXnDnsSize = 0x28;
// fd_set: fd_count, fd_array[64]
constexpr uint32_t kFdSetMax = 64;

constexpr uint32_t kSocketError = 0xFFFFFFFF;
constexpr uint32_t kLinkUp = 0x01 | 0x02 | 0x08;          // active, 100 Mbps, full duplex
constexpr uint32_t kXnAddrEthernet = 0x02 | 0x04;         // ethernet, static address
constexpr DWORD kUdpConnReset = 0x9800000C;  // SIO_UDP_CONNRESET: off, or a send to a closed port fails the next recv
constexpr int kLoopbackInstances = 8;

struct Socket {
    SOCKET s = INVALID_SOCKET;
    bool udp = false;
    bool nonblocking = false;  // the guest's FIONBIO; the host socket is always nonblocking
    uint16_t port = 0;         // bound, network order
    // mechassault-recomp patch: the address it was bound to and the options set on it, to make it again (Rebind)
    sockaddr_in bound{};
    std::vector<std::pair<std::pair<int, int>, std::string>> options;
};

struct Span {
    uint32_t ptr, len;
};

// the byte count and flags pointers are only written when the call completes at once, as in Winsock:
// a title may pass its flags on the stack
struct PendingRecv {
    uint32_t sock, ovl, from, fromlen;
    std::vector<Span> spans;  // copied: the title's WSABUF array may live on its stack
};

std::mutex g_lock;
std::unordered_map<uint32_t, Socket> g_sockets;
uint32_t g_next_socket = 0x100;
std::vector<PendingRecv> g_pending;

std::once_flag g_init;
int g_instance = 0;
uint32_t g_local = 0;  // network order
uint32_t g_bcast = 0;  // mechassault-recomp patch: the chosen adapter's subnet broadcast, 0 automatic
std::array<uint8_t, 8> g_kid{};
std::array<uint8_t, 8> g_hosted{};  // mechassault-recomp patch: the key of the session this PC hosts (XNetCreateKey)
bool g_hosting = false;
std::unordered_map<uint32_t, std::array<uint8_t, kXnAddrSize>> g_peers;

thread_local uint32_t t_error = 0;

std::atomic<uint32_t> g_remote{0};  // the last public address a packet came from
std::mutex g_nat_lock;
std::unordered_map<uint64_t, uint16_t> g_nat;  // (peer address, our port) -> the port its packets come from
std::vector<uint32_t> g_public;                // public addresses packets came from, the latest last
constexpr size_t kMaxPublic = 8;

std::string Ip(uint32_t a) {
    char s[32];
    std::snprintf(s, sizeof(s), "%u.%u.%u.%u", a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
    return s;
}
std::string Addr(const sockaddr_in& a) { return Ip(a.sin_addr.s_addr) + ":" + std::to_string(ntohs(a.sin_port)); }

bool Private(uint32_t a) {
    uint8_t b0 = a & 0xFF, b1 = (a >> 8) & 0xFF;
    return b0 == 10 || b0 == 127 || (b0 == 172 && (b1 & 0xF0) == 16) || (b0 == 192 && b1 == 168) ||
           (b0 == 169 && b1 == 254);
}

uint64_t NatKey(uint32_t address, uint16_t port) { return uint64_t(address) << 16 | port; }

// mechassault-recomp patch (j, 2026-12-03): Linux keeps ports below 1024 for root (Proton and the native build alike),
// and MechAssault's System Link uses UDP 1000 and 1001. Every port below 1024 the game binds is kPortShift higher on
// the host (1000 -> 21000), on every platform so all new copies agree; the game still sees its own numbers. A
// datagram to such a port goes to the shifted port and to the old one, so copies from before the change (v0.6.3)
// still hear new ones; a new copy does not hear an old one (old copies send to the old ports only).
constexpr uint16_t kPortShift = 20000;
// network order in, network order out
uint16_t HostPort(uint16_t net) {
    uint16_t p = ntohs(net);
    return p > 0 && p < 1024 ? htons(uint16_t(p + kPortShift)) : net;
}
uint16_t GuestPort(uint16_t net) {
    uint16_t p = ntohs(net);
    return p > kPortShift && p < kPortShift + 1024 ? htons(uint16_t(p - kPortShift)) : net;
}
// mechassault-recomp patch (tests): XBE_NETSIM="<delay ms>[,<jitter ms>[,<loss %>]]" holds each datagram this PC
// sends to one address that long, plus up to the jitter (so some overtake others), and drops that share of them, as an
// internet link might: two copies on one PC then play as over the internet, to compare settings (MULTIPLAYER_PLAN.md)
struct NetSim {
    int delay = 0, jitter = 0;
    double loss = 0;
    bool on = false;
};

const NetSim& Sim() {
    static const NetSim sim = [] {
        NetSim n;
        const char* e = std::getenv("XBE_NETSIM");
        if (!e || !*e) return n;
        char* end = nullptr;
        n.delay = std::max(0, int(std::strtol(e, &end, 10)));
        if (*end == ',') n.jitter = std::max(0, int(std::strtol(end + 1, &end, 10)));
        if (*end == ',') n.loss = std::clamp(std::strtod(end + 1, &end) / 100.0, 0.0, 1.0);
        n.on = n.delay > 0 || n.jitter > 0 || n.loss > 0;
        if (n.on) LOGR("xnet: simulating %d ms delay, %d ms jitter, %.1f%% loss on sends", n.delay, n.jitter, n.loss * 100);
        return n;
    }();
    return sim;
}

struct Held {
    std::chrono::steady_clock::time_point due;
    SOCKET s;
    sockaddr_in to;
    std::vector<uint8_t> data;
    bool operator<(const Held& o) const { return due > o.due; }  // the earliest on top
};
std::mutex g_sim_lock;
std::condition_variable g_sim_wake;
std::vector<Held> g_held;  // a heap

void SimThread() {
    std::unique_lock<std::mutex> lock(g_sim_lock);
    for (;;) {
        if (g_held.empty()) {
            g_sim_wake.wait(lock);
            continue;
        }
        if (g_sim_wake.wait_until(lock, g_held.front().due) != std::cv_status::timeout &&
            std::chrono::steady_clock::now() < g_held.front().due)
            continue;
        std::pop_heap(g_held.begin(), g_held.end());
        Held h = std::move(g_held.back());
        g_held.pop_back();
        lock.unlock();
        ::sendto(h.s, reinterpret_cast<const char*>(h.data.data()), int(h.data.size()), 0,
                 reinterpret_cast<const sockaddr*>(&h.to), sizeof(h.to));
        lock.lock();
    }
}

int SendTo(SOCKET s, const uint8_t* data, int len, const sockaddr_in& to) {
    const NetSim& sim = Sim();
    if (!sim.on || to.sin_addr.s_addr == INADDR_BROADCAST)
        return ::sendto(s, reinterpret_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    static std::mt19937 rng{std::random_device{}()};
    static std::once_flag started;
    std::call_once(started, [] { std::thread(SimThread).detach(); });
    std::lock_guard<std::mutex> lock(g_sim_lock);
    if (std::uniform_real_distribution<double>(0, 1)(rng) < sim.loss) return len;
    const int ms = sim.delay + (sim.jitter ? std::uniform_int_distribution<int>(0, sim.jitter)(rng) : 0);
    g_held.push_back({std::chrono::steady_clock::now() + std::chrono::milliseconds(ms), s, to,
                      std::vector<uint8_t>(data, data + len)});
    std::push_heap(g_held.begin(), g_held.end());
    g_sim_wake.notify_one();
    return len;
}

// sendto, and again to the old port when the port is a shifted one
int SendBoth(SOCKET s, const uint8_t* data, int len, const sockaddr_in& to) {
    int n = SendTo(s, data, len, to);
    if (GuestPort(to.sin_port) != to.sin_port) {
        sockaddr_in old = to;
        old.sin_port = GuestPort(to.sin_port);
        SendTo(s, data, len, old);
    }
    return n;
}

// mechassault-recomp patch: XBE_NO_LAN=1 (tests) keeps broadcasts off the LAN and the other loopback copies, so
// only the join address and the games listed online hear a search; peers on loopback then count as remote ones
bool NoLan() {
    static const bool on = std::getenv("XBE_NO_LAN") != nullptr;
    return on;
}

// mechassault-recomp patch: XBE_NETLOG=1 logs every datagram and connection (Info)
bool NetLog() {
    static const bool on = std::getenv("XBE_NETLOG") != nullptr;
    return on;
}

// mechassault-recomp patch: XBE_NETLOG=2 also logs each datagram's bytes, and the host call stack of the first send of
// each size (module+offset): the game DLL exports its functions by guest address (__imp__sub_XXXXXXXX), so the offsets
// there name the game's functions that sent it (netcode research)
bool NetDump() {
    static const bool on = [] {
        const char* e = std::getenv("XBE_NETLOG");
        return e && std::atoi(e) >= 2;
    }();
    return on;
}
void Dump(const char* what, const uint8_t* p, int n) {
    if (!NetDump() || n <= 0) return;
    std::string hex;
    char b[4];
    for (int i = 0; i < n && i < 512; i++) {
        std::snprintf(b, sizeof(b), "%02X", p[i]);
        hex += b;
        if (i % 4 == 3) hex += ' ';
    }
    LOGR("xnet: %s %s", what, hex.c_str());
}
void SendStack(int len) {
#ifdef _WIN32
    if (!NetDump()) return;
    static std::mutex m;
    static std::vector<int> seen;
    {
        std::lock_guard<std::mutex> l(m);
        if (std::find(seen.begin(), seen.end(), len) != seen.end()) return;
        seen.push_back(len);
    }
    void* frames[32];
    USHORT k = RtlCaptureStackBackTrace(1, 32, frames, nullptr);
    std::string s;
    for (USHORT i = 0; i < k; i++) {
        HMODULE mod = nullptr;
        char name[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(frames[i]), &mod))
            GetModuleFileNameA(mod, name, MAX_PATH);
        const char* base = std::strrchr(name, 0x5C);  // the last backslash
        char e[128];
        std::snprintf(e, sizeof(e), " %s+%llX", base ? base + 1 : name,
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(frames[i]) - reinterpret_cast<uintptr_t>(mod)));
        s += e;
    }
    LOGR("xnet: send of %d from%s", len, s.c_str());
#else
    (void)len;
#endif
}

// the F10 join address, resolved when it changes; 0 for none. mechassault-recomp patch: a join code (online.h) is
// the address of the game the list service finds with it, 0 until it has
uint32_t JoinAddress() {
    static std::mutex m;
    static std::string last;
    static uint32_t address = 0;
    std::string text;
    {
        std::lock_guard<std::recursive_mutex> ui(app::UiLock());
        text = app::Get().join_ip;
    }
    text.erase(0, text.find_first_not_of(" \t"));
    text.erase(text.find_last_not_of(" \t") + 1);
    if (online::IsCode(text)) {
        const uint32_t found = online::JoinHost().address;
        std::lock_guard<std::mutex> lock(m);
        if (text != last || found != address)
            LOGI("xnet: join code %s -> %s", text.c_str(), found ? Ip(found).c_str() : "not found yet");
        last = text;
        address = found;
        return found;
    }
    std::lock_guard<std::mutex> lock(m);
    if (text == last) return address;
    last = text;
    address = 0;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    if (!text.empty() && getaddrinfo(text.c_str(), nullptr, &hints, &res) == 0) {
        address = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
        freeaddrinfo(res);
    }
    if (!text.empty()) LOGI("xnet: join %s -> %s", text.c_str(), address ? Ip(address).c_str() : "not found");
    return address;
}

uint32_t PrimaryAddress() {
    uint32_t addr = htonl(INADDR_LOOPBACK);
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = htonl(0x08080808);  // no packet is sent: connect only picks the route
    sockaddr_in me{};
    int len = sizeof(me);
    if (s != INVALID_SOCKET && ::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0 &&
        ::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0 && me.sin_addr.s_addr)
        addr = me.sin_addr.s_addr;
    if (s != INVALID_SOCKET) ::closesocket(s);
    return addr;
}

void Pump();

// refresh: pick the address again (startup); otherwise only the first call does
void Init(bool refresh = false) {
    static std::atomic<bool> picked{false};
    std::call_once(g_init, [] {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_instance = app::Instance();
        std::thread(Pump).detach();
        online::Prepare();  // mechassault-recomp patch
    });
    // mechassault-recomp patch: the address again at every startup (entering System Link), so a change of adapter in
    // F1 > Network applies from the next visit
    if (picked.exchange(true) && !refresh) return;
    uint32_t local = 0, bcast = 0;
    std::string chosen;
    if (!g_instance) {
        std::lock_guard<std::recursive_mutex> ui(app::UiLock());
        chosen = app::Get().lan_adapter;
    }
    if (g_instance) {
        local = htonl(0x7F000000u | uint32_t(g_instance));
    } else if (!chosen.empty()) {
        for (const app::NetAdapter& n : app::NetworkAdapters())
            if (n.ip == chosen) {
                local = n.address;
                bcast = n.broadcast;
            }
        if (!local) LOGW("xnet: adapter %s is not up, using the main one", chosen.c_str());
    }
    if (!local) local = PrimaryAddress();
    if (local != g_local || bcast != g_bcast)
        LOGI("xnet: %s address %s%s", g_instance ? "loopback instance" : "LAN", Ip(local).c_str(),
             bcast ? (", broadcasts to " + Ip(bcast)).c_str() : "");
    g_local = local;
    g_bcast = bcast;
}

uint32_t Fail(int err) {
    t_error = uint32_t(err);
    return kSocketError;
}
int HostError() {
    int e = WSAGetLastError();
    return e == WSAECONNRESET ? WSAEWOULDBLOCK : e;  // a port unreachable reply from an earlier send
}

Socket Find(uint32_t sock) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_sockets.find(sock);
    return it == g_sockets.end() ? Socket{} : it->second;
}

sockaddr_in GuestAddr(uint32_t va) {
    sockaddr_in a{};
    std::memcpy(&a, HostPtr(va), sizeof(a));
    return a;
}

void Signal(uint32_t event) {
    if (!event) return;
    if (auto o = kernel::FromHandle(event)) kernel::SetEvent(*o);
}

bool Wait(SOCKET s, bool write, int ms) {
    fd_set f;
    FD_ZERO(&f);
    FD_SET(s, &f);
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return ::select(0, write ? nullptr : &f, write ? &f : nullptr, nullptr, &tv) > 0;
}

std::vector<Span> Spans(uint32_t bufs, uint32_t count) {
    std::vector<Span> v;
    for (uint32_t i = 0; i < count; i++) v.push_back({R32(bufs + 8 * i + 4), R32(bufs + 8 * i)});
    return v;
}

// mechassault-recomp patch: a datagram that carries its sender's own XNADDR (a search reply, a join request) tells
// what that machine reports for itself, so XNetInAddrToXnAddr gives back exactly that for its address. The copies
// here all have the same shape (XnAddrOf): the MAC is 00:50:F2 and the LAN address's last three bytes. One is its
// sender's when its LAN address (a peer on this network) or its public address (inaOnline, a peer on the internet)
// is the address the datagram came from; a host's player list carries other players' too, which are left alone.
void LearnXnAddr(uint32_t from, const uint8_t* p, int n) {
    for (int i = 0; i + int(kXnAddrSize) <= n; i++) {
        const uint8_t* x = p + i;
        const uint8_t* mac = x + kXnAddrEnet;
        if (mac[0] != 0x00 || mac[1] != 0x50 || mac[2] != 0xF2 || mac[3] != x[1] || mac[4] != x[2] || mac[5] != x[3])
            continue;
        uint32_t ina, online;
        std::memcpy(&ina, x, 4);
        std::memcpy(&online, x + kXnAddrOnline, 4);
        if (!ina || (ina != from && online != from) || ina == g_local) continue;
        auto& known = g_peers[from];
        if (std::memcmp(known.data(), x, kXnAddrSize) != 0) {
            std::memcpy(known.data(), x, kXnAddrSize);
            LOGI("xnet: %s is %s on its own network", Ip(from).c_str(), Ip(ina).c_str());
        }
        i += int(kXnAddrSize) - 1;
    }
}

// a datagram from a peer past the LAN (or any other PC with XBE_NO_LAN): the address and the port its packets come
// from, remembered for the replies (g_nat, keyed by its game's port, which is ours: the game talks port to port) and
// the host's announcements (g_public); true when it was one
bool NotePeer(const sockaddr_in& src, uint16_t their_port) {
    const uint32_t peer = src.sin_addr.s_addr;
    if (peer == g_local || (Private(peer) && !NoLan())) return false;
    if (g_remote.exchange(peer) != peer) LOGI("xnet: peer %s", Addr(src).c_str());
    std::lock_guard<std::mutex> lock(g_nat_lock);
    if (their_port) g_nat[NatKey(peer, their_port)] = src.sin_port;
    std::erase(g_public, peer);
    g_public.push_back(peer);
    if (g_public.size() > kMaxPublic) g_public.erase(g_public.begin());
    return true;
}

// mechassault-recomp patch: hole punching's own datagrams (online.h), never the game's. A punch: "MAPCPNCH" and the
// game port it was sent from (network order), 12 bytes. A STUN answer to this PC's request: its transaction id starts
// "MAPC" and the server's number (StunAsk).
constexpr uint8_t kPunch[8] = {'M', 'A', 'P', 'C', 'P', 'N', 'C', 'H'};
constexpr int kPunchSize = 12;
constexpr uint32_t kStunCookie = 0x2112A442;

struct StunAsk {
    std::chrono::steady_clock::time_point sent{}, answered{};
    int tries = 0;
};
std::map<std::pair<uint16_t, int>, StunAsk> g_stun_asks;  // (game port, server); with g_lock held

enum class ControlKind { None, Punch, Stun };
ControlKind Kind(const uint8_t* p, int n) {
    if (n == kPunchSize && std::memcmp(p, kPunch, sizeof(kPunch)) == 0) return ControlKind::Punch;
    if (n >= 20 && p[0] == 0x01 && p[1] == 0x01 &&
        (uint32_t(p[4]) << 24 | uint32_t(p[5]) << 16 | uint32_t(p[6]) << 8 | p[7]) == kStunCookie &&
        std::memcmp(p + 8, kPunch, 4) == 0 && p[12] < 2)
        return ControlKind::Stun;
    return ControlKind::None;
}

// with g_lock held: what a control datagram that reached the game's port `port` (network order) tells
void Control(ControlKind kind, uint16_t port, const sockaddr_in& src, const uint8_t* p, int n) {
    if (kind == ControlKind::Punch) {
        uint16_t their_port;
        std::memcpy(&their_port, p + sizeof(kPunch), 2);
        NotePeer(src, their_port);
        static std::vector<uint32_t> heard;
        if (std::find(heard.begin(), heard.end(), src.sin_addr.s_addr) == heard.end()) {
            heard.push_back(src.sin_addr.s_addr);
            LOGI("xnet: %s reached this PC through its router (hole punching, its port %u as %u)",
                 Ip(src.sin_addr.s_addr).c_str(), ntohs(their_port), ntohs(src.sin_port));
        }
        return;
    }
    const int server = p[12];
    const int len = std::min(n, 20 + (p[2] << 8 | p[3]));
    for (int at = 20; at + 4 <= len;) {
        const int type = p[at] << 8 | p[at + 1], alen = p[at + 2] << 8 | p[at + 3];
        if (at + 4 + alen > len) break;
        const uint8_t* v = p + at + 4;
        if ((type == 0x0020 || type == 0x0001) && alen >= 8 && v[1] == 0x01) {  // (XOR-)MAPPED-ADDRESS, IPv4
            uint8_t b[6] = {v[2], v[3], v[4], v[5], v[6], v[7]};
            if (type == 0x0020)  // XOR'd: the port with the cookie's first two bytes, the address with all four
                for (int i = 0; i < 6; i++) b[i] ^= p[4 + (i < 2 ? i : i - 2)];
            uint16_t mapped_port;
            uint32_t mapped;
            std::memcpy(&mapped_port, b, 2);  // network order as it stands
            std::memcpy(&mapped, b + 2, 4);
            g_stun_asks[{port, server}].answered = std::chrono::steady_clock::now();
            g_stun_asks[{port, server}].tries = 0;
            online::NoteMapping(port, mapped, mapped_port, server);
            return;
        }
        at += 4 + ((alen + 3) & ~3);
    }
}

// one datagram into guest buffers: bytes, or -1 with err
int Recv(uint32_t sock, SOCKET s, const std::vector<Span>& spans, uint32_t from, uint32_t fromlen, int& err) {
    thread_local std::vector<uint8_t> buf(65536);
    sockaddr_in src{};
    auto own = g_sockets.find(sock);
    const uint16_t port = own != g_sockets.end() ? own->second.port : 0;
    int n;
    for (;;) {
        int sl = sizeof(src);
        n = ::recvfrom(s, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&src), &sl);
        if (n < 0) {
            err = HostError();
            if (err != WSAEWOULDBLOCK) LOG_FIRST(20, "xnet: recv %X failed (%d)", sock, err);
            return -1;
        }
        ControlKind kind = Kind(buf.data(), n);
        if (kind == ControlKind::None) break;
        Control(kind, port, src, buf.data(), n);  // hole punching's, not the game's: the next one
    }
    int done = 0;
    for (const Span& sp : spans) {
        int c = std::min<int>(n - done, int(sp.len));
        if (c <= 0) break;
        std::memcpy(HostPtr(sp.ptr), buf.data() + done, size_t(c));
        done += c;
    }
    if (done < n) LOG_FIRST(10, "xnet: %d byte datagram cut to %d", n, done);
    if (NetLog()) LOGR("xnet: %X got %d from %s", sock, n, Addr(src).c_str());
    Dump("in ", buf.data(), n);
    uint32_t peer = src.sin_addr.s_addr;
    LearnXnAddr(peer, buf.data(), n);
    const bool remote = NotePeer(src, port);
    if (from) {
        sockaddr_in shown = src;
        shown.sin_port = GuestPort(src.sin_port);  // mechassault-recomp patch: kPortShift
        // mechassault-recomp patch: a port the peer's router rewrote is shown as the game's own, as on a LAN (the game
        // talks port to port); its replies go to the router's port (g_nat)
        if (remote && port && src.sin_port != port && ntohs(src.sin_port) >= 1024 && GuestPort(src.sin_port) == src.sin_port)
            shown.sin_port = GuestPort(port);
        std::memcpy(HostPtr(from), &shown, sizeof(shown));
    }
    if (fromlen) W32(fromlen, sizeof(src));
    return done;
}

int SendOnce(SOCKET s, const uint8_t* data, int len, const sockaddr_in* to) {
    if (!to) return ::send(s, reinterpret_cast<const char*>(data), len, 0);
    sockaddr_in d = *to;
    d.sin_port = HostPort(d.sin_port);  // mechassault-recomp patch: kPortShift
    if (d.sin_addr.s_addr == INADDR_BROADCAST) {
        std::vector<sockaddr_in> also;
        // mechassault-recomp patch: Windows sends 255.255.255.255 out of one adapter only; the chosen one's own
        // broadcast address reaches its network (a virtual LAN) whichever that is
        if (g_bcast) {
            also.push_back(d);
            also.back().sin_addr.s_addr = g_bcast;
        }
        // mechassault-recomp patch: a join code's game at the port its router maps the game's to (online.h)
        if (online::Peer code = online::JoinHost(); code.address) {
            also.push_back(d);
            also.back().sin_addr.s_addr = code.address;
            also.back().sin_port = code.To(d.sin_port);
        } else if (uint32_t join = JoinAddress()) {
            also.push_back(d);
            also.back().sin_addr.s_addr = join;
        }
        // mechassault-recomp patch: a System Link search also reaches the games listed online, and a host's
        // announcements the PCs searching online (xdk/online.h), each at the port its router maps the game's to
        for (const online::Peer& h : online::Hosts(d.sin_port)) {
            also.push_back(d);
            also.back().sin_addr.s_addr = h.address;
            also.back().sin_port = h.To(d.sin_port);
        }
        for (const online::Peer& p : online::Searchers()) {
            also.push_back(d);
            also.back().sin_addr.s_addr = p.address;
            also.back().sin_port = p.maps.empty() ? p.port : p.To(d.sin_port);
        }
        {
            std::lock_guard<std::mutex> lock(g_nat_lock);
            for (uint32_t peer : g_public) {
                also.push_back(d);
                also.back().sin_addr.s_addr = peer;
            }
            // the port a peer's packets came from (or its punches named) over the one listed
            for (sockaddr_in& a : also)
                if (auto it = g_nat.find(NatKey(a.sin_addr.s_addr, d.sin_port)); it != g_nat.end()) a.sin_port = it->second;
        }
        for (size_t i = 0; i < also.size();) {  // one copy to each
            bool seen = false;
            for (size_t j = 0; j < i && !seen; j++)
                seen = also[j].sin_addr.s_addr == also[i].sin_addr.s_addr && also[j].sin_port == also[i].sin_port;
            if (seen) also.erase(also.begin() + ptrdiff_t(i));
            else i++;
        }
        for (const sockaddr_in& a : also) {
            int n = SendBoth(s, data, len, a);
            if (NetLog()) LOGR("xnet: broadcast copy %d of %d to %s", n, len, Addr(a).c_str());
        }
    } else {
        std::lock_guard<std::mutex> lock(g_nat_lock);
        auto it = g_nat.find(NatKey(d.sin_addr.s_addr, d.sin_port));
        if (it != g_nat.end()) d.sin_port = it->second;
    }
    if (NoLan() && d.sin_addr.s_addr == INADDR_BROADCAST) return len;
    if (g_instance && d.sin_addr.s_addr == INADDR_BROADCAST) {
        for (int i = 1; i <= kLoopbackInstances; i++) {
            if (i == g_instance) continue;
            d.sin_addr.s_addr = htonl(0x7F000000u | uint32_t(i));
            SendBoth(s, data, len, d);
        }
        return len;
    }
    return SendBoth(s, data, len, d);
}

int Send(uint32_t sock, SOCKET s, const uint8_t* data, int len, const sockaddr_in* to) {
    int n = SendOnce(s, data, len, to);
    if (NetLog()) LOGR("xnet: %X sent %d of %d to %s", sock, n, len, to ? Addr(*to).c_str() : "its peer");
    Dump("out", data, len);
    SendStack(len);
    if (n < 0) LOG_FIRST(20, "xnet: send %X failed (%d)", sock, WSAGetLastError());
    return n;
}

std::vector<uint8_t> Gather(uint32_t bufs, uint32_t count) {
    std::vector<uint8_t> v;
    for (const Span& sp : Spans(bufs, count)) {
        auto p = static_cast<const uint8_t*>(HostPtr(sp.ptr));
        v.insert(v.end(), p, p + sp.len);
    }
    return v;
}

void Complete(uint32_t ovl, uint32_t status, uint32_t bytes) {
    W32(ovl + kOvlBytes, bytes);
    W32(ovl + kOvlStatus, status);
    Signal(R32(ovl + kOvlEvent));
}

// with g_lock held: false while no datagram is waiting
bool TryComplete(PendingRecv& p) {
    auto it = g_sockets.find(p.sock);
    if (it == g_sockets.end()) {
        Complete(p.ovl, WSAENOTSOCK, 0);
        return true;
    }
    int err = 0;
    int n = Recv(p.sock, it->second.s, p.spans, p.from, p.fromlen, err);
    if (n < 0 && err == WSAEWOULDBLOCK) return false;
    Complete(p.ovl, n < 0 ? uint32_t(err) : 0, n < 0 ? 0 : uint32_t(n));
    return true;
}

// mechassault-recomp patch (hole punching): with g_lock held, the punches and STUN answers waiting first in a socket
// the game is not reading now (its next datagram is the game's: left for it, Recv passes over any after it)
void DrainControl() {
    uint8_t buf[600];
    for (auto& [id, k] : g_sockets) {
        if (!k.udp || !k.port) continue;
        for (int i = 0; i < 16; i++) {
            sockaddr_in src{};
            int sl = sizeof(src);
            int n = ::recvfrom(k.s, reinterpret_cast<char*>(buf), int(sizeof(buf)), MSG_PEEK,
                               reinterpret_cast<sockaddr*>(&src), &sl);
            ControlKind kind = n > 0 ? Kind(buf, n) : ControlKind::None;
            if (kind == ControlKind::None) break;
            sl = sizeof(src);
            n = ::recvfrom(k.s, reinterpret_cast<char*>(buf), int(sizeof(buf)), 0, reinterpret_cast<sockaddr*>(&src), &sl);
            if (n > 0) Control(kind, k.port, src, buf, n);
        }
    }
}

// mechassault-recomp patch: hole punching (online.h), from the network thread every quarter second while this PC
// hosts or searches online. Each game port asks both STUN servers how the router maps it (again and again until one
// answers, then every 25 s, which also keeps the mapping open); every second each PC to punch to gets a punch from
// every game port at each of its mapped ports, and its mapping becomes where the game's datagrams to it go until its
// own packets say otherwise (g_nat).
void HolePunch() {
    using namespace std::chrono;
    static steady_clock::time_point next{}, punched{};
    const auto now = steady_clock::now();
    if (now < next) return;
    next = now + milliseconds(250);
    {
        std::lock_guard<std::mutex> lock(g_lock);
        DrainControl();
    }
    if (!online::Active()) return;
    online::Peer servers[2];
    const bool have[2] = {online::StunServer(0, servers[0]), online::StunServer(1, servers[1])};
    std::vector<online::Peer> targets;
    if (now - punched >= seconds(1)) {
        punched = now;
        targets = online::PunchTargets();
    }
    std::lock_guard<std::mutex> lock(g_lock);
    // a socket for each port the game bound (sockets sharing a port share its mapping); none bound to loopback
    // (--instance copies: the list service on this PC passes their ports on as they are)
    std::vector<std::pair<uint16_t, SOCKET>> ports;
    for (auto& [id, k] : g_sockets) {
        if (!k.udp || !k.port || (k.bound.sin_addr.s_addr & 0xFF) == 127) continue;
        if (std::none_of(ports.begin(), ports.end(), [&](const auto& p) { return p.first == k.port; }))
            ports.push_back({k.port, k.s});
    }
    static std::mt19937 rng{std::random_device{}()};
    for (const auto& [port, s] : ports) {
        for (int i = 0; i < 2; i++) {
            if (!have[i]) continue;
            StunAsk& ask = g_stun_asks[{port, i}];
            if (ask.answered != steady_clock::time_point{} && now - ask.answered < seconds(25)) continue;
            if (now - ask.sent < (ask.tries < 8 ? milliseconds(400) : milliseconds(5000))) continue;
            ask.sent = now;
            ask.tries++;
            uint8_t req[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42, 'M', 'A', 'P', 'C', uint8_t(i)};
            for (int b = 13; b < 20; b++) req[b] = uint8_t(rng());
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_addr.s_addr = servers[i].address;
            to.sin_port = servers[i].port;
            ::sendto(s, reinterpret_cast<const char*>(req), sizeof(req), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
        }
    }
    // each target from all the game's ports, even loopback ones (--instance tests), to each of its mapped ports
    std::vector<std::pair<uint16_t, SOCKET>> all = ports;
    for (auto& [id, k] : g_sockets)
        if (k.udp && k.port && std::none_of(all.begin(), all.end(), [&](const auto& p) { return p.first == k.port; }))
            all.push_back({k.port, k.s});
    for (const online::Peer& t : targets) {
        if (!t.address || t.address == g_local) continue;
        std::vector<uint16_t> theirs;
        for (const auto& [port, s] : all) theirs.push_back(t.To(port));
        for (const auto& [l, pub] : t.maps)
            if (std::find(theirs.begin(), theirs.end(), pub) == theirs.end()) theirs.push_back(pub);
        {
            std::lock_guard<std::mutex> nat(g_nat_lock);
            for (const auto& [port, s] : all)
                if (t.To(port) != port) g_nat.try_emplace(NatKey(t.address, port), t.To(port));
        }
        for (const auto& [port, s] : all) {
            uint8_t punch[kPunchSize];
            std::memcpy(punch, kPunch, sizeof(kPunch));
            std::memcpy(punch + sizeof(kPunch), &port, 2);
            std::memset(punch + sizeof(kPunch) + 2, 0, 2);
            for (uint16_t to_port : theirs) {
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_addr.s_addr = t.address;
                to.sin_port = to_port;
                SendTo(s, punch, kPunchSize, to);
            }
        }
        if (NetLog()) LOGR("xnet: punched %s at %zu ports from %zu", Ip(t.address).c_str(), theirs.size(), all.size());
    }
}

void Pump() {
    for (;;) {
        HolePunch();
        fd_set set;
        FD_ZERO(&set);
        {
            std::lock_guard<std::mutex> lock(g_lock);
            for (auto& p : g_pending) {
                auto it = g_sockets.find(p.sock);
                if (it != g_sockets.end() && set.fd_count < FD_SETSIZE) FD_SET(it->second.s, &set);
            }
        }
        if (!set.fd_count) {
            Sleep(1);
            continue;
        }
        timeval tv{0, 2000};
        if (::select(0, &set, nullptr, nullptr, &tv) <= 0) {
            Sleep(1);
            continue;
        }
        std::lock_guard<std::mutex> lock(g_lock);
        for (size_t i = 0; i < g_pending.size();) {
            auto it = g_sockets.find(g_pending[i].sock);
            bool ready = it == g_sockets.end() || FD_ISSET(it->second.s, &set);
            if (ready && TryComplete(g_pending[i]))
                g_pending.erase(g_pending.begin() + ptrdiff_t(i));
            else
                i++;
        }
    }
}

// the XNADDR a machine at this address reports for itself
void XnAddrOf(uint32_t ina, uint8_t* x) {
    std::memset(x, 0, kXnAddrSize);
    std::memcpy(x, &ina, 4);
    // Microsoft's OUI, then the address's last three bytes
    const uint8_t mac[6] = {0x00, 0x50, 0xF2, uint8_t(ina >> 8), uint8_t(ina >> 16), uint8_t(ina >> 24)};
    std::memcpy(x + kXnAddrEnet, mac, 6);
}
// mechassault-recomp patch: with online games on, the public address too (inaOnline), so a peer on the internet
// reaches this PC by it (XNetXnAddrToInAddr) while one on its LAN keeps using the LAN address
void OwnXnAddr(uint8_t* x) {
    XnAddrOf(g_local, x);
    if (!g_instance && online::Enabled()) {
        uint32_t pub = online::PublicAddress();
        std::memcpy(x + kXnAddrOnline, &pub, 4);
    }
}

// mechassault-recomp patch: the session this PC hosts began or ended, or its game bound another port meanwhile:
// listed online with every UDP port its game has bound (each opened on the router); with g_lock held
void HostingChanged() {
    std::vector<uint16_t> ports;
    for (auto& [id, k] : g_sockets)
        if (k.udp && k.port) ports.push_back(k.port);
    std::sort(ports.begin(), ports.end(), [](uint16_t x, uint16_t y) { return ntohs(x) < ntohs(y); });
    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
    online::Ports(g_local, ports);
    online::Hosting(g_hosting, ports.empty() ? 0 : ports.front());
}

void Random(uint32_t va, uint32_t n) {
    static std::mutex m;
    static std::mt19937 rng{std::random_device{}()};
    std::lock_guard<std::mutex> lock(m);
    auto p = static_cast<uint8_t*>(HostPtr(va));
    for (uint32_t i = 0; i < n; i++) p[i] = uint8_t(rng());
}

}  // namespace

namespace xnet {

void CloseSockets() {
    std::lock_guard<std::mutex> lock(g_lock);
    for (auto& [id, socket] : g_sockets) ::closesocket(socket.s);
    g_sockets.clear();
    g_pending.clear();
}

}  // namespace xnet

HLE_STDCALL(XNetStartup, 1) {
    Init(true);
    return 0;
}
HLE_STDCALL(WSAStartup, 2) {
    Init(true);
    if (a[1]) {
        std::memset(HostPtr(a[1]), 0, 400);
        W32(a[1], 0x02020202);  // wVersion, wHighVersion
    }
    return 0;
}
HLE_STDCALL(XNetGetEthernetLinkStatus, 0) { return kLinkUp; }
HLE_STDCALL(XOnlineStartup, 1) { return 0; }
HLE_STDCALL(XOnlineCleanup, 0) { return 0; }
HLE_STDCALL(WSAGetLastError, 0) { return t_error; }

HLE_STDCALL(XNetRandom, 2) {
    Random(a[0], a[1]);
    return 0;
}
HLE_STDCALL(XNetCreateKey, 2) {
    Random(a[0], 8);
    Random(a[1], 16);
    kernel::G<uint8_t>(a[0]) &= 0x0F;
    // mechassault-recomp patch: only a host makes the session's key; a joiner registers the one the host sent
    std::lock_guard<std::mutex> lock(g_lock);
    std::memcpy(g_hosted.data(), HostPtr(a[0]), 8);
    g_hosting = true;
    LOGI("xnet: hosting a session");
    HostingChanged();
    return 0;
}
HLE_STDCALL(XNetRegisterKey, 2) {
    std::lock_guard<std::mutex> lock(g_lock);
    std::memcpy(g_kid.data(), HostPtr(a[0]), 8);
    return 0;
}
HLE_STDCALL(XNetUnregisterKey, 1) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_hosting && std::memcmp(HostPtr(a[0]), g_hosted.data(), 8) == 0) {
        g_hosting = false;
        LOGI("xnet: the hosted session ended");
        HostingChanged();
    }
    return 0;
}
// mechassault-recomp patch: the secure connection to a peer is the plain address here, so it is up at once
// (XNET_CONNECT_STATUS_CONNECTED)
HLE_STDCALL(XNetGetConnectStatus, 1) { return 2; }

HLE_STDCALL(XNetGetTitleXnAddr, 1) {
    Init();
    OwnXnAddr(static_cast<uint8_t*>(HostPtr(a[0])));
    return kXnAddrEthernet;
}
HLE_STDCALL(XNetXnAddrToInAddr, 3) {
    uint32_t ina = R32(a[0]);
    if (!ina) return WSAEINVAL;
    // mechassault-recomp patch: a peer on the internet (online games) by its public address, unless it is behind this
    // PC's own router (the same public address), where its LAN one reaches it
    uint32_t online_ina = R32(a[0] + kXnAddrOnline);
    if (ina != g_local && Private(ina) && !g_instance && online_ina && !Private(online_ina) &&
        online_ina != online::PublicAddress()) {
        ina = online_ina;
    } else if (ina != g_local && Private(ina) && !g_instance) {
        uint32_t join = JoinAddress(), remote = g_remote;
        if (join && !Private(join)) ina = join;
        else if (remote) ina = remote;
    }
    {
        std::lock_guard<std::mutex> lock(g_lock);
        std::memcpy(g_peers[ina].data(), HostPtr(a[0]), kXnAddrSize);
    }
    W32(a[2], ina);
    return 0;
}
HLE_STDCALL(XNetInAddrToXnAddr, 3) {
    uint32_t ina = a[0];
    uint8_t x[kXnAddrSize];
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_peers.find(ina);
    if (!ina || ina == g_local) {
        OwnXnAddr(x);
    } else if (it != g_peers.end()) {
        std::memcpy(x, it->second.data(), kXnAddrSize);
    } else {
        // mechassault-recomp patch: a peer seen only by its packets gets the XNADDR it reports for itself (its MAC
        // too), as a real XNet gives the peer's own: MechAssault's host builds its player list from these and each
        // client finds its own entry by comparing them with XNetGetTitleXnAddr's; with the MAC missing a client took
        // its own entry for another player, sent its join to itself and gave up ("No response from the host")
        XnAddrOf(ina, x);
    }
    if (a[1]) std::memcpy(HostPtr(a[1]), x, kXnAddrSize);
    if (a[2]) std::memcpy(HostPtr(a[2]), g_kid.data(), 8);
    return 0;
}

HLE_STDCALL(XNetDnsLookup, 3) {
    std::string name = kernel::ReadCString(a[0], 256);
    uint32_t dns = mem::AllocSystem(kXnDnsSize);
    std::memset(HostPtr(dns), 0, kXnDnsSize);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    uint32_t count = 0;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &res) == 0) {
        for (addrinfo* r = res; r && count < 8; r = r->ai_next)
            W32(dns + 8 + 4 * count++, reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr.s_addr);
        freeaddrinfo(res);
    }
    W32(dns, count ? 0 : WSAHOST_NOT_FOUND);
    W32(dns + 4, count);
    W32(a[2], dns);
    LOGI("xnet: dns %s -> %u addresses", name.c_str(), count);
    Signal(a[1]);
    return 0;
}
HLE_STDCALL(XNetDnsRelease, 1) {
    if (a[0]) mem::FreeSystem(a[0]);
    return 0;
}

static uint32_t AddSocket(SOCKET s, bool udp) {
    u_long on = 1;
    ::ioctlsocket(s, FIONBIO, &on);
    if (udp) {
        BOOL off = FALSE;
        DWORD ret = 0;
        WSAIoctl(s, kUdpConnReset, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    }
    std::lock_guard<std::mutex> lock(g_lock);
    uint32_t id = g_next_socket;
    g_next_socket += 4;
    g_sockets[id] = {s, udp, false, 0};
    return id;
}

HLE_STDCALL(socket, 3) {
    Init();
    uint32_t af = a[0], type = a[1];  // the protocol: UDP, or VDP, which is UDP between two copies of this
    if (af != AF_INET) return Fail(WSAEAFNOSUPPORT);
    bool udp = type == SOCK_DGRAM;
    if (!udp && type != SOCK_STREAM) return Fail(WSAESOCKTNOSUPPORT);
    SOCKET s = ::socket(AF_INET, int(type), udp ? IPPROTO_UDP : IPPROTO_TCP);
    if (s == INVALID_SOCKET) return Fail(HostError());
    return AddSocket(s, udp);
}
HLE_STDCALL(closesocket, 1) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_sockets.find(a[0]);
    if (it == g_sockets.end()) return Fail(WSAENOTSOCK);
    for (size_t i = 0; i < g_pending.size();) {
        if (g_pending[i].sock == a[0])
            g_pending.erase(g_pending.begin() + ptrdiff_t(i));
        else
            i++;
    }
    ::closesocket(it->second.s);
    g_sockets.erase(it);
    return 0;
}
HLE_STDCALL(shutdown, 2) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    return ::shutdown(k.s, int(a[1])) == 0 ? 0 : Fail(HostError());
}
HLE_STDCALL(ioctlsocket, 3) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_sockets.find(a[0]);
    if (it == g_sockets.end()) return Fail(WSAENOTSOCK);
    if (a[1] == uint32_t(FIONBIO)) {
        it->second.nonblocking = R32(a[2]) != 0;
        return 0;
    }
    u_long v = R32(a[2]);
    if (::ioctlsocket(it->second.s, long(a[1]), &v) != 0) return Fail(HostError());
    W32(a[2], uint32_t(v));
    return 0;
}
HLE_STDCALL(setsockopt, 5) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (auto it = g_sockets.find(a[0]); it != g_sockets.end())
            it->second.options.push_back({{int(a[1]), int(a[2])}, std::string(static_cast<const char*>(HostPtr(a[3])),
                                                                              size_t(a[4]))});
    }
    if (::setsockopt(k.s, int(a[1]), int(a[2]), static_cast<const char*>(HostPtr(a[3])), int(a[4])) == 0) return 0;
    LOG_FIRST(10, "xnet: setsockopt %X level %X option %X ignored (%d)", a[0], a[1], a[2], WSAGetLastError());
    return 0;
}
HLE_STDCALL(getsockopt, 5) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    int len = int(R32(a[4]));
    if (::getsockopt(k.s, int(a[1]), int(a[2]), static_cast<char*>(HostPtr(a[3])), &len) != 0) return Fail(WSAGetLastError());
    W32(a[4], uint32_t(len));
    return 0;
}
HLE_STDCALL(getsockname, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in me{};
    int len = sizeof(me);
    if (::getsockname(k.s, reinterpret_cast<sockaddr*>(&me), &len) != 0) return Fail(HostError());
    me.sin_port = GuestPort(me.sin_port);  // mechassault-recomp patch: kPortShift
    std::memcpy(HostPtr(a[1]), &me, sizeof(me));
    W32(a[2], sizeof(me));
    return 0;
}
// the socket made again on the same address with the same options (bind); with g_lock held
static void Rebind(uint32_t id, Socket& k) {
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    u_long on = 1;
    ::ioctlsocket(s, FIONBIO, &on);
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(s, kUdpConnReset, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    for (auto& [opt, value] : k.options) ::setsockopt(s, opt.first, opt.second, value.data(), int(value.size()));
    if (::bind(s, reinterpret_cast<const sockaddr*>(&k.bound), sizeof(k.bound)) != 0) {
        LOGW("xnet: socket %X could not be bound again (%d)", id, WSAGetLastError());
        ::closesocket(s);
        return;
    }
    ::closesocket(k.s);
    k.s = s;
    LOGI("xnet: socket %X bound again behind a newer one on %s", id, Addr(k.bound).c_str());
}

HLE_STDCALL(bind, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in at = GuestAddr(a[1]);
    if (g_instance && at.sin_addr.s_addr == INADDR_ANY) at.sin_addr.s_addr = g_local;
    at.sin_port = HostPort(at.sin_port);  // mechassault-recomp patch: kPortShift
    if (::bind(k.s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) {
        int e = HostError();
        LOGW("xnet: bind %X to %s failed (%d)", a[0], Addr(at).c_str(), e);
        return Fail(e);
    }
    LOGI("xnet: bind %X to %s", a[0], Addr(at).c_str());
    sockaddr_in me{};
    int len = sizeof(me);
    ::getsockname(k.s, reinterpret_cast<sockaddr*>(&me), &len);
    std::lock_guard<std::mutex> lock(g_lock);
    if (auto it = g_sockets.find(a[0]); it != g_sockets.end()) {
        it->second.port = me.sin_port;
        it->second.bound = at;
    }
    // mechassault-recomp patch: Windows hands a datagram sent straight to a port two sockets share (SO_REUSEADDR) to
    // the one bound first, where a broadcast reaches both. MechAssault's host binds its session socket on the System
    // Link port its menu's socket already holds, and searches from the internet come straight to it, so the older
    // sockets on the port are made again behind the new one: the newest gets them, as the session expects
    for (auto& [id, other] : g_sockets)
        if (id != a[0] && other.udp && other.port == me.sin_port && other.bound.sin_addr.s_addr == at.sin_addr.s_addr)
            Rebind(id, other);
    HostingChanged();
    return 0;
}
HLE_STDCALL(connect, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in to = GuestAddr(a[1]);
    // mechassault-recomp patch: kPortShift, and the old port when nothing listens on the new one
    sockaddr_in old = to;
    to.sin_port = HostPort(to.sin_port);
    if (NetLog()) LOGR("xnet: connect %X to %s", a[0], Addr(to).c_str());
    if (::connect(k.s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0) return 0;
    int e = HostError();
    if (e != WSAEWOULDBLOCK && old.sin_port != to.sin_port && ::connect(k.s, reinterpret_cast<sockaddr*>(&old), sizeof(old)) == 0)
        return 0;
    if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
    if (!Wait(k.s, true, 10000)) return Fail(WSAETIMEDOUT);
    int err = 0, len = sizeof(err);
    ::getsockopt(k.s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
    return err ? Fail(err) : 0;
}
HLE_STDCALL(listen, 2) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    return ::listen(k.s, int(a[1])) == 0 ? 0 : Fail(WSAGetLastError());
}
HLE_STDCALL(accept, 3) {
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        sockaddr_in from{};
        int len = sizeof(from);
        SOCKET s = ::accept(k.s, reinterpret_cast<sockaddr*>(&from), &len);
        if (s != INVALID_SOCKET) {
            if (a[1]) std::memcpy(HostPtr(a[1]), &from, sizeof(from));
            if (a[2]) W32(a[2], sizeof(from));
            LOGI("xnet: accept %X from %s", a[0], Addr(from).c_str());
            // mechassault-recomp patch (overnight audit, from upstream XboxXBE-Recomp cf3a1c5): as Winsock's accept, the new socket takes the
            // listener's blocking mode
            uint32_t id = AddSocket(s, false);
            std::lock_guard<std::mutex> lock(g_lock);
            g_sockets[id].nonblocking = k.nonblocking;
            return id;
        }
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
        Wait(k.s, false, 50);
    }
}
HLE_STDCALL(select, 5) {
    uint32_t guest[3] = {a[1], a[2], a[3]};
    fd_set host[3];
    std::vector<std::pair<uint32_t, SOCKET>> used[3];
    int total = 0;
    for (int i = 0; i < 3; i++) {
        FD_ZERO(&host[i]);
        if (!guest[i]) continue;
        uint32_t n = std::min(R32(guest[i]), kFdSetMax);
        for (uint32_t j = 0; j < n; j++) {
            uint32_t id = R32(guest[i] + 4 + 4 * j);
            Socket k = Find(id);
            if (k.s == INVALID_SOCKET) continue;
            FD_SET(k.s, &host[i]);
            used[i].push_back({id, k.s});
            total++;
        }
    }
    timeval tv{};
    timeval* ptv = nullptr;
    if (a[4]) {
        tv.tv_sec = long(R32(a[4]));
        tv.tv_usec = long(R32(a[4] + 4));
        ptv = &tv;
    }
    int r = 0;
    if (!total) {
        if (ptv) Sleep(DWORD(tv.tv_sec * 1000 + tv.tv_usec / 1000));
    } else {
        r = ::select(0, guest[0] ? &host[0] : nullptr, guest[1] ? &host[1] : nullptr, guest[2] ? &host[2] : nullptr, ptv);
        if (r < 0) return Fail(HostError());
    }
    for (int i = 0; i < 3; i++) {
        if (!guest[i]) continue;
        uint32_t k = 0;
        for (auto& [id, s] : used[i])
            if (FD_ISSET(s, &host[i])) W32(guest[i] + 4 + 4 * k++, id);
        W32(guest[i], k);
    }
    return uint32_t(r);
}

HLE_STDCALL(recvfrom, 6) {
    std::vector<Span> spans{{a[1], a[2]}};
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        int err = 0;
        int n;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            n = Recv(a[0], k.s, spans, a[4], a[5], err);
        }
        if (n >= 0) return uint32_t(n);
        if (err != WSAEWOULDBLOCK || k.nonblocking) return Fail(err);
        Wait(k.s, false, 50);
    }
}
// stream sockets; a reset connection is an error here, not a stale port unreachable reply
HLE_STDCALL(recv, 4) {
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        // mechassault-recomp patch: MechAssault reads System Link searches with recv, which drops who sent them, so a
        // host never learned a joiner searching from the internet through its join address (F1 > Network), its
        // announcements (broadcasts) never reached that joiner and the games list stayed empty. A datagram goes
        // through Recv, as with recvfrom: its sender is remembered and the next announcement goes to it too.
        if (k.udp && !a[3]) {
            int err = 0, n;
            {
                std::lock_guard<std::mutex> lock(g_lock);
                n = Recv(a[0], k.s, {{a[1], a[2]}}, 0, 0, err);
            }
            if (n >= 0) return uint32_t(n);
            if (err != WSAEWOULDBLOCK || k.nonblocking) return Fail(err);
            Wait(k.s, false, 50);
            continue;
        }
        int n = ::recv(k.s, static_cast<char*>(HostPtr(a[1])), int(a[2]), int(a[3]));
        if (n >= 0) return uint32_t(n);
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
        Wait(k.s, false, 50);
    }
}
HLE_STDCALL(send, 4) {
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        int n = ::send(k.s, static_cast<const char*>(HostPtr(a[1])), int(a[2]), int(a[3]));
        if (n >= 0) return uint32_t(n);
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
        Wait(k.s, true, 50);
    }
}
HLE_STDCALL(sendto, 6) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in to{};
    if (a[4]) to = GuestAddr(a[4]);
    int n = Send(a[0], k.s, static_cast<const uint8_t*>(HostPtr(a[1])), int(a[2]), a[4] ? &to : nullptr);
    return n < 0 ? Fail(HostError()) : uint32_t(n);
}

namespace {

uint32_t SendOverlapped(uint32_t sock, uint32_t bufs, uint32_t count, uint32_t sent, uint32_t to_va, uint32_t ovl) {
    Socket k = Find(sock);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    auto data = Gather(bufs, count);
    sockaddr_in to{};
    if (to_va) to = GuestAddr(to_va);
    int n = Send(sock, k.s, data.data(), int(data.size()), to_va ? &to : nullptr);
    if (n < 0) return Fail(HostError());
    if (sent) W32(sent, uint32_t(n));
    if (ovl) Complete(ovl, 0, uint32_t(n));
    return 0;
}

uint32_t RecvOverlapped(uint32_t sock, uint32_t bufs, uint32_t count, uint32_t received, uint32_t flags, uint32_t from,
                        uint32_t fromlen, uint32_t ovl) {
    PendingRecv p{sock, ovl, from, fromlen, Spans(bufs, count)};
    for (;;) {
        Socket k = Find(sock);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        std::unique_lock<std::mutex> lock(g_lock);
        int err = 0;
        int n = Recv(sock, k.s, p.spans, from, fromlen, err);
        if (n >= 0) {
            if (received) W32(received, uint32_t(n));
            if (flags) W32(flags, 0);
            if (ovl) Complete(ovl, 0, uint32_t(n));
            return 0;
        }
        if (err != WSAEWOULDBLOCK) return Fail(err);
        if (ovl) {
            W32(ovl + kOvlStatus, kOvlPending);
            if (auto o = kernel::FromHandle(R32(ovl + kOvlEvent))) kernel::ResetEvent(*o);
            g_pending.push_back(std::move(p));
            return Fail(WSA_IO_PENDING);
        }
        if (k.nonblocking) return Fail(err);
        lock.unlock();
        Wait(k.s, false, 50);
    }
}

}  // namespace

HLE_STDCALL(WSARecvFrom, 9) { return RecvOverlapped(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]); }
HLE_STDCALL(WSARecv, 7) { return RecvOverlapped(a[0], a[1], a[2], a[3], a[4], 0, 0, a[5]); }
HLE_STDCALL(WSASendTo, 9) { return SendOverlapped(a[0], a[1], a[2], a[3], a[5], a[7]); }
HLE_STDCALL(WSASend, 7) { return SendOverlapped(a[0], a[1], a[2], a[3], 0, a[5]); }

HLE_STDCALL(WSAGetOverlappedResult, 5) {
    uint32_t ovl = a[1];
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g_lock);
            auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](const PendingRecv& p) { return p.ovl == ovl; });
            if (it == g_pending.end() || TryComplete(*it)) {
                if (it != g_pending.end()) g_pending.erase(it);
                uint32_t status = R32(ovl + kOvlStatus);
                if (status == kOvlPending) {
                    t_error = WSA_IO_INCOMPLETE;
                    return 0;
                }
                if (a[2]) W32(a[2], R32(ovl + kOvlBytes));
                if (a[4]) W32(a[4], 0);
                if (status) {
                    t_error = status;
                    return 0;
                }
                return 1;
            }
        }
        if (!a[3]) {
            t_error = WSA_IO_INCOMPLETE;
            return 0;
        }
        Sleep(1);
    }
}
HLE_STDCALL(WSACancelOverlappedIO, 1) {
    std::lock_guard<std::mutex> lock(g_lock);
    for (size_t i = 0; i < g_pending.size();) {
        if (g_pending[i].sock == a[0]) {
            Complete(g_pending[i].ovl, WSA_OPERATION_ABORTED, 0);
            g_pending.erase(g_pending.begin() + ptrdiff_t(i));
        } else {
            i++;
        }
    }
    return 0;
}
