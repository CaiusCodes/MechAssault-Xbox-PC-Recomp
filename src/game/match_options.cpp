// Match options for multiplayer (Local split screen and LAN / Virtual LAN): longer limits, and every 'Mech from the
// start. Both releases (Rev 1 and the original 2002 one, which has Local games only); hooks at the end of
// config/mechassault.toml and config/2002/mechassault.toml.
//
// Limits. New Game (MAMenuNetNewGame) keeps the score limit and the time limit in two barrels (+0x130, +0x134: a vector
// of choices at +0x98, 0x18 bytes each, the value at +0xC). The game fills them from two zero-ended tables of numbers:
// scores 1, 3, 5, 7, 10, 15, 20, 25, 30, 40, 50 (Rev 1 0x371CF0, 2002 0x34AFC4), then its own "None" (value 0), and
// minutes 5, 10, 15 (0x371D20, 0x34AFF4), after a "None" for Grinder only. Each table's loop is replaced here by the
// same numbers and more after them, added with the barrel's own add (text, value, -1, 1); the game then goes on as
// before (its "None" for the score, its default for the type, chosen by value). A time limit of 0 is no time limit to
// the game itself (the session's "has a time limit" 0x1C3CB0 is value != 0, and Grinder plays with it), so the time
// barrel gets the game's "None" too. Every original value is still there and the defaults are the game's.
// The numbers are the match settings' own (type, points, players, minutes, ...): the session keeps them (0x1CC620),
// announces them to the other PCs as 64-bit numbers ("points", "timelimit") and every PC reads them back (0x1C7500,
// 0x1CCC01), so a joiner plays to the host's limits with nothing new on the wire. The end-of-match check (0x1C9980)
// compares the players' kills or score with the number, and the clock runs minutes * 60 seconds (0x1C4EF0); the HUD
// shows m:ss (0x85440), so 60:00 fits.
// Grinder has neither limit in the original (both rows hidden, and the session sets both to 0 for type 6, 0x1CC676):
// it ends when every player is down, so there is nothing to make longer. Grinder+ keeps its options in "points".
//
// 'Mechs. Each player's list of 'Mechs in Staging (Rev 1 0xD5430, reached from 0xD55E0, 0xD56D0, 0xD57A0; 2002 0xC8440
// and 0xC8560) leaves out the Ragnarok (0x6E2E) and the Ymir (0x7B92) unless that player's profile has a flag set by
// the campaign (+0x95 of 0x3B1FF8 / 0x3B0788; 2002 0x386260 / 0x3849F0). The flag is taken as set here, always: the
// list is made on each PC for its own players and never sent, so a host switch could not reach the joiners without a
// change to the messages, and the 'Mechs are on every disc. The profile itself is not changed, nor the campaign's own
// Select 'Mech (a list of its own, src/game/any_mech.cpp). Downloaded 'Mechs still need their pack in the host's
// rights ("user1"), which the same function checks after this flag.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace {

using kernel::R32;
using mechassault::ByRelease;

constexpr uint32_t kScoreRow = 0x130, kTimeRow = 0x134;  // New Game: the two barrels (both releases)
constexpr uint32_t kChoices = 0x98, kChoiceSize = 0x18, kChoiceValue = 0xC;
#define kAdd ByRelease(0xC1D60, 0xBC360)       // thiscall (barrel; wide text, value, -1, 1): one more choice
#define kGameText ByRelease(0x84D30, 0xCB1E0)  // cdecl (string id) -> the language's wide text
constexpr uint32_t kNone = 0x7D2C;             // "None", the game's word for no time limit (games list, Staging)

// the game's own numbers first, then ours
constexpr int kScores[] = {1, 3, 5, 7, 10, 15, 20, 25, 30, 40, 50, 60, 75, 100, 150, 200, 250};
constexpr int kMinutes[] = {5, 10, 15, 20, 30, 45, 60};

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }

uint32_t Count(uint32_t barrel) { return (R32(barrel + kChoices + 4) - R32(barrel + kChoices)) / kChoiceSize; }
bool Has(uint32_t barrel, uint32_t value) {
    for (uint32_t i = 0, n = Count(barrel); i < n && i < 1024; i++)
        if (R32(R32(barrel + kChoices) + i * kChoiceSize + kChoiceValue) == value) return true;
    return false;
}

// a wide text for the barrel to copy
uint32_t Wide(const std::u16string& s) {
    static uint32_t buf = 0;
    if (!buf && !(buf = mem::AllocSystem(256))) return 0;
    for (size_t i = 0; i < s.size() && i < 100; i++) kernel::W16(buf + 2 * uint32_t(i), uint16_t(s[i]));
    kernel::W16(buf + 2 * uint32_t(std::min<size_t>(s.size(), 100)), 0);
    return buf;
}

void Add(X86Context& ctx, uint32_t barrel, uint32_t text, uint32_t value) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = barrel;
    kernel::CallGuest(ctx, kAdd, {text, value, 0xFFFFFFFFu, 1});
    ctx.ecx = ecx;
}
void AddNumber(X86Context& ctx, uint32_t barrel, int n) {
    const std::string s = std::to_string(n);
    if (const uint32_t text = Wide(std::u16string(s.begin(), s.end()))) Add(ctx, barrel, text, uint32_t(n));
}

// tests: XBE_MATCH_TEST_TIME=<minutes> and XBE_MATCH_TEST_SCORE=<n> put that limit first in its list (a short match
// that ends by itself, at a number the game's own list does not have)
int TestValue(const char* name) {
    const char* e = std::getenv(name);
    const int n = e ? std::atoi(e) : 0;
    return n > 0 && n < 1000 ? n : 0;
}

// the row's choices in place of the game's table loop; the registers the game goes on with are kept
bool Fill(X86Context& ctx, uint32_t screen, bool time) {
    const uint32_t barrel = Ok(screen + kTimeRow, 4) ? R32(screen + (time ? kTimeRow : kScoreRow)) : 0;
    if (!Ok(barrel, 0x1A4)) return false;  // the game's own loop then
    const uint32_t eax = ctx.eax, ecx = ctx.ecx, edx = ctx.edx, ebx = ctx.ebx, esi = ctx.esi, edi = ctx.edi, ebp = ctx.ebp;
    if (time) {
        if (const int t = TestValue("XBE_MATCH_TEST_TIME"); t && !Has(barrel, uint32_t(t))) AddNumber(ctx, barrel, t);
        for (int m : kMinutes) AddNumber(ctx, barrel, m);
        // Grinder's list already starts with it
        if (!Has(barrel, 0)) Add(ctx, barrel, kernel::CallGuest(ctx, kGameText, {kNone}), 0);
    } else {
        if (const int t = TestValue("XBE_MATCH_TEST_SCORE"); t && !Has(barrel, uint32_t(t))) AddNumber(ctx, barrel, t);
        for (int s : kScores) AddNumber(ctx, barrel, s);
    }
    ctx.eax = eax, ctx.ecx = ecx, ctx.edx = edx, ctx.ebx = ebx, ctx.esi = esi, ctx.edi = edi, ctx.ebp = ebp;
    static bool logged[2] = {};
    if (!logged[time]) {
        logged[time] = true;
        LOGR("match options: New Game's %s limits: %u choices", time ? "time" : "score", Count(barrel));
    }
    return true;
}

}  // namespace

// New Game's time limits (Rev 1 0x93884 in 0x93830, edi the screen; 2002 0x90FC4 in 0x90F70): true goes on past the
// game's loop (0x938E2; 0x91022)
bool MechAssaultMatchTimes(X86Context& ctx, uint8_t*) { return Fill(ctx, ctx.edi, true); }

// New Game's score limits as it opens (Rev 1 0x940EE, 2002 0x916DE, esi the screen) and, Rev 1 only, as a game type is
// picked (0x93CF0, esi): true goes on to where the game adds its "None" (0x9414A, 0x9173A; 0x93D56)
bool MechAssaultMatchScores(X86Context& ctx, uint8_t*) { return Fill(ctx, ctx.esi, false); }

// a player's list of 'Mechs (Rev 1 0xD5430 as it is entered: the campaign's flag is its sixth argument, a byte)
void MechAssaultMatchMechs(X86Context& ctx, uint8_t*) { kernel::G<uint8_t>(ctx.esp + 0x18) = 1; }

// 2002: the first 'Mech (0xC849B, al the flag) and the next one (0xC85C8, cl)
void MechAssaultMatchMechsAl(X86Context& ctx, uint8_t*) { ctx.eax = (ctx.eax & ~0xFFu) | 1; }
void MechAssaultMatchMechsCl(X86Context& ctx, uint8_t*) { ctx.ecx = (ctx.ecx & ~0xFFu) | 1; }
