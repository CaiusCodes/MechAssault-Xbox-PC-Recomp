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
// mechassault-recomp patch (j, 2026-12-09): a datagram reaches the title only from a PC it may expect one from, and
// only in a shape the title's own copies send (Refused); anything else is dropped unread, and its sender is neither
// remembered nor answered.
// mechassault-recomp patch (j, 2026-12-11): virtual LANs without settings. Windows sends 255.255.255.255 out of one
// adapter only, the one with the lowest metric, so a search on a PC with a home LAN and Radmin VPN, Hamachi or
// ZeroTier reached only one of them. With no adapter chosen in F1 > Network, each broadcast also goes to every adapter's
// own subnet broadcast address, and the title's own XNADDR in each datagram is made the one of the adapter the datagram
// goes through (xnaddr_swap.h); the copies of this PC's other addresses that come back are made the title's own again.
// Tailscale carries no broadcasts at all: its players use the join address. Every datagram still passes Refused.
// mechassault-recomp patch: Online Play (online.h). While it is chosen the title's datagrams go to online::Send
// instead of the LAN, and its own address is its stand-in one; the other players' datagrams come back to its sockets
// through an in-memory queue per socket (Inject, DatagramQueue), and nothing else reaches them.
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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>

#include "app/app.h"
#include "xdk/datagram_queue.h"  // mechassault-recomp patch
#include "xdk/hle.h"
#include "xdk/lan_ping.h"  // mechassault-recomp patch
#include "xdk/net_redact.h"  // mechassault-recomp patch
#include "xdk/online.h"  // mechassault-recomp patch
#include "xdk/sender_cap.h"  // mechassault-recomp patch
#include "xdk/xnaddr_swap.h"  // mechassault-recomp patch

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
    sockaddr_in peer{};  // mechassault-recomp patch: a UDP socket's connect address, as the title gave it (Online Play)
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

// mechassault-recomp patch (j, 2026-12-09): this PC's own networks, under g_lock (Allowed)
struct OwnNet {
    uint32_t address, mask;  // network order
};
std::vector<OwnNet> g_nets;
std::chrono::steady_clock::time_point g_nets_at{};
constexpr auto kNetsFresh = std::chrono::seconds(5);
constexpr size_t kMaxBroadcastCopies = 16;
constexpr int kMaxDrops = 64;  // datagrams one receive may drop before it reports none waiting

// mechassault-recomp patch: Online Play's datagrams for each of the title's UDP sockets (socket id -> its queue), under
// g_lock; g_arrived wakes a receive, select or the overlapped pump waiting for one
std::unordered_map<uint32_t, xnet::DatagramQueue> g_inbox;
std::condition_variable g_arrived;

// mechassault-recomp patch (j, 2026-12-18): a datagram limit per sender over LAN / Virtual LAN (sender_cap.h), under
// g_lock; CloseSockets clears it
xnet::SenderCap g_cap;
// mechassault-recomp patch (j, 2026-12-18): each listed game's ping (lan_ping.h), under g_lock
xnet::LanPing g_ping;
uint64_t SteadyMs() {
    return uint64_t(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

bool NetLog();
// mechassault-recomp patch (j, 2026-12-18): Ip and Addr only name addresses in the log, which players attach to public
// reports: a per-run tag ("lan-1a2b", net_redact.h) unless XBE_NETLOG shows them in full
std::string Ip(uint32_t a) {
    static const uint64_t salt = [] {
        std::random_device rd;
        return (uint64_t(rd()) << 32) ^ rd();
    }();
    return NetLog() ? xnet::FullIp(a) : xnet::RedactedIp(a, salt);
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

// the F10 join address, resolved when it changes; 0 for none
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
    // from Nik's Android port (issue #20): no route to the internet (a phone's hotspot, a Wi-Fi without one): the
    // first adapter's address, not loopback
    if (addr == htonl(INADDR_LOOPBACK))
        if (auto nets = app::NetworkAdapters(); !nets.empty()) addr = nets[0].address;
    return addr;
}

void Pump();
// mechassault-recomp patch (j, 2026-12-18): the pump runs only while the title has a socket or a receive waiting, so
// single player after a multiplayer visit has no network thread (scripts/net_isolation.ps1); with g_lock held
bool g_pump_running = false;

// mechassault-recomp patch (j, 2026-12-09): the networks this PC's adapters are on, again
void RefreshNets() {
    std::vector<OwnNet> nets;
    for (const app::NetAdapter& n : app::NetworkAdapters()) nets.push_back({n.address, n.mask});
    std::lock_guard<std::mutex> lock(g_lock);
    g_nets = std::move(nets);
    g_nets_at = std::chrono::steady_clock::now();
}

// refresh: pick the address again (startup); otherwise only the first call does
void Init(bool refresh = false) {
    static std::atomic<bool> picked{false};
    std::call_once(g_init, [] {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_instance = app::Instance();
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
    RefreshNets();
    // mechassault-recomp patch (j, 2026-12-11): the networks a search reaches, for players' logs (names and sizes, no
    // addresses: logs get shared)
    if (!g_instance) {
        static std::string last;
        std::string list;
        for (const app::NetAdapter& n : app::NetworkAdapters()) {
            int prefix = 0;
            for (uint32_t m = ntohl(n.mask); m & 0x80000000u; m <<= 1) prefix++;
            list += (list.empty() ? "" : ", ") + n.name + " /" + std::to_string(prefix);
        }
        if (list != last) LOGI("xnet: networks: %s", list.empty() ? "none" : list.c_str());
        last = list;
    }
}

// mechassault-recomp patch (j, 2026-12-11): whether the title's own XNADDR is made each adapter's (xnaddr_swap.h): on
// the LAN, not for loopback copies (--instance) or in Online Play (its stand-in address, never a real one)
bool Swapping() { return !g_instance && !online::Enabled(); }

// the address of this PC's adapter a datagram to `dest` leaves from (the route Windows picks for it), 0 if none;
// remembered a few seconds
uint32_t LocalFor(uint32_t dest) {
    using Clock = std::chrono::steady_clock;
    static std::mutex m;
    static std::unordered_map<uint32_t, std::pair<uint32_t, Clock::time_point>> known;
    const auto now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(m);
        if (auto it = known.find(dest); it != known.end() && now - it->second.second < kNetsFresh)
            return it->second.first;
    }
    uint32_t local = 0;
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET) {
        if (dest == INADDR_BROADCAST) {
            int on = 1;  // BOOL on Windows; the native Linux build has no TRUE
            ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
        }
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(9);  // no packet is sent: connect only picks the route
        to.sin_addr.s_addr = dest;
        sockaddr_in me{};
        int len = sizeof(me);
        if (::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0 &&
            ::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0)
            local = me.sin_addr.s_addr;
        ::closesocket(s);
    }
    std::lock_guard<std::mutex> lock(m);
    if (known.size() > 256) known.clear();
    known[dest] = {local, now};
    return local;
}

// the datagram as it leaves for `dest` through the adapter at `local` (0: the route's): the title's own XNADDR made
// that adapter's. Most datagrams carry none and go as they are
struct Bytes {
    const uint8_t* p;
    int n;
};
Bytes Through(const uint8_t* data, int len, uint32_t dest, uint32_t local = 0) {
    thread_local std::vector<uint8_t> out;
    const uint32_t self = g_local;
    if (!Swapping() || !self || !xnet::HasXnAddr(data, len, self)) return {data, len};
    if (!local) local = LocalFor(dest);
    if (!local || local == self || (local & 0xFF) == 127) return {data, len};
    out.assign(data, data + len);
    xnet::SwapXnAddr(out.data(), len, self, local);
    return {out.data(), len};
}

// this PC's adapters' subnet broadcast addresses, each with the adapter's own address: where a broadcast also goes
// with no adapter chosen. Loopback and single addresses (a /31 or /32, as Tailscale's) have none
std::vector<std::pair<uint32_t, uint32_t>> SubnetBroadcasts() {
    bool stale;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        stale = std::chrono::steady_clock::now() - g_nets_at > kNetsFresh;
    }
    if (stale) RefreshNets();
    std::vector<std::pair<uint32_t, uint32_t>> out;
    std::lock_guard<std::mutex> lock(g_lock);
    for (const OwnNet& n : g_nets) {
        const uint32_t host_mask = ntohl(n.mask);
        if ((n.address & 0xFF) == 127 || host_mask == 0 || ~host_mask < 3) continue;
        const uint32_t bcast = n.address | ~n.mask;
        if (out.size() < kMaxBroadcastCopies &&
            std::none_of(out.begin(), out.end(), [&](const auto& b) { return b.first == bcast; }))
            out.push_back({bcast, n.address});
    }
    return out;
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

// mechassault-recomp patch: the title's own address: its stand-in one in Online Play, else its LAN one
uint32_t Self() { return online::Enabled() ? online::StandIn() : g_local; }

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
        if (!ina || (ina != from && online != from) || ina == g_local || ina == Self()) continue;
        auto& known = g_peers[from];
        if (std::memcmp(known.data(), x, kXnAddrSize) != 0) {
            std::memcpy(known.data(), x, kXnAddrSize);
            LOGI("xnet: %s is %s on its own network", Ip(from).c_str(), Ip(ina).c_str());
        }
        i += int(kXnAddrSize) - 1;
    }
}

// mechassault-recomp patch (j, 2026-12-09): the private range an address is in (10/8, 172.16/12, 192.168/16,
// 169.254/16, and 100.64/10, which Tailscale's virtual LAN uses), 0 for none. Routers on the internet carry none of
// these, so one this PC has an address in is its own networks', even where an adapter reports a single address (a
// VPN's /32)
int Range(uint32_t a) {
    uint8_t b0 = a & 0xFF, b1 = (a >> 8) & 0xFF;
    if (b0 == 10) return 1;
    if (b0 == 172 && (b1 & 0xF0) == 16) return 2;
    if (b0 == 192 && b1 == 168) return 3;
    if (b0 == 169 && b1 == 254) return 4;
    if (b0 == 100 && (b1 & 0xC0) == 64) return 5;
    return 0;
}

// with g_lock held: the address is this PC itself or on a network one of its adapters is on (the LAN, or a virtual
// LAN such as Tailscale, ZeroTier, Radmin VPN or Hamachi). XBE_NO_LAN (tests): the other loopback copies are not, as
// if they were on the internet
bool OwnNetwork(uint32_t peer) {
    if (peer == g_local) return true;
    if ((peer & 0xFF) == 127) return !NoLan();
    for (const OwnNet& n : g_nets) {
        if (n.mask && ((peer ^ n.address) & n.mask) == 0) return true;
        if (Range(peer) && Range(peer) == Range(n.address)) return true;
    }
    return false;
}

// with g_lock held: one of this PC's own addresses (its broadcasts come back from them)
bool OwnAddress(uint32_t a) {
    if (a == g_local) return true;
    return std::any_of(g_nets.begin(), g_nets.end(), [&](const OwnNet& n) { return n.address == a; });
}

// with g_lock held: a datagram from this address may reach the title. The Xbox trusted its LAN, and so does this: this
// PC's own networks; past them only the join address (F1 > Network), or anyone once the player turns on Players from
// the internet (F1 > Network). Online Play's players come another way (Inject)
bool Allowed(uint32_t peer) {
    if (OwnNetwork(peer)) return true;
    // an adapter that came up since (a VPN connecting): look again, at most once every few seconds
    auto now = std::chrono::steady_clock::now();
    if (now - g_nets_at > std::chrono::seconds(5)) {
        g_nets.clear();
        for (const app::NetAdapter& n : app::NetworkAdapters()) g_nets.push_back({n.address, n.mask});
        g_nets_at = now;
        if (OwnNetwork(peer)) return true;
    }
    if (peer == JoinAddress()) return true;
    std::lock_guard<std::recursive_mutex> ui(app::UiLock());
    return app::Get().internet_peers;
}

// XBE_NETLOG=2: each datagram's port, size and bytes too (all of them, up to 1472)
bool NetDump() {
    static const bool on = [] {
        const char* e = std::getenv("XBE_NETLOG");
        return e && std::atoi(e) >= 2;
    }();
    return on;
}
void Dump(const char* what, uint16_t port, const uint8_t* p, int n) {
    if (!NetDump() || n < 0) return;
    std::string hex;
    char b[4];
    for (int i = 0; i < n && i < 1472; i++) {
        std::snprintf(b, sizeof(b), "%02X", p[i]);
        hex += b;
        if (i % 4 == 3) hex += ' ';
    }
    LOGR("xnet: %s %u %d %s", what, port, n, hex.c_str());
}

// mechassault-recomp patch: XBE_NETLOG=2 also logs the host call stack of the first send of each size (module+offset):
// the game DLL exports its functions by guest address (__imp__sub_XXXXXXXX), so the offsets there name the game's
// functions that sent it (netcode research)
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

// with g_lock held: why a datagram from src to the title's port (its own number) is dropped, or null to let it in.
// from_online: it came from Online Play's queue (src its sender's stand-in address), not the host socket
const char* Refused(const sockaddr_in& src, uint16_t port, const uint8_t* data, int n, bool from_online) {
    if (online::Enabled() != from_online)
        return online::Enabled() ? "Online Play: only the game's players over the internet"
                                 : "Online Play's, after it was left";
    if (!from_online && !Allowed(src.sin_addr.s_addr)) return "not from your networks or your join address";
    if (app::kGame.datagram_ok && !app::kGame.datagram_ok(port, data, n)) return "not in the game's own shape";
    return nullptr;
}

// with g_lock held: an Online Play socket, whose datagrams come from its queue (Inject) and never its host socket
bool Queued(const Socket& k) { return k.udp && online::Enabled(); }

// mechassault-recomp patch: a blocking receive's wait for its next datagram: on the socket's queue with Online Play
// (Inject wakes it), else on its host socket
void WaitToRead(uint32_t id, const Socket& k, int ms) {
    if (!Queued(k)) {
        Wait(k.s, false, ms);
        return;
    }
    std::unique_lock<std::mutex> lock(g_lock);
    g_arrived.wait_for(lock, std::chrono::milliseconds(ms), [&] {
        auto it = g_inbox.find(id);
        return (it != g_inbox.end() && !it->second.Empty()) || !g_sockets.count(id);
    });
}

void LogDrop(const sockaddr_in& src, uint16_t port, int n, const char* why) {
    static std::atomic<uint32_t> drops{0};
    uint32_t count = ++drops;
    if (count <= 20 || (count & (count - 1)) == 0)  // the first 20, then the 32nd, 64th, ...
        LOGW("xnet: dropped a %d byte datagram from %s to port %u: %s (%u so far)", n, Addr(src).c_str(), port, why,
             count);
}

// mechassault-recomp patch (j, 2026-12-29): this copy's version on the games list (GameInfo::lan_version), null for
// none; XBE_TEST_LAN_VERSION stands in for it (developers' test of two versions on one PC)
const char* LanVersion() {
    static const char* const v = [] {
        const char* t = std::getenv("XBE_TEST_LAN_VERSION");
        return t && *t && app::kGame.lan_version ? t : app::kGame.lan_version;
    }();
    return v;
}

// one datagram into guest buffers: bytes, or -1 with err; with g_lock held
int Recv(uint32_t sock, SOCKET s, const std::vector<Span>& spans, uint32_t from, uint32_t fromlen, int& err) {
    thread_local std::vector<uint8_t> buf(65536);
    sockaddr_in src{};
    int n = 0;
    bool from_online = false;
    std::string lan_version;  // mechassault-recomp patch (j, 2026-12-29): the version an announcement carried
    // mechassault-recomp patch (j, 2026-12-09): the title's own number for the port, and each datagram checked before
    // any of it reaches guest memory; one dropped is as if it never came, and the next is read
    uint16_t port = 0;
    bool queued = false;
    if (auto it = g_sockets.find(sock); it != g_sockets.end()) {
        port = ntohs(GuestPort(it->second.port));
        queued = Queued(it->second);
    }
    xnet::DatagramQueue* inbox = nullptr;
    if (queued) inbox = &g_inbox[sock];
    for (int dropped = 0;; dropped++) {
        if (dropped == kMaxDrops) {
            err = WSAEWOULDBLOCK;
            return -1;
        }
        xnet::QueuedDatagram d;
        if (inbox && inbox->Pop(d)) {
            // mechassault-recomp patch: Online Play's next datagram for this socket, from its queue
            src = {};
            src.sin_family = AF_INET;
            src.sin_addr.s_addr = d.address;
            src.sin_port = d.port;
            n = int(d.data.size());
            std::memcpy(buf.data(), d.data.data(), d.data.size());
            from_online = true;
        } else {
            // with Online Play an empty queue: the host socket is still read, so what the LAN sent it meanwhile is
            // dropped and logged (Refused) rather than left in its buffer
            int sl = sizeof(src);
            n = ::recvfrom(s, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&src),
                           &sl);
            if (n < 0) {
                err = HostError();
                if (err != WSAEWOULDBLOCK) LOG_FIRST(20, "xnet: recv %X failed (%d)", sock, err);
                return -1;
            }
            from_online = false;
        }
        // mechassault-recomp patch (j, 2026-12-29): a games list announcement's version (lan_ping.h) comes off before
        // the checks and the title, which see the announcement as the game sent it
        lan_version.clear();
        if (port == 1001 && !from_online && LanVersion())
            if (const int bare = xnet::LanPing::StripVersion(buf.data(), n, lan_version); bare >= 0) n = bare;
        // mechassault-recomp patch (j, 2026-12-18): a sender over its generous limit (sender_cap.h) is dropped unread
        const char* why = nullptr;
        if (!from_online && !g_cap.Allow(src.sin_addr.s_addr, size_t(n), SteadyMs())) why = "over the per-sender cap";
        if (!why) why = Refused(src, port, buf.data(), n, from_online);
        Dump("in ", port, buf.data(), n);
        if (!why) break;
        LogDrop(src, port, n, why);
    }
    if (port == 1001 && !from_online) {  // mechassault-recomp patch: lan_ping.h
        g_ping.Answered(buf.data(), n, SteadyMs());
        g_ping.Noted(buf.data(), n, SteadyMs());
        if (LanVersion()) g_ping.Versioned(buf.data(), n, lan_version, SteadyMs());
    }
    // mechassault-recomp patch (j, 2026-12-11): this PC's other addresses, as players on those networks know it (a
    // host's player list), made the title's own again, which is how the title finds itself in a list (xnaddr_swap.h)
    if (!from_online && Swapping())
        for (const OwnNet& own : g_nets)
            if (own.address != g_local) xnet::SwapXnAddr(buf.data(), n, own.address, g_local);
    int done = 0;
    for (const Span& sp : spans) {
        int c = std::min<int>(n - done, int(sp.len));
        if (c <= 0) break;
        std::memcpy(HostPtr(sp.ptr), buf.data() + done, size_t(c));
        done += c;
    }
    if (done < n) LOG_FIRST(10, "xnet: %d byte datagram cut to %d", n, done);
    if (NetLog()) LOGR("xnet: %X got %d from %s", sock, n, Addr(src).c_str());
    uint32_t peer = src.sin_addr.s_addr;
    LearnXnAddr(peer, buf.data(), n);
    // mechassault-recomp patch (j, 2026-12-11): not this PC's own broadcasts coming back from another of its adapters
    // (a Radmin VPN or Hamachi address is not a private one), which made it a remote peer of its own
    if (!from_online && !OwnAddress(peer) && (!Private(peer) || NoLan())) {
        if (g_remote.exchange(peer) != peer) LOGI("xnet: peer %s", Addr(src).c_str());
        auto it = g_sockets.find(sock);
        std::lock_guard<std::mutex> lock(g_nat_lock);
        if (it != g_sockets.end() && it->second.port) g_nat[NatKey(peer, it->second.port)] = src.sin_port;
        std::erase(g_public, peer);
        g_public.push_back(peer);
        if (g_public.size() > kMaxPublic) g_public.erase(g_public.begin());
    }
    if (from) {
        sockaddr_in shown = src;
        if (!from_online) shown.sin_port = GuestPort(src.sin_port);  // mechassault-recomp patch: kPortShift
        std::memcpy(HostPtr(from), &shown, sizeof(shown));
    }
    if (fromlen) W32(fromlen, sizeof(src));
    return done;
}

// connected: a connected socket's peer (to is null), whose adapter the title's XNADDR is made
int SendOnce(SOCKET s, const uint8_t* data, int len, const sockaddr_in* to, uint32_t connected) {
    if (!to) {
        const Bytes b = Through(data, len, connected);
        return ::send(s, reinterpret_cast<const char*>(b.p), b.n, 0);
    }
    sockaddr_in d = *to;
    d.sin_port = HostPort(d.sin_port);  // mechassault-recomp patch: kPortShift
    if (d.sin_addr.s_addr == INADDR_BROADCAST) {
        std::vector<std::pair<sockaddr_in, uint32_t>> also;  // where, and this PC's address on its network (0: the route's)
        // mechassault-recomp patch: Windows sends 255.255.255.255 out of one adapter only; the chosen one's own
        // broadcast address reaches its network (a virtual LAN) whichever that is, and with none chosen every
        // adapter's does (j, 2026-12-11)
        if (g_bcast) {
            also.push_back({d, g_local});
            also.back().first.sin_addr.s_addr = g_bcast;
        } else if (!g_instance && !NoLan()) {
            for (const auto& [bcast, own] : SubnetBroadcasts()) {
                also.push_back({d, own});
                also.back().first.sin_addr.s_addr = bcast;
            }
        }
        if (uint32_t join = JoinAddress()) {
            also.push_back({d, 0});
            also.back().first.sin_addr.s_addr = join;
        }
        {
            std::lock_guard<std::mutex> lock(g_nat_lock);
            for (uint32_t peer : g_public) {
                also.push_back({d, 0});
                also.back().first.sin_addr.s_addr = peer;
                if (auto it = g_nat.find(NatKey(peer, d.sin_port)); it != g_nat.end())
                    also.back().first.sin_port = it->second;
            }
        }
        for (const auto& [a, own] : also) {
            const Bytes b = Through(data, len, a.sin_addr.s_addr, own);
            int n = SendBoth(s, b.p, b.n, a);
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
    const Bytes b = Through(data, len, d.sin_addr.s_addr);
    const int n = SendBoth(s, b.p, b.n, d);
    // mechassault-recomp patch (issue #17): a broadcast to 255.255.255.255 that cannot go out (Linux without a default
    // route) counts as sent: the copies to the adapters' own broadcast addresses above did, and the title restarts
    // itself after two searches it could not send
    if (n < 0 && d.sin_addr.s_addr == INADDR_BROADCAST) {
        LOG_FIRST(3, "xnet: broadcast to 255.255.255.255 not sent (%d), counted as sent", HostError());
        return len;
    }
    return n;
}

int Send(uint32_t sock, SOCKET s, const uint8_t* data, int len, const sockaddr_in* to) {
    const Socket k = Find(sock);
    if (NetDump()) Dump("out", ntohs(GuestPort(k.port)), data, len);
    // mechassault-recomp patch: Online Play: to the other players of the title's game, never the LAN
    if (online::Enabled() && k.udp) {
        const sockaddr_in& d = to ? *to : k.peer;
        online::Send(ntohs(GuestPort(k.port)), d.sin_addr.s_addr, ntohs(d.sin_port), data, len);
        if (NetLog()) LOGR("xnet: %X sent %d to %s (Online Play)", sock, len, Addr(d).c_str());
        return len;
    }
    // mechassault-recomp patch (j, 2026-12-29): a games list announcement carries this copy's version (lan_ping.h)
    std::vector<uint8_t> versioned;
    if (LanVersion() && k.udp && ntohs(GuestPort(k.port)) == 1001 && xnet::LanPing::IsAnnouncement(data, len))
        versioned = xnet::LanPing::WithVersion(data, len, LanVersion());
    int n = versioned.empty() ? SendOnce(s, data, len, to, k.peer.sin_addr.s_addr)
                              : SendOnce(s, versioned.data(), int(versioned.size()), to, k.peer.sin_addr.s_addr);
    if (n > len) n = len;  // the title sent its own bytes
    if (NetLog()) LOGR("xnet: %X sent %d of %d to %s", sock, n, len, to ? Addr(*to).c_str() : "its peer");
    // mechassault-recomp patch (j, 2026-12-18): when the games list's search went out, for its games' pings
    if (n > 0 && k.udp && ntohs(GuestPort(k.port)) == 1001) {
        if (xnet::LanPing::IsSearch(data, len)) {
            std::lock_guard<std::mutex> lock(g_lock);
            g_ping.Searched(data, len, SteadyMs());
        } else if (xnet::LanPing::IsAnnouncement(data, len)) {  // this PC's own game (its most players)
            std::lock_guard<std::mutex> lock(g_lock);
            g_ping.Noted(data, len, SteadyMs());
        }
    }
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

void Pump() {
    for (;;) {
        fd_set set;
        FD_ZERO(&set);
        {
            std::lock_guard<std::mutex> lock(g_lock);
            if (g_sockets.empty() && g_pending.empty()) {  // mechassault-recomp patch: nothing left to wait on
                g_pump_running = false;
                return;
            }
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
void XnAddrOf(uint32_t ina, uint8_t* x) { xnet::MakeXnAddr(ina, x); }  // Microsoft's OUI, the address's last 3 bytes
// mechassault-recomp patch: in Online Play the stand-in address (online.h), so no player's game sees a real one
void OwnXnAddr(uint8_t* x) { XnAddrOf(Self(), x); }

// mechassault-recomp patch: the session this PC hosts began or ended (Online Play lists it); with g_lock held
void HostingChanged() { online::Hosting(g_hosting); }

void Random(uint32_t va, uint32_t n) {
    static std::mutex m;
    static std::mt19937 rng{std::random_device{}()};
    std::lock_guard<std::mutex> lock(m);
    auto p = static_cast<uint8_t*>(HostPtr(va));
    for (uint32_t i = 0; i < n; i++) p[i] = uint8_t(rng());
}

}  // namespace

namespace xnet {

// mechassault-recomp patch: Online Play (online.h): to the queue of the newest of the title's UDP sockets on the port
// (as the LAN's unicast reaches it after bind's Rebind), then straight on to a receive waiting for it
void Inject(uint16_t port, uint32_t address, uint16_t from_port, const uint8_t* data, int size) {
    if (size <= 0 || size > 1472) return;
    std::lock_guard<std::mutex> lock(g_lock);
    const uint16_t host = HostPort(htons(port));
    uint32_t id = 0;
    for (auto& [sid, k] : g_sockets)
        if (k.udp && k.port == host && sid > id) id = sid;  // ids only grow: the largest is the newest
    if (!id) {
        LOG_FIRST(5, "xnet: Online Play: nothing is bound to port %u for a datagram", port);
        return;
    }
    xnet::DatagramQueue& q = g_inbox[id];
    if (!q.Push(address, htons(from_port), data, size_t(size))) {
        const uint64_t dropped = q.Dropped();
        if (dropped <= 5 || (dropped & (dropped - 1)) == 0)
            LOGW("xnet: Online Play: socket %X's queue is full (%zu datagrams, %zu bytes): %llu dropped so far", id,
                 q.Count(), q.Bytes(), (unsigned long long)dropped);
        return;
    }
    // a receive the title left waiting (WSARecvFrom with an OVERLAPPED) completes now, not at the pump's next turn
    for (size_t i = 0; i < g_pending.size();) {
        if (g_pending[i].sock == id && TryComplete(g_pending[i]))
            g_pending.erase(g_pending.begin() + ptrdiff_t(i));
        else
            i++;
    }
    g_arrived.notify_all();
}

// mechassault-recomp patch: Online Play's game ended or was left: what its players sent and the title has not read yet
// is dropped, so none of it reaches the next game's sockets
void ClearOnline() {
    std::lock_guard<std::mutex> lock(g_lock);
    for (auto& [id, q] : g_inbox) q.Clear();
}

void CloseSockets() {
    std::lock_guard<std::mutex> lock(g_lock);
    for (auto& [id, socket] : g_sockets) ::closesocket(socket.s);
    g_sockets.clear();
    g_pending.clear();
    g_inbox.clear();
    g_cap.Clear();
    g_ping.Clear();
    g_arrived.notify_all();
}

// mechassault-recomp patch (j, 2026-12-18): a listed game's ping by its session key (8 bytes), -1 if not known; the
// games list shows it beside the game's players (src/game/lan_menu.cpp)
int LanPingMs(const uint8_t* key) {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_ping.Ms(key, SteadyMs());
}

// mechassault-recomp patch (j, 2026-12-29): a listed game's version by its session key (8 bytes): 1 the same as this
// copy's, 2 another (into version), 0 a copy too old to say one, -1 not heard or no version check; the games list
// greys out and won't join the others (src/game/lan_menu.cpp)
int LanGameVersion(const uint8_t* key, char* version, size_t size) {
    if (!LanVersion()) return -1;
    std::string v;
    int r;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        r = g_ping.VersionOf(key, v);
    }
    if (version && size) std::snprintf(version, size, "%s", v.c_str());
    if (r == 1 && v == LanVersion()) return 1;
    return r == 1 ? 2 : r;
}

// this copy's version as the games list compares it, empty with no version check
const char* LanOwnVersion() { return LanVersion() ? LanVersion() : ""; }

// mechassault-recomp patch (j, 2026-12-18): the most players of the game this PC hosts or joined (its session key:
// XNetCreateKey's, else XNetRegisterKey's), from its announcements; -1 if none was seen
int LanGameMaxPlayers() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_ping.MaxPlayers(g_hosting ? g_hosted.data() : g_kid.data());
}

// mechassault-recomp patch (j, 2026-12-18): the title's network cleanup (XNetCleanup/WSACleanup, src/game/
// net_cleanup.cpp) as it leaves multiplayer: any of its sockets still open are closed, and what was learnt about the
// other PCs (the last remote, ports a NAT rewrote, public addresses) is forgotten, so nothing stays listening between
// multiplayer visits and the next games list starts clean. Returns how many sockets were still open.
size_t CloseLeftoverSockets() {
    size_t open = 0;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        open = g_sockets.size();
    }
    CloseSockets();
    g_remote = 0;
    {
        std::lock_guard<std::mutex> lock(g_nat_lock);
        g_nat.clear();
        g_public.clear();
    }
    if (open)
        LOGI("xnet: %zu of the title's sockets were still open at its network cleanup: closed", open);
    else
        LOGI("xnet: network cleanup: no sockets left open");
    return open;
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
    } else if (std::memcmp(HostPtr(a[0]), g_kid.data(), 8) == 0) {
        online::Left();  // mechassault-recomp patch: the joined session's key (Online Play leaves its game)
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
    // mechassault-recomp patch: in Online Play every address is a stand-in one, kept as it is (online.h)
    // Otherwise a private address that is not this PC's is a player behind a router elsewhere (internet co-op): the join
    // address, or the public one its packets came from. mechassault-recomp patch (j, 2026-12-11): unless it is on one
    // of this PC's own networks (the LAN, ZeroTier's private range) and players from the internet are off: a LAN game
    // took a LAN player for the last virtual LAN player seen
    if (online::Enabled()) {
    } else if (ina != g_local && Private(ina) && !g_instance) {
        uint32_t join = JoinAddress(), remote = g_remote;
        bool own;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            own = OwnNetwork(ina);
        }
        bool internet;
        {
            std::lock_guard<std::recursive_mutex> ui(app::UiLock());
            internet = app::Get().internet_peers;
        }
        if (join && !Private(join)) ina = join;
        else if (remote && (internet || !own)) ina = remote;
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
    if (!ina || ina == g_local || ina == Self()) {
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
    if (!g_pump_running) {  // mechassault-recomp patch: the pump starts with the first socket
        g_pump_running = true;
        std::thread(Pump).detach();
    }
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
    g_inbox.erase(a[0]);  // mechassault-recomp patch: Online Play's datagrams for it go with it
    g_arrived.notify_all();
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
    // mechassault-recomp patch: with Online Play a UDP socket's waiting bytes are its queue's. The guest's FIONREAD
    // is Winsock's number; on Linux the host's FIONREAD is another (the shim maps it in ioctlsocket)
    constexpr uint32_t kGuestFionread = 0x4004667F;
    if (a[1] == kGuestFionread && Queued(it->second)) {
        auto q = g_inbox.find(a[0]);
        W32(a[2], q == g_inbox.end() ? 0u : uint32_t(q->second.Bytes()));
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
    // from Nik's Android port (issue #20): MechAssault listens on TCP 1002 from its games list on; nobody ever connects,
    // and nothing checks what a stranger on the same network would send there: this PC only
    else if (!k.udp) at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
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
    return 0;
}
HLE_STDCALL(connect, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in to = GuestAddr(a[1]);
    // mechassault-recomp patch: Online Play sends a UDP socket's datagrams itself, so the host socket is not connected
    if (k.udp) {
        std::lock_guard<std::mutex> lock(g_lock);
        if (auto it = g_sockets.find(a[0]); it != g_sockets.end()) it->second.peer = to;
    }
    if (k.udp && online::Enabled()) return 0;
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
    // mechassault-recomp patch: sockets in the read set whose datagrams come from their queue (Online Play): readable
    // while it holds one, whatever their host socket says
    std::vector<uint32_t> queued;
    int total = 0;
    for (int i = 0; i < 3; i++) {
        FD_ZERO(&host[i]);
        if (!guest[i]) continue;
        uint32_t n = std::min(R32(guest[i]), kFdSetMax);
        for (uint32_t j = 0; j < n; j++) {
            uint32_t id = R32(guest[i] + 4 + 4 * j);
            Socket k = Find(id);
            if (k.s == INVALID_SOCKET) continue;
            if (i == 0 && Queued(k)) {
                queued.push_back(id);
                continue;
            }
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
    std::vector<uint32_t> ready;  // queued sockets holding a datagram
    if (!queued.empty()) {
        using Clock = std::chrono::steady_clock;
        const auto deadline = ptv ? Clock::now() + std::chrono::seconds(tv.tv_sec) + std::chrono::microseconds(tv.tv_usec)
                                  : Clock::time_point::max();
        auto any = [&] {
            ready.clear();
            for (uint32_t id : queued)
                if (auto it = g_inbox.find(id); it != g_inbox.end() && !it->second.Empty()) ready.push_back(id);
            return !ready.empty();
        };
        for (;;) {
            fd_set now[3] = {host[0], host[1], host[2]};
            if (total) {
                timeval zero{};
                r = ::select(0, guest[0] ? &now[0] : nullptr, guest[1] ? &now[1] : nullptr, guest[2] ? &now[2] : nullptr,
                             &zero);
                if (r < 0) return Fail(HostError());
            }
            std::unique_lock<std::mutex> lock(g_lock);
            const auto at = Clock::now();
            if (any() || r > 0 || at >= deadline) {
                for (int i = 0; i < 3; i++) host[i] = now[i];
                break;
            }
            // the host sockets are looked at again every 2 ms while some are in the sets; a queue wakes it at once
            auto wait = deadline - at;
            if (total) wait = std::min<Clock::duration>(wait, std::chrono::milliseconds(2));
            else wait = std::min<Clock::duration>(wait, std::chrono::seconds(1));
            g_arrived.wait_for(lock, wait, any);
        }
    } else if (!total) {
        if (ptv) Sleep(DWORD(tv.tv_sec * 1000 + tv.tv_usec / 1000));
    } else {
        r = ::select(0, guest[0] ? &host[0] : nullptr, guest[1] ? &host[1] : nullptr, guest[2] ? &host[2] : nullptr, ptv);
        if (r < 0) return Fail(HostError());
    }
    for (int i = 0; i < 3; i++) {
        if (!guest[i]) continue;
        uint32_t k = 0;
        if (i == 0)
            for (uint32_t id : ready) W32(guest[i] + 4 + 4 * k++, id);
        for (auto& [id, s] : used[i])
            if (FD_ISSET(s, &host[i])) W32(guest[i] + 4 + 4 * k++, id);
        W32(guest[i], k);
    }
    return uint32_t(r + int(ready.size()));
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
        WaitToRead(a[0], k, 50);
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
        // mechassault-recomp patch: with flags too (MSG_PEEK and the like, never seen from MechAssault): every UDP
        // datagram is checked before it reaches guest memory, so it is read as without them
        if (k.udp) {
            if (a[3]) LOG_FIRST(5, "xnet: recv %X with flags %X: read without them", a[0], a[3]);
            int err = 0, n;
            {
                std::lock_guard<std::mutex> lock(g_lock);
                n = Recv(a[0], k.s, {{a[1], a[2]}}, 0, 0, err);
            }
            if (n >= 0) return uint32_t(n);
            if (err != WSAEWOULDBLOCK || k.nonblocking) return Fail(err);
            WaitToRead(a[0], k, 50);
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
        // mechassault-recomp patch: a connected UDP socket's datagram goes through Send (Online Play)
        if (k.udp && online::Enabled()) return uint32_t(Send(a[0], k.s, static_cast<const uint8_t*>(HostPtr(a[1])), int(a[2]), nullptr));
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
        WaitToRead(sock, k, 50);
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
