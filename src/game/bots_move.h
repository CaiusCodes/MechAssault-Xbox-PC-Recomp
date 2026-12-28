// AI bots in multiplayer: going to a place, and breaking off a fight to get away (src/game/bots_move.cpp,
// docs/BOTS.md). Only for a bot's 'Mech this PC drives (bots::Drives); everything here does nothing otherwise.
#pragma once
#include <cstdint>
#include <vector>

struct X86Context;

namespace mechassault::bots {

// --- going to a place. The campaign AI walks the path we ask the game's own pathfinder for, over the map of ways, and
// keeps aiming and firing at a foe it sees on the way; it does not close in on that foe until the errand ends.
// Starts an errand to `at`, or keeps the one going there (within 20 units); false when there is no way there (no map,
// no place near, the pathfinder found nothing, or the bot got nowhere for a long time on the way).
bool MoveTo(X86Context& ctx, uint32_t mech, const float at[3]);
bool Moving(uint32_t mech);   // an errand is under way (not yet arrived)
bool Arrived(uint32_t mech);  // the errand reached its place (stays so until StopMove or the next MoveTo)
void StopMove(X86Context& ctx, uint32_t mech);  // the bot goes back to the game's AI (it asks its own way to its foe)

// --- breaking off: a badly hurt bot with a foe near walks away from its attackers to a safer place, and fights again
// when it is safe, cornered, or after a while. The place is ours unless a goal is given here (a repair, say): the
// function gets the bot's 'Mech and where it stands, and gives a place, or false to leave the choice to us.
using RetreatGoal = bool (*)(X86Context& ctx, uint32_t mech, const float at[3], float out[3]);
void SetRetreatGoal(RetreatGoal fn);
bool Retreating(uint32_t mech);

// --- what bots.cpp calls
struct WayPlace {  // a place on the map of ways: the game's node and where it is
    uint32_t node;
    float at[3];
};
std::vector<WayPlace> WaysReached(const float from[3]);  // every place on the piece of the map `from` is on (bots.cpp)
int Skill();                                             // 0 easy to 3 expert (bots.cpp)
void MoveFrame(X86Context& ctx, const std::vector<uint32_t>& players);  // each frame, after the targets are given
bool MoveHoldsStep(X86Context& ctx);  // in the AI's step check (0x1A19BC): a bot on an errand follows its path
void MoveEnd();                       // the match is over: the counts in the log
void MoveForget();                    // a new level

}  // namespace mechassault::bots
