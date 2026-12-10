// mechassault-recomp patch: Online Play, System Link games over the internet (online/README.md). The game's
// Multiplayer menu offers it in place of Xbox Live (src/game/multiplayer_menu.cpp), and the game's own System Link
// screens do everything: while it is chosen, the title's System Link datagrams go to the other players of its game
// over encrypted peer connections (online/net, libdatachannel) instead of the LAN, and its search for games is
// answered from the signalling server's list (online/signal). Nothing reaches the title from the LAN meanwhile, and
// System Link and Local Xbox stay as they were.
//
// No game ever sees a real address: each PC picks a stand-in address at random each run (10.x.y.z), its title uses
// that as its own, and the others' titles see that for it. A host's PC asks its own game for the announcement its
// search answer carries and lists it; a searching PC answers its game's searches with the listed games'
// announcements, fitted to each search (GameInfo::answer_search). Sending to a listed game's stand-in address joins
// it.
//
// Direct Connection only while the server offers no relay: the other players see this PC's IP address, so it waits
// until the player has read and accepted a warning once (Settings::online_direct, F1 > Network). Online Play never
// moves a player from a Private Connection to a Direct one.
#pragma once

#include <cstdint>

namespace online {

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

// F1 > Network: Online Play's rows (Direct Connection's warning while it waits for an answer, then its switch and
// what Online Play is doing)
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
