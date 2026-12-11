// What a peer may send this PC to connect to (the server repeats the checks: signal/src/sdp.ts): UDP
// candidates with IP addresses, never names to look up, and no address no peer can be at. Players
// connect to each other's own addresses (the game warns them once that the others see theirs); the
// relay-only Private Connection of the research is on the archive/online-public-list-relay branch.
#pragma once

#include <optional>
#include <string>

namespace online {

// The candidate type of a candidate line ("candidate:..." or "a=candidate:..."): "host", "srflx",
// "prflx", "relay", or "" when it is not a candidate line.
std::string CandidateType(const std::string &line);

// A peer's candidate the transport may use: UDP, with an IP address rather than a name. A name would
// make this PC look it up, and the lookup reaches a DNS server the peer may run, which learns this
// player's resolver (and, through EDNS client subnet, often their network). Nothing otherwise.
// allowLoopback: the local tests only (every test player on 127.0.0.1); a game never sets it.
std::optional<std::string> UsableRemoteCandidate(const std::string &line, bool allowLoopback = false);

// An address no peer can be at (unspecified, loopback, multicast, reserved or broadcast, also as IPv4-mapped IPv6),
// or not an address: a candidate naming one is not used (UsableRemoteCandidate).
bool NeverAPeer(const std::string &address, bool allowLoopback = false);

// A peer's description with its unusable candidates taken out and at most maxCandidates left.
std::string UsableRemoteSdp(const std::string &sdp, size_t maxCandidates, bool allowLoopback = false);

} // namespace online
