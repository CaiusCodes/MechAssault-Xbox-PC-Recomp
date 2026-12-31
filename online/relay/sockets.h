// What session.cpp needs of the system: a UDP socket that never waits, something to wake its thread with, chance and a
// clock that goes on while the computer sleeps. Winsock on Windows, POSIX elsewhere.
#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <cstdlib>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)  // mstcpip.h has it for some targets only
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#endif

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace net::sys {

#ifdef _WIN32
using Socket = SOCKET;
inline constexpr Socket kNone = INVALID_SOCKET;
inline void Close(Socket s) { closesocket(s); }
inline void Prepare() {
    static const int once = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d);
    }();
    (void)once;
}
inline Socket Open(int family) {
    const Socket s = WSASocketW(family, SOCK_DGRAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == kNone) return s;
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    // or a server that is not there makes every later receive fail, once for each message sent to it
    BOOL off = FALSE;
    DWORD n = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &n, nullptr, nullptr);
    return s;
}
inline bool Refused() {  // the last send: the network is another one, perhaps; false for "not now"
    const int e = WSAGetLastError();
    return e != WSAEWOULDBLOCK && e != WSAEINTR && e != WSAENOBUFS;
}
inline int Receive(Socket s, uint8_t* data, size_t size, sockaddr_storage& from, socklen_t& n) {
    const int r = recvfrom(s, reinterpret_cast<char*>(data), int(size), 0, reinterpret_cast<sockaddr*>(&from), &n);
    // one longer than any of ours is an error here, not a shorter one: passed over like it, not the end of what waits
    return r < 0 && WSAGetLastError() == WSAEMSGSIZE ? 0 : r;
}
inline int Send(Socket s, const uint8_t* data, size_t size, const sockaddr_storage& to, socklen_t n) {
    return sendto(s, reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&to), n);
}
inline void Random(void* out, size_t size) {
    if (BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), ULONG(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) std::abort();
}
inline int64_t Now() {  // the performance counter goes on while Windows sleeps
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// an event that a socket sets too, so that one wait has both
class Waker {
public:
    Waker() : event_(WSACreateEvent()) {}
    ~Waker() { WSACloseEvent(event_); }
    void Wake() { WSASetEvent(event_); }
    void Wait(Socket s, int ms) {
        if (s != kNone) WSAEventSelect(s, event_, FD_READ);  // set again each time: at once when something waits already
        WSAWaitForMultipleEvents(1, &event_, FALSE, DWORD(ms), FALSE);
        WSAResetEvent(event_);
    }

private:
    WSAEVENT event_;
};
#else
using Socket = int;
inline constexpr Socket kNone = -1;
inline void Close(Socket s) { close(s); }
inline void Prepare() {}
inline Socket Open(int family) {
    const Socket s = socket(family, SOCK_DGRAM, 0);
    if (s < 0) return kNone;
    fcntl(s, F_SETFL, O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    return s;
}
inline bool Refused() { return errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ENOBUFS; }
inline int Receive(Socket s, uint8_t* data, size_t size, sockaddr_storage& from, socklen_t& n) {
    return int(recvfrom(s, data, size, 0, reinterpret_cast<sockaddr*>(&from), &n));
}
inline int Send(Socket s, const uint8_t* data, size_t size, const sockaddr_storage& to, socklen_t n) {
    return int(sendto(s, data, size, 0, reinterpret_cast<const sockaddr*>(&to), n));
}
inline void Random(void* out, size_t size) {
    static const int f = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    for (auto* p = static_cast<uint8_t*>(out); size;) {
        const ssize_t n = read(f, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) std::abort();  // never in practice; without it every device would have the same key
        p += n;
        size -= size_t(n);
    }
}
inline int64_t Now() {
    timespec t{};
#ifdef CLOCK_BOOTTIME
    clock_gettime(CLOCK_BOOTTIME, &t);
#else
    clock_gettime(CLOCK_MONOTONIC, &t);
#endif
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}
class Waker {
public:
    Waker() {
        if (pipe(ends_) == 0)
            for (const int f : ends_) {
                fcntl(f, F_SETFL, O_NONBLOCK);
                fcntl(f, F_SETFD, FD_CLOEXEC);
            }
    }
    ~Waker() {
        for (const int f : ends_)
            if (f >= 0) close(f);
    }
    void Wake() {
        const char c = 0;
        if (write(ends_[1], &c, 1) < 0) return;  // full: it is awake as it is
    }
    void Wait(Socket s, int ms) {
        pollfd p[2] = {{ends_[0], POLLIN, 0}, {s, POLLIN, 0}};
        poll(p, s >= 0 ? 2 : 1, ms);
        for (char drop[64]; read(ends_[0], drop, sizeof(drop)) > 0;) {}
    }

private:
    int ends_[2] = {-1, -1};
};
#endif

}  // namespace net::sys
