// mechassault-recomp: the shape of MechAssault's own System Link datagrams (datagram_check.cpp)
#pragma once
#include <cstdint>

namespace mechassault {

constexpr int kSearchSize = 17;         // a games list search
constexpr int kMaxAnnouncement = 512;  // a game's announcement, at most (the Online Play server's limit too)

// a datagram to the title's port (its own number) in the shape the game sends, or false to drop it (Rev 1)
bool DatagramOk(uint16_t port, const uint8_t* data, int size);
// a games list search, as the game sends one
bool SearchOk(const uint8_t* data, int size);
// a game's announcement, field by field: header, then the twelve fields every one has (numbers and short printable
// texts, the mission's file a plain path), each tag once and in order
bool AnnouncementOk(const uint8_t* data, int size);
bool GameMessageOk(const uint8_t* data, int size);

}  // namespace mechassault
