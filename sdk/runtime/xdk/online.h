// mechassault-recomp patch: System Link games over the internet, found through a game list service (tools/lobby).
// The game's own System Link screens do everything: a game hosted there is listed online with a join code, and a
// System Link search also asks every listed host and the one whose code is in the join box, so internet games show up
// in the same list as LAN ones. The list service only lists; the matches run between the players' PCs (xnet.cpp).
// Each PC learns how its router maps its game's ports (STUN, from the game's own sockets) and lists that mapping, so
// both PCs can send to each other first and most routers then let the other's packets in (hole punching), with no
// forwarded ports; the host's router is also asked to open them (UPnP).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace online {

struct Peer {
    uint32_t address = 0;  // IPv4, network order
    uint16_t port = 0;     // network order
    // its router's mapping of its game's UDP ports, local to public, network order (from its STUN requests); empty
    // when unknown (a router that keeps the ports as they are: UPnP, or forwarded by hand)
    std::vector<std::pair<uint16_t, uint16_t>> maps;
    // the public port (network order) its game's UDP port `local` is reached at
    uint16_t To(uint16_t local) const {
        for (const auto& [l, p] : maps)
            if (l == local) return p;
        return local;
    }
};

// Settings::online_games is on and there is a list service to use
bool Enabled();
// the UDP ports (network order) this copy's game has bound, and its LAN address: opened on the router while it hosts or
// searches; a list service on this PC (tools/lobby/local_lobby.py, for tests with --instance copies) lists the LAN
// address instead of the public one
void Ports(uint32_t local, const std::vector<uint16_t>& ports);
// the System Link session this PC hosts began or ended; port (network order) is the one it is listed with
void Hosting(bool on, uint16_t port);
// a System Link search broadcast to this port (network order): the listed games it should also reach, from the last
// list fetched (searching keeps it fresh and lists this PC as searching, at that port); none while this PC hosts (its
// broadcasts are its game's announcements)
std::vector<Peer> Hosts(uint16_t port);
// while this PC hosts: the PCs searching online that its game's announcements should also reach (MechAssault's host
// announces its game by broadcast and does not answer searches, so a searcher past the LAN has to be told of)
std::vector<Peer> Searchers();
// this PC's public IPv4 address as the list service sees it, network order; 0 while unknown
uint32_t PublicAddress();
// at startup: ask the list service once, so the public address is known by the time System Link needs it
void Prepare();

// hole punching (xnet.cpp's network thread): true while this PC hosts or searches online
bool Active();
// the public STUN servers (0 and 1) the game's ports ask how the router maps them; false while not yet resolved
bool StunServer(int i, Peer& server);
// STUN server i answered for the game's UDP port local: the router maps it to address:port (all network order)
void NoteMapping(uint16_t local, uint32_t address, uint16_t port, int server);
// the PCs to send to first, from every game port to the public port it maps to on theirs: while hosting the PCs
// searching, while searching the games listed and the one the join box's code names
std::vector<Peer> PunchTargets();

// join codes: four letters and digits a host's game gets from the list service ("K7QX"); a player types one in the join
// box (F1 > Network) in place of an address
bool IsCode(const std::string& text);
// the code of the game this PC hosts; empty while it hosts none, or before the service answers
std::string HostCode();
// the game the join box's code names, address 0 until the list service has found it
Peer JoinHost();
// a line on the join box's code for F1 ("Found the game with code K7QX"), empty when the box holds no code
std::string JoinStatus();

}  // namespace online
