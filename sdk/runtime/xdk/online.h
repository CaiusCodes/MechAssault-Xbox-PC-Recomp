// mechassault-recomp patch: Online Play, System Link games over the internet by invitation (online/README.md). The
// game's Multiplayer menu offers it in place of Xbox Live (src/game/multiplayer_menu.cpp) and its own screens do the
// rest (src/game/online_menu.cpp): a host's game gets a code that its Staging screen shows, and a player who types
// that code in the game's keyboard screen sees that one game in the game's own System Link games list and joins it.
// While it is chosen, the title's System Link datagrams go to the other players of its game over encrypted peer
// connections (online/net, libdatachannel) instead of the LAN; the signalling server (online/signal) only finds a
// room by its code and introduces its players. Nothing reaches the title from the LAN meanwhile, and System Link and
// Local Xbox stay as they were.
//
// No game ever sees a real address: each PC picks a stand-in address at random each run (10.x.y.z), its title uses
// that as its own, and the others' titles see that for it. A host's PC asks its own game for the announcement its
// search answer carries and gives it its room; a searching PC answers its game's searches with the announcement of
// the game its code found, fitted to each search (GameInfo::answer_search). Sending to that game's stand-in address
// joins it.
//
// Direct Connection only: the other players see this PC's IP address, so nothing is sent until the player has read
// and accepted a warning once (Settings::online_direct), which the game's own Online Play screen shows.
#pragma once

#include <cstdint>
#include <string>

namespace online {

// Online Play's switch: the public signalling server (online/signal) this build uses. Empty, Online Play is off for
// players: the Multiplayer menu shows it greyed out under LOCAL and LAN / VIRTUAL LAN, and setup and the F1 menu leave
// it out (j 2026-12-11: ship without it, turn it on later). Set it to the deployed server's wss:// address to turn
// Online Play on; once it is on, the server's own emergency switch can pause it for every player. A tester's
// settings.toml lobby_url still turns it on for that PC alone, in a build made with -DMECHASSAULT_ONLINE=ON (off by
// default since j 2026-12-18: the standard build has no Online Play at all).
inline constexpr char kServer[] = "";

// what the signalling server said last (GET /v1/info)
enum class ServiceState { Unknown, Ready, Unreachable, Paused, Update };

// a typed code's lookup (LookUp), for the game's own messages
enum class Lookup {
    None,         // no code
    Waiting,      // asked, or its room's game has not announced itself yet
    Found,        // its game answers the title's searches
    NoRoom,       // no room has that code
    Closed,       // its room closed (the host left its Staging), or ran out of time
    Full,         // every seat taken
    Started,      // its game is under way and takes no more players
    Version,      // another version of the game, or other downloadable content
    Limit,        // too many tries from this address: a minute's wait
    Paused,       // Online Play is paused (the server's emergency switch)
    Update,       // this build is too old to play online
    Unreachable,  // no answer from the server
    NoAnswer,     // the room is there, but its host's game never announced itself
    Removed,      // its host sent this player out, or blocked him (a relay server only)
    Failed,       // anything else
};

// Online Play can be offered: this build has it, the title supports it (GameInfo::online_compat), Settings::
// online_games is on and there is a server to use
bool Offered();
// the player chose Online Play (true) or System Link or Local Xbox (false) in the game's Multiplayer menu
void Choose(bool internet);
// Online Play is offered and chosen: the title's System Link traffic goes over the internet, not the LAN
bool Enabled();

// xnet.cpp's side, while Enabled:
// this PC's stand-in address (network order), the same all run
uint32_t StandIn();
// a datagram the title sent from its UDP port src_port to address:port (address network order, INADDR_BROADCAST for a
// broadcast; ports the title's own numbers, host order): carried to the other players of its game
void Send(uint16_t src_port, uint32_t address, uint16_t port, const uint8_t* data, int size);
// the session this PC hosts began or ended (XNetCreateKey, XNetUnregisterKey)
void Hosting(bool on);
// the title left the session it joined (XNetUnregisterKey of a key it registered)
void Left();

// the game's own Online Play screens' side (src/game/online_menu.cpp):
// the code of the game this PC hosts, once the server gave it one; "" before and once it ends
std::string HostCode();
// this PC hosts a game (its title made a session key): Staging shows its code
bool HostingNow();
// a code the player typed (upper case, as the server's ids.ts makes them): looked up, and the game it finds is the one
// the title's searches see; "" forgets it
void LookUp(const std::string& code);
Lookup LookupState();
// through a relay server only (online_relay.cpp). Waiting, because its host's game stands still (an Android phone's, behind another
// app); and the host's game of the match joined last fell silent without a word that it left: it may come back
bool HostAway();
bool HostLost();
// the host of a match over a relay server sends a player out, by his stand-in address (network order): he is not let in
// again as long as the code lasts. block: nor in any match this PC hosts later (name: for the list of those). False: he is
// gone, or has not finished coming in
bool CanRemove();
bool Remove(uint32_t address, const std::string& name, bool block);
// the host of the match joined last sent this player out
bool WasRemoved();
// the program ends: the match it hosts or plays in is left at once
void Goodbye();
// the game restarts itself: this copy says nothing more, and the new one takes its place in the match (kernel::Relaunch)
void HandOver();
// what the signalling server said last
ServiceState ServerState();
// this process is the game restarting itself (a quick reboot after a match: kernel::Relaunch) out of Online Play:
// true once, with the code the player last typed ("" if none), so the game's screens can go back to Online Play's
// instead of System Link's games list, where the restart lands (j 2026-12-15). The host's next game asks the
// server for its last code again (room.ts REOPEN_MS), so the players it invited keep the same one
bool Resumed(std::string& code, bool& host);
// a short value that lives through the game's restart (the host's New Game choices); "" if none
void KeepForRestart(const char* name, const std::string& value);
// this process is the game restarting itself (kernel::Relaunch, after a match or a mission)
bool Relaunched();
std::string KeptFromRestart(const char* name);  // host: it was hosting, else joining by code
// Direct Connection's warning was accepted (Settings::online_direct); AcceptDirect saves it
bool DirectAccepted();
void AcceptDirect();

// F1 > Network: Online Play's rows (its Direct Connection switch and what Online Play is doing)
void MenuRows();
// Direct Connection's warning waits for the player (the F1 menu opens on its page for it); a new number for each time
// it is asked
int Asking();
// the player closed the menu without answering it: not now
void NotNow();

}  // namespace online

namespace xnet {
// Online Play's datagram from address:port (network order address, host order port) to the title's UDP port `port`
// (its own number): handed to the title's socket on that port (xnet.cpp)
void Inject(uint16_t port, uint32_t address, uint16_t from_port, const uint8_t* data, int size);
// the game Online Play carried ended or was left: datagrams of its players the title has not read are dropped
void ClearOnline();
}  // namespace xnet
