// The relay server's rules (relay.h) on this PC alone, for tests on Windows: UDP on 127.0.0.1 and nowhere else.
//   local_relay [port [file]]   21100 without. file: every message it gets is written there, as the server sees it. It ends with its input (or Ctrl+C) and writes only counts.
// The server players use is Nikguy321's own program for Linux (relay_main.cpp there), with what it shuts itself in.
#include "../sockets.h"

#include <cstdio>
#include <cstring>

#include "../relay.h"

int main(int argc, char** argv) {
    using namespace net;
    const int port = argc > 1 ? std::atoi(argv[1]) : 21100;
    sys::Prepare();
    static sys::Socket s = sys::Open(AF_INET);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(uint16_t(port));
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s == sys::kNone || bind(s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) {
        std::fprintf(stderr, "local_relay: port %d is not free\n", port);
        return 1;
    }
    RelaySettings settings;
    sys::Random(settings.secret.data(), settings.secret.size());
    Relay relay(settings, sys::Random, [](void*, const Address& to, const uint8_t* data, size_t size) {
        sockaddr_storage out{};
        auto& a = reinterpret_cast<sockaddr_in&>(out);
        a.sin_family = AF_INET;
        a.sin_port = htons(to.port);
        std::memcpy(&a.sin_addr, to.ip.data() + 12, 4);
        sys::Send(s, data, size, out, sizeof(a));
    }, nullptr);
    std::FILE* seen = argc > 2 ? std::fopen(argv[2], "wb") : nullptr;
    std::printf("local_relay: 127.0.0.1:%d\n", port);
    std::fflush(stdout);
    sys::Waker waker;
    int64_t ticked = 0, said = sys::Now();
    int rooms = -1, players = -1;
    for (;;) {
        waker.Wait(s, 50);
        const int64_t now = sys::Now();
        for (int i = 0; i < 1024; i++) {
            uint8_t data[2048];
            sockaddr_storage from{};
            socklen_t n = sizeof(from);
            const int size = sys::Receive(s, data, sizeof(data), from, n);
            if (size < 0) break;
            const auto& a = reinterpret_cast<const sockaddr_in&>(from);
            Address who;
            who.ip = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
            std::memcpy(who.ip.data() + 12, &a.sin_addr, 4);
            who.port = ntohs(a.sin_port);
            if (seen) std::fwrite(data, 1, size_t(size), seen), std::fflush(seen);
            relay.Receive(who, data, size_t(size), now);
        }
        if (now - ticked < 250) continue;
        ticked = now;
        relay.Tick(now);
        if (relay.OpenRooms() == rooms && relay.Players() == players && now - said < 10000) continue;
        said = now;
        rooms = relay.OpenRooms();
        players = relay.Players();
        const Counts& c = relay.counts();
        std::printf("rooms %d, players %d, passed on %llu, junk %llu, strangers %llu, over the limit %llu, refused %llu\n", rooms,
                    players, (unsigned long long)c.passed, (unsigned long long)c.junk, (unsigned long long)c.strangers,
                    (unsigned long long)c.too_many, (unsigned long long)c.refused);
        std::fflush(stdout);
    }
}
