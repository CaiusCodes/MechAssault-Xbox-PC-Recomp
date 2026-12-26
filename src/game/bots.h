// AI bots in multiplayer matches (src/game/bots.cpp, bots_menu.cpp; docs/BOTS.md): what the match, the menus and the
// saved choices share.
#pragma once
#include <cstdint>
#include <string>

struct X86Context;

namespace mechassault::bots {

struct Options {
    int count = 0;       // bots in the match, 0 to 7 (fewer when people take the places)
    int skill = 1;       // 0 easy, 1 normal, 2 hard, 3 expert
    int red = -1;        // in a team game: bots on the first team, the rest on the second; -1: share them out
    uint32_t Pack() const;                     // 0 with no bots
    static bool Unpack(uint32_t v, Options& o);  // false when it is not this feature's number
};

constexpr int kMostPlayers = 8;  // the game's own limit, people and bots together

bool TypeHasBots(uint32_t type);  // a game type bots can play
bool TeamType(uint32_t type);     // a game type played in teams
std::string Say(const char* en, const char* de, const char* fr);  // in the game's language

// the host's choice, kept between runs (settings\bots.toml)
Options Chosen();
void Choose(const Options& o);

// the match being played (src/game/bots.cpp)
bool Active();  // this level has bots in it
bool Drives(uint32_t obj);  // obj is a bot's 'Mech this PC drives

}  // namespace mechassault::bots
