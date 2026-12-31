// Grinder+ (src/game/grinder_plus.cpp): the options of a game, shared by the match, the menus and the best waves.
#pragma once
#include <cstdint>
#include <string>

struct X86Context;

namespace mechassault::plus {

// the choices of Options::field (j 2026-12-31, issue #8: more than 12 at once)
inline constexpr int kFieldSizes[] = {12, 16, 20, 24};

struct Options {
    enum Respawn { kNever, kEachWave, kAlways };
    enum Repairs { kNone, kHalf, kFull };
    int start = 1;       // the first wave, 1 to 63
    int enemies = 2;     // 'Mechs in wave 1, 1 to 15; each wave has one more
    int difficulty = 1;  // 0 easy, 1 normal, 2 hard, 3 extreme
    int respawn = kEachWave;
    int repairs = kFull;  // after each wave
    int bosses = 2;       // 0 none, 1 every 10th wave, 2 every 5th, 3 every 3rd
    int mechs = 0;        // 0 light ones first, heavier with each wave; 1 any of the arena's ten from wave 1
    int field = 0;        // the most enemies on the field at once: an index into kFieldSizes
    uint32_t Pack() const;
    static bool Unpack(uint32_t v, Options& o);  // false when it is not Grinder+'s number
};

bool Playing();  // a Grinder+ level is being played
int BestWave(const std::string& map, const Options& o);  // the last wave cleared there with these options, 0 if none
std::string Say(const char* en, const char* de, const char* fr);  // in the game's language

// the menus (src/game/grinder_plus_menu.cpp)
bool HostChose(Options& o);  // New Game was left with Grinder+ chosen, and with these options

}  // namespace mechassault::plus
