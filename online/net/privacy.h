// Private Connection's address checks on the game's side (the server repeats them: signal/src/sdp.ts).
//
// In Private mode the transport gathers relay candidates only (libjuice's relay policy, patched in:
// online/patches). These functions are the game's own second line: whatever leaves for the signalling
// server is rebuilt to carry nothing but the relay's address, and a description or candidate that is
// not a relay one is caught before it is sent.
#pragma once

#include <optional>
#include <string>

namespace online {

enum class Privacy { Private, Direct };

const char *PrivacyName(Privacy privacy);

// The candidate type of a candidate line ("candidate:..." or "a=candidate:..."): "host", "srflx",
// "prflx", "relay", or "" when it is not a candidate line.
std::string CandidateType(const std::string &line);

// A candidate line rebuilt as a relay candidate with only its relay address (related address 0.0.0.0
// port 0, no extensions), or nothing when it is anything else (host, reflexive, TCP, mDNS name).
std::optional<std::string> RelayCandidate(const std::string &line);

// A description with only relay candidates and no other address: the connection line's address is
// 0.0.0.0, the origin line's 127.0.0.1, RTCP address lines dropped.
std::string RelayOnlySdp(const std::string &sdp);

// Whether every candidate in a description is a relay one (true for a description with none).
bool SdpRelayOnly(const std::string &sdp);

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

// Whether this build's libjuice has the relay policy (online/patches): without it, Private mode
// would still send connectivity checks from the PC's own address, so it is refused.
constexpr bool kRelayPolicyBuilt = ONLINE_RELAY_POLICY != 0;

} // namespace online
