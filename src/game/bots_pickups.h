// AI bots in multiplayer: pick-ups (src/game/bots_pickups.cpp, docs/BOTS.md). Only in a match with bots, on the PC that
// drives them; nothing here acts on the campaign, Grinder, Grinder+ or a match without bots.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

struct X86Context;

namespace mechassault::bots {

// what a pick-up gives (MAPowerUp's fields, see bots_pickups.cpp)
enum PickupKind : int { kRepair, kEnergy, kBallistic, kMissile, kAmmo, kCloak, kOtherPickup, kPickupKinds };
const char* PickupName(int kind);

struct Pickup {
    uint32_t id = 0;     // the MAPowerUp's entity id (+0x28); 0 for a respawn spot with nothing on it
    uint32_t obj = 0;    // the MAPowerUp itself while it is there
    int kind = kOtherPickup;
    int amount = 0;      // repair: hit points for each part (-1 all); an upgrade: levels
    float at[3] = {};
    bool up = false;     // there to take now
    bool spot = false;   // at an arena respawn spot (MACrateGenerator); else dropped by a 'Mech or building
    double until = 0;    // up: the game time it runs out (it blinks away); not up: when the spot fills again
};

// the level's pick-ups and respawn spots, read again at most every half second (an empty list outside a bot match)
const std::vector<Pickup>& Pickups(X86Context& ctx);

// what a bot is weighing up
struct PickupAsk {
    uint32_t mech = 0;
    float at[3] = {};
    int skill = 1;                               // 0 easy to 3 expert
    bool fighting = false;                       // hit in the last seconds, or shooting at a foe it sees
    std::vector<std::array<float, 3>> foes;      // where the foes are that are up
};
// the pick-up worth going for now, or nullptr: one the 'Mech would take (the game's own test), near enough for what
// it gives, not past a foe, not one another bot is nearer and already after
const Pickup* ChoosePickup(X86Context& ctx, const PickupAsk& ask);

// for bots_move.cpp's retreat (SetRetreatGoal): the nearest repair the 'Mech would take, within 500 units, that no foe is
// nearer to or in the way of; false when there is none
bool PickupRetreatGoal(X86Context& ctx, uint32_t mech, const float at[3], float out[3]);

// bots.cpp: each frame of a bot match on the host (after the targets are given); the match's end; a new level
void PickupsFrame(X86Context& ctx, const std::vector<uint32_t>& players);
void PickupsEnd();
void PickupsForget();

}  // namespace mechassault::bots
