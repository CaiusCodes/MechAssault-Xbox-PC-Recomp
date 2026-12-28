// AI bots in multiplayer: going to a place, and breaking off a fight to get away (docs/BOTS.md). The host only, and
// only for a bot's 'Mech it drives (bots::Drives): the campaign, Grinder, Grinder+ and matches without bots never get
// here (bots.cpp calls MoveFrame only in a match with bots, and the step check only answers for a bot on an errand).
//
// How the campaign AI walks. An AI (the 'Mech's +0xA8 call) moves by modes (AI +0x100, set through 0x1A55F0 (mode,
// 3)): 1 follows the path at AI +0x120 (begin, end, capacity, the place it is at +0x12C, the last place +0x130, the
// pathfinder +0x138), steering at each place (+0x150, its position copied to +0x104) and moving on to the next when it
// is near (0x1A4EF0); at the path's end it sets +0x158 and stands. 4 steers straight at +0x104. Its "Mech Attack"
// behaviour (0x1B64A0) runs every frame while it has a foe (+0x88): it fires when the foe is in sight and in range of
// its weapon (0x1A4FB0, 0x1B6A22), then picks how to move (states 0 to 5): close in, circle or back off from a foe it
// can shoot, or (state 4) walk the map of ways to it: with mode 1 under way it keeps walking whatever path is there,
// otherwise it asks the pathfinder (0x239400 on AI +0x120: from the place nearest itself to the place nearest the foe,
// over the ways object at AI +0x11C) and goes to mode 1. State 4 is also taken when its step check (0x1A1960, asked
// at 0x1B6AA1) says the ground ahead is no good.
//
// So a bot is sent to a place by asking the same pathfinder for a path to the place nearest it (on the piece of the
// map it stands on) and switching it to mode 1, and while the errand lasts its step check answers "no good" from the
// attack behaviour (MoveHoldsStep, at the existing hook 0x1A19BC): the behaviour keeps to state 4, so it walks our
// path, and it still aims and fires at a foe it sees, since that comes first. Whenever the game or the unstick help
// (bots.cpp Headway, Grinder+'s TurnBack) has put it out of mode 1 or onto another path, the path is asked again before
// the next update. At the end the bot is put in mode 4 and the behaviour asks its own way to its foe, as after any
// path. No new hook, no new movement code.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <unordered_map>
#include <vector>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/bots.h"
#include "game/bots_move.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault::bots {
namespace {

using kernel::R32;
using kernel::W32;

constexpr uint32_t kSession = 0x3B5770, kSessionVt = 0x337100;  // the network session: game type at +0x354
constexpr uint32_t kMechOf = 0xDDED0, kMechVt = 0x31FCA0;       // thiscall (player) -> its 'Mech
constexpr uint32_t kClear = 0x124E40;  // cdecl (from, to, entity, another, 3) -> nothing in the line between (both let through)
constexpr uint32_t kMoveOn = 0x1A56E0;  // thiscall (AI; 1, 0, 0): its movement for this frame, by its mode
constexpr uint32_t kMapOf = 0x142E60;                           // thiscall (ways object; 0 'Mechs, 1 the other) -> a map
constexpr uint32_t kFindPath = 0x239400;                        // thiscall (path; from place, to place, radius) -> found
constexpr uint32_t kSetMode = 0x1A55F0;                         // thiscall (AI; mode, 3)
constexpr uint32_t kStepFromAttack = 0x1B6AA6;                  // the attack behaviour's step check returns here

bool Ok(uint32_t va, uint32_t size) { return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1); }
float Float(uint32_t va) { return kernel::G<float>(va); }
uint32_t Bits(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}
uint32_t Call(X86Context& ctx, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}
double Now() { return kernel::G<double>(0x38D758); }
bool Place(uint32_t obj, float* xyz) {
    const uint32_t frame = Ok(obj, 0xA8) ? R32(obj + 0xA0) : 0;
    if (!Ok(frame, 0x78)) return false;
    const uint32_t body = R32(obj + 0xA4), at = Ok(body, 12) ? body : frame + 0x48;
    for (uint32_t i = 0; i < 3; i++) xyz[i] = Float(at + 4 * i);
    return true;
}
float Apart(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[2] - b[2]); }
bool Down(uint32_t mech) { return !Ok(mech, 0x8C4) || R32(mech + 0x8C0) != 0 || kernel::G<uint8_t>(mech + 0x81) != 0; }
bool Spectator(uint32_t mech) { return R32(mech + 0x4C0) == 0x16; }
uint32_t Id(uint32_t mech) { return R32(mech + 0x28); }
uint32_t Ai(X86Context& ctx, uint32_t mech) {
    const uint32_t ai = Call(ctx, R32(R32(mech) + 0xA8), mech, {});
    return Ok(ai, 0x160) ? ai : 0;
}
// The line between two places is clear (the game's own sight test, as the attack behaviour asks it from a 'Mech's eye at
// 8 units over its feet to its foe): `a` and `b` 12 units up, the two entities let through
constexpr float kEye = 12;
int rays = 0;
bool Clear(X86Context& ctx, const float* a, const float* b, uint32_t ent, uint32_t other) {
    const uint32_t esp = ctx.esp;
    ctx.esp -= 0x40;
    const uint32_t pa = ctx.esp + 0x10, pb = ctx.esp + 0x20;
    for (uint32_t i = 0; i < 3; i++)
        kernel::G<float>(pa + 4 * i) = a[i] + (i == 1 ? kEye : 0), kernel::G<float>(pb + 4 * i) = b[i] + (i == 1 ? kEye : 0);
    const bool r = (kernel::CallGuest(ctx, kClear, {pa, pb, ent, other, 3}) & 0xFF) != 0;
    ctx.esp = esp;
    rays++;
    return r;
}
// hit points and the most a 'Mech has (its damage object: +4 the most, +8 now)
float Share(uint32_t mech) {
    const uint32_t d = R32(mech + 0x1E4);
    if (!Ok(d, 0xC)) return 1;
    const int most = int(R32(d + 4)), hp = int(R32(d + 8));
    return most > 0 ? float(hp) / float(most) : 1;
}
int Hp(uint32_t mech) {
    const uint32_t d = R32(mech + 0x1E4);
    return Ok(d, 0xC) ? int(R32(d + 8)) : 0;
}
uint32_t GameType() {
    const uint32_t s = R32(kSession);
    return Ok(s, 0x700) && R32(s) == kSessionVt ? R32(s + 0x354) : 0;
}

struct Body {
    uint32_t mech;
    float at[3];
    bool bot;
};
std::vector<Body> Bodies(X86Context& ctx, const std::vector<uint32_t>& players) {
    std::vector<Body> out;
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        Body b{m, {}, Drives(m)};
        if (Ok(m, 0x8C8) && R32(m) == kMechVt && !Down(m) && !Spectator(m) && Place(m, b.at)) out.push_back(b);
    }
    return out;
}

// --- going to a place

constexpr float kSame = 20;      // a MoveTo within this of the errand's place keeps the errand
constexpr float kArrive = 40;    // near enough the place (or 30 of the place on the map nearest it)
constexpr float kHeadway = 30;   // and the errand gives up when the bot makes no more headway than this
constexpr double kGiveUp = 10;   // for this long (the unstick help in bots.cpp acts at 3, 5 and 7 s)
constexpr double kAskEvery = 0.25;  // the path is asked again at most this often
constexpr float kRadius = 2;        // the pathfinder's radius, as the game's own requests for an arena 'Mech

struct Errand {
    float goal[3];
    uint32_t node = 0;  // the place on the map of ways nearest the goal: the path's end
    float node_at[3];
    double asked = -100, began = 0, since = 0;
    float at[3];        // where it last made headway, and since when
    bool arrived = false, failed = false;
    int fails = 0;
};
std::unordered_map<uint32_t, Errand> errands;  // by 'Mech id
struct MoveCounts {
    int begun = 0, arrived = 0, failed = 0, asked = 0, held = 0, lone = 0;
} mc;

// the path to the errand's place, and mode 1 to follow it; false when there is none
bool Ask(X86Context& ctx, uint32_t mech, Errand& e) {
    const uint32_t ai = Ai(ctx, mech);
    const uint32_t db = ai ? R32(ai + 0x11C) : 0;
    const uint32_t map = Ok(db, 0xB8) ? Call(ctx, kMapOf, db, {0}) : 0;
    float me[3];
    if (!Ok(map, 0x3C) || !Place(mech, me)) return false;
    const std::vector<WayPlace> ways = WaysReached(me);
    if (ways.empty()) return false;
    const WayPlace *from = &ways[0], *to = &ways[0];
    float df = 1e30f, dt = 1e30f;
    for (const WayPlace& w : ways) {
        const float a = std::hypot(Apart(w.at, me), w.at[1] - me[1]), b = std::hypot(Apart(w.at, e.goal), w.at[1] - e.goal[1]);
        if (a < df) df = a, from = &w;
        if (b < dt) dt = b, to = &w;
    }
    e.node = to->node;
    std::copy(to->at, to->at + 3, e.node_at);
    mc.asked++;
    if (from == to) return true;  // there already: arrives on the next look
    W32(ai + 0x13C, map);
    Call(ctx, kFindPath, ai + 0x120, {from->node, to->node, Bits(kRadius)});
    if (R32(ai + 0x124) - R32(ai + 0x120) < 4) return false;
    W32(ai + 0x100, 4);  // out of mode 1, so that 0x1A55F0 starts the new path from its first place
    Call(ctx, kSetMode, ai, {1, 3});
    return R32(ai + 0x100) == 1;
}

void Release(X86Context& ctx, uint32_t mech) {  // back to the game's AI: it asks its own way to its foe
    if (const uint32_t ai = Ok(mech, 0x8C8) && R32(mech) == kMechVt && !Down(mech) ? Ai(ctx, mech) : 0; ai && R32(ai + 0x100) == 1) W32(ai + 0x100, 4);
}

void Errands(X86Context& ctx, const std::vector<Body>& up, double now) {
    for (auto it = errands.begin(); it != errands.end();) {
        Errand& e = it->second;
        const Body* me = nullptr;
        for (const Body& b : up)
            if (b.bot && Id(b.mech) == it->first) me = &b;
        if (!me) {  // down, or gone
            it = errands.erase(it);
            continue;
        }
        if (e.arrived || e.failed) {
            ++it;
            continue;
        }
        const uint32_t ai = Ai(ctx, me->mech);
        if (!ai) {
            ++it;
            continue;
        }
        const bool done = R32(ai + 0x100) == 1 && R32(ai + 0x130) == e.node && kernel::G<uint8_t>(ai + 0x158) != 0;
        if (Apart(me->at, e.goal) < kArrive || (e.node && Apart(me->at, e.node_at) < 30) || done) {
            e.arrived = true;
            mc.arrived++;
            Release(ctx, me->mech);
            ++it;
            continue;
        }
        if (Apart(me->at, e.at) > kHeadway || now < e.since) {
            std::copy(me->at, me->at + 3, e.at), e.since = now;
        } else if (now - e.since > kGiveUp) {
            e.failed = true;
            mc.failed++;
            LOG_FIRST(50, "bots: move: 'Mech %u got nowhere at (%.0f, %.0f) for %.0f s on the way to (%.0f, %.0f): given up", it->first, me->at[0],
                      me->at[2], kGiveUp, e.goal[0], e.goal[2]);
            Release(ctx, me->mech);
            ++it;
            continue;
        }
        // put out of its path (the unstick help asks again by mode 4; the attack behaviour leaves mode 1 at a path's
        // end, then asks its own to its foe): ours again
        if ((R32(ai + 0x100) != 1 || R32(ai + 0x130) != e.node) && now - e.asked > kAskEvery) {
            e.asked = now;
            if (!Ask(ctx, me->mech, e) && ++e.fails >= 3) {
                e.failed = true;
                mc.failed++;
                Release(ctx, me->mech);
            }
        }
        // With no foe (AI +0x88 0) the attack behaviour returns before it moves the 'Mech at all, so nothing walks the
        // path: its movement for the frame is called here, as that behaviour's walk-the-ways state calls it
        if (!e.failed && !R32(ai + 0x88) && R32(ai + 0x100) == 1) {
            Call(ctx, kMoveOn, ai, {1, 0, 0});
            mc.lone++;
        }
        ++it;
    }
}

// --- breaking off
//
// Every half second a bot under its share of hit points (kRetreatAt) that was just hit, or has a foe within 300 with a
// clear line to it, picks a place to go: a repair it would take that no foe is nearer to (the goal given by
// SetRetreatGoal: bots_pickups.cpp), else a place on its piece of the map of ways 60 to 450 units off, not nearer any
// foe, not towards or past them, near a teammate in a team game, and of the best 24 one the three nearest foes have no
// clear line to (the game's own sight test, 0x124E40; 0x124610, which bots.cpp calls Sees, measures distance only).
// Easy goes by distance from the nearest foe alone. It goes there by MoveTo, shooting back at whom it sees, and fights
// again when it is safe (no hit for 3 s, no foe within 250 and none within 450 with a clear line to it), cornered (a
// foe within 50, or no headway for 4 s), its foe is as hurt (FightOn), repaired, arrived, or after kRetreatFor. Not
// when it is the last two in a Last Man Standing type, nor (Normal and up) with a foe on top of it (within 110: turning
// its back only takes the shots there) or a foe it fights about as hurt as itself (FightOn); at most kPerLife times a
// life, and kCoolDown between. XBE_BOTS_RETREAT=0 (tests) counts the bots that would break off and lets them fight on.

constexpr float kRetreatAt[4] = {0.20f, 0.30f, 0.30f, 0.35f};  // share of hit points, by skill
constexpr double kRetreatFor[4] = {6, 10, 12, 14};              // seconds at most
constexpr int kPerLife[4] = {1, 2, 2, 2};
constexpr double kCoolDown = 12;
constexpr float kThreatNear = 300, kThreatsWithin = 700, kSafeFar = 450, kSafeNear = 250, kCornered = 50, kTooClose = 110;
constexpr double kStuckFor = 4;  // no headway (20 units) for this long, 3 s after it began: cornered
constexpr float kRunMin = 150, kRunMinHide = 60, kRunMax = 450;
constexpr size_t kLookAt = 24;  // places whose line of sight to the nearest 3 foes is tried

RetreatGoal g_goal = nullptr;

struct Flight {
    bool on = false;
    float goal[3] = {};
    double began = 0, until = 0, cool = 0, ended = -100;
    int used = 0;  // this life
    int hp = -1;
    double hurt = -100;
    float at[3] = {};
    double since = 0;
    float burst = 0;
    bool after = false;  // ended this life: a death soon after counts
    double trig = -100;  // when it last met the rule to break off
    uint32_t low = 0;    // a foe about as hurt as itself it fights on against (FightOn), and since when
    double low_since = -100;
};
std::unordered_map<uint32_t, Flight> flights;  // by 'Mech id
struct FlightCounts {
    int begun = 0, safe = 0, arrived = 0, cornered = 0, timeout = 0, noway = 0, healed = 0, duel = 0;
    int died = 0, died_after = 0, shots = 0, no_place = 0, hidden = 0, to_repair = 0;
    int trig = 0, d10 = 0, d20 = 0;
    int fought = 0, fight_on = 0, won = 0, lost = 0, neither = 0;  // kept fighting a foe as hurt; that foe went down first, it did, neither in 20 s  // a bot hurt and pressed enough to break off (retreating or not), and dying within 10, 20 s
    double secs = 0;
    double report = 0;
} fc;
double next_think = 0;

bool RetreatOn() {  // XBE_BOTS_RETREAT=0 (tests): the rule is counted, no bot breaks off
    static const bool on = [] {
        const char* v = std::getenv("XBE_BOTS_RETREAT");
        return !(v && v[0] == '0');
    }();
    return on;
}

bool LastMan() {
    const uint32_t t = GameType();
    return t == 9 || t == 1;
}

bool Choose(X86Context& ctx, const Body& me, const std::vector<const Body*>& foes, const std::vector<const Body*>& mates, bool wise,
            float* out, bool& hidden) {
    hidden = false;
    if (foes.empty()) return false;
    std::vector<const Body*> by_near(foes);
    std::sort(by_near.begin(), by_near.end(), [&](const Body* x, const Body* y) { return Apart(x->at, me.at) < Apart(y->at, me.at); });
    const Body* near = by_near[0];
    // where the foes are, the nearer weighing more
    float c[2] = {0, 0}, wsum = 0;
    for (const Body* f : foes) {
        const float w = 1.0f / std::max(50.0f, Apart(f->at, me.at));
        c[0] += f->at[0] * w, c[1] += f->at[2] * w, wsum += w;
    }
    c[0] /= wsum, c[1] /= wsum;
    const float to_c[2] = {c[0] - me.at[0], c[1] - me.at[2]};
    const float now_near = Apart(near->at, me.at);
    const std::vector<WayPlace> ways = WaysReached(me.at);
    struct Cand {
        const WayPlace* w;
        float score;
    };
    std::vector<Cand> cands;
    for (const WayPlace& w : ways) {
        const float d = Apart(w.at, me.at);
        if (d < (wise ? kRunMinHide : kRunMin) || d > kRunMax) continue;
        float score;
        if (!wise) {
            const float dn = Apart(w.at, near->at);
            if (dn < now_near + 60) continue;
            score = dn - 0.2f * d;
        } else {
            float nearest = 1e9f;
            for (const Body* f : foes) nearest = std::min(nearest, Apart(w.at, f->at));
            if (nearest < std::min(now_near + 30, 250.0f)) continue;  // not nearer to any of them (unless far from all)
            const float dx = w.at[0] - me.at[0], dz = w.at[2] - me.at[2];
            if (dx * to_c[0] + dz * to_c[1] > 0) continue;  // not towards them, nor past them
            score = std::min(nearest, 600.0f) - 0.6f * d;  // near and out of the way first: the line of sight decides below
            for (const Body* m : mates)
                if (Apart(m->at, w.at) < 200) {
                    score += 120;
                    break;
                }
        }
        cands.push_back({&w, score});
    }
    if (cands.empty()) return false;
    std::sort(cands.begin(), cands.end(), [](const Cand& x, const Cand& y) { return x.score > y.score; });
    const Cand* best = &cands[0];
    if (wise) {  // of the best few, one the nearest foes cannot see: behind a wall, a building, a bank
        float top = -1e30f;
        const size_t look = std::min<size_t>(cands.size(), kLookAt), against = std::min<size_t>(by_near.size(), 3);
        for (size_t i = 0; i < look; i++) {
            int seen = 0;
            for (size_t k = 0; k < against; k++) seen += Clear(ctx, by_near[k]->at, cands[i].w->at, by_near[k]->mech, me.mech);
            const float score = cands[i].score + (seen == 0 ? 400.0f : 150.0f * float(int(against) - seen) / float(against));
            if (score > top) top = score, best = &cands[i], hidden = seen == 0;
        }
    }
    std::copy(best->w->at, best->w->at + 3, out);
    return true;
}

// The foe it is fighting (its target, AI +0x88, or the nearest within 250) is about as hurt as itself (hit points no
// more than kAsHurt times its own share) and no other foe in good shape is within kSecondFoe: it fights on, as a
// person would to finish it. Normal and up; Easy only for a lone foe more hurt than itself
constexpr float kAsHurt = 1.2f, kSecondFoe = 250;
constexpr double kDuelFor = 20;
const Body* FightOn(const Body& me, uint32_t ai, const std::vector<const Body*>& foes, float share, int skill) {
    const uint32_t target = R32(ai + 0x88);
    const Body *low = nullptr, *nearest = nullptr;
    for (const Body* b : foes) {
        if (b->mech == target && Apart(b->at, me.at) < 450) low = b;
        if (!nearest || Apart(b->at, me.at) < Apart(nearest->at, me.at)) nearest = b;
    }
    if (skill < 1) {
        int close = 0;
        for (const Body* b : foes) close += Apart(b->at, me.at) < 400;
        return close == 1 && nearest && Apart(nearest->at, me.at) < 400 && Share(nearest->mech) + 0.05f < share ? nearest : nullptr;
    }
    if (!low || Share(low->mech) > kAsHurt * share + 0.02f) low = nearest && Apart(nearest->at, me.at) < kSecondFoe ? nearest : nullptr;
    if (!low || Share(low->mech) > kAsHurt * share + 0.02f) return nullptr;
    for (const Body* b : foes)
        if (b != low && Apart(b->at, me.at) < kSecondFoe && Share(b->mech) > kAsHurt * share + 0.02f) return nullptr;
    return low;
}

void End(X86Context& ctx, uint32_t mech, Flight& f, int& count, const char* why, double now) {
    count++;
    fc.secs += now - f.began;
    f.on = false;
    f.cool = now + kCoolDown;
    f.ended = now;
    f.after = true;
    StopMove(ctx, mech);
    LOG_FIRST(300, "bots: retreat: 'Mech %u stops after %.1f s: %s", Id(mech), now - f.began, why);
}

void Think(X86Context& ctx, const std::vector<Body>& up, double now) {
    const int s = std::clamp(Skill(), 0, 3);
    const bool last_man = LastMan();
    for (const Body& me : up) {
        if (!me.bot || (R32(me.mech + 4) & 0x30000)) continue;  // not ours, or not handed to the AI yet
        const uint32_t ai = Ai(ctx, me.mech);
        if (!ai) continue;
        Flight& f = flights[Id(me.mech)];
        const int hp = Hp(me.mech);
        if (f.hp >= 0 && hp < f.hp) f.hurt = now;
        f.hp = hp;
        const float share = Share(me.mech);
        const uint32_t side = R32(me.mech + 0x90);
        std::vector<const Body*> foes, mates;
        const Body* near = nullptr;
        for (const Body& b : up) {
            if (b.mech == me.mech) continue;
            if (R32(b.mech + 0x90) == side) {
                mates.push_back(&b);
                continue;
            }
            if (!near || Apart(b.at, me.at) < Apart(near->at, me.at)) near = &b;
            if (Apart(b.at, me.at) < kThreatsWithin) foes.push_back(&b);
        }
        int foes_up = 0;
        for (const Body& b : up) foes_up += b.mech != me.mech && R32(b.mech + 0x90) != side;
        const float dn = near ? Apart(near->at, me.at) : 1e9f;
        if (f.low) {  // the foe it fought on against: down first (won), or 20 s without either
            bool there = false;
            for (const Body& b : up) there = there || Id(b.mech) == f.low;
            if (!there) fc.won++, f.low = 0;
            else if (now - f.low_since > kDuelFor) fc.neither++, f.low = 0;
        }

        if (f.on) {
            const float burst = Float(ai + 0xE4);
            if (burst != f.burst) fc.shots++, f.burst = burst;
            if (Apart(me.at, f.at) > 20) std::copy(me.at, me.at + 3, f.at), f.since = now;
            bool seen = false;  // a foe within kSafeFar with a clear line to it
            if (now - f.hurt > 3 && dn > kSafeNear)
                for (const Body* b : foes)
                    if (!seen && Apart(b->at, me.at) < kSafeFar) seen = Clear(ctx, b->at, me.at, b->mech, me.mech);
            if (Arrived(me.mech)) {
                if (now - f.hurt > 2 && dn > 250) End(ctx, me.mech, f, fc.safe, "arrived, safe", now);
                else End(ctx, me.mech, f, fc.arrived, "arrived, still pressed", now);
            } else if (!Moving(me.mech)) {
                End(ctx, me.mech, f, fc.noway, "no way on", now);
            } else if (now - f.hurt > 3 && dn > kSafeNear && !seen) {
                End(ctx, me.mech, f, fc.safe, "safe", now);
            } else if (dn < kCornered || (now - f.began > 3 && now - f.since > kStuckFor)) {
                End(ctx, me.mech, f, fc.cornered, "cornered", now);
            } else if (share > kRetreatAt[s] + 0.2f) {
                End(ctx, me.mech, f, fc.healed, "repaired", now);
            } else if (const Body* low = FightOn(me, ai, foes, share, s); low && Apart(low->at, me.at) < 300) {
                End(ctx, me.mech, f, fc.fought, "its foe is as hurt: fights on", now);
                if (!f.low) fc.fight_on++, f.low = Id(low->mech), f.low_since = now;
            } else if (last_man && foes_up <= 1) {
                End(ctx, me.mech, f, fc.duel, "the last two", now);
            } else if (now > f.until) {
                End(ctx, me.mech, f, fc.timeout, "time", now);
            }
            continue;
        }
        if (f.after && now - f.ended > 10) f.after = false;
        if (share >= kRetreatAt[s] || share <= 0 || now < f.cool || f.used >= kPerLife[s] || !near) continue;
        const bool pressed = now - f.hurt < 3 || (dn < kThreatNear && Clear(ctx, near->at, me.at, near->mech, me.mech));
        if (!pressed || foes.empty()) continue;
        if (s >= 1 && dn < kTooClose) continue;  // on top of it: turning its back only takes the shots there

        if (last_man && foes_up <= 1) continue;  // the last two: getting away decides nothing
        if (const Body* low = FightOn(me, ai, foes, share, s)) {  // its foe is as hurt: finish it
            if (!f.low) fc.fight_on++, f.low = Id(low->mech), f.low_since = now;
            continue;
        }
        fc.trig++;
        f.trig = now;
        if (!RetreatOn()) {  // the control (XBE_BOTS_RETREAT=0): counted as if it had broken off, and fights on
            f.cool = now + kCoolDown, f.used++;
            continue;
        }
        float goal[3];
        bool hidden = false, repair = g_goal && g_goal(ctx, me.mech, me.at, goal), has = repair;
        if (!has) has = Choose(ctx, me, foes, mates, s >= 1, goal, hidden);
        if (!has) {
            fc.no_place++;
            f.cool = now + 3;  // cornered already: look again in a while
            continue;
        }
        if (!MoveTo(ctx, me.mech, goal)) {
            fc.no_place++;
            f.cool = now + 3;
            continue;
        }
        f.on = true;
        f.began = now;
        f.until = now + kRetreatFor[s];
        f.used++;
        std::copy(goal, goal + 3, f.goal);
        std::copy(me.at, me.at + 3, f.at);
        f.since = now;
        f.burst = Float(ai + 0xE4);
        fc.begun++;
        fc.hidden += hidden;
        fc.to_repair += repair;
        LOG_FIRST(300, "bots: retreat: 'Mech %u at %.0f%% with %zu foes near (nearest %.0f) goes from (%.0f, %.0f) to (%.0f, %.0f)%s", Id(me.mech),
                  share * 100, foes.size(), dn, me.at[0], me.at[2], goal[0], goal[2], repair ? ", a repair" : hidden ? ", out of their sight" : "");
    }
}

void Report(const char* when) {
    LOGI("bots: retreats %s: %d hurt and pressed (%s), %d of them dead within 10 s, %d within 20 s; %d begun (%d to a repair, %d out of "
         "sight, %d times no place or way to go); ended %d safe, %d arrived still pressed, %d cornered, %d out of time, %d no way, %d "
         "repaired, %d last two, %d foe as hurt; %d died retreating, %d within 10 s after; %.1f s each, %d bursts fired retreating; %d sight lines; moves "
         "%d, %d arrived, %d given up, %d paths asked, %d steps held, %d frames walked with no foe; fought on against a foe as hurt %d "
         "times: that foe down first %d, the bot first %d, neither in 20 s %d",
         when, fc.trig, RetreatOn() ? "retreat on" : "retreat off", fc.d10, fc.d20, fc.begun, fc.to_repair, fc.hidden, fc.no_place, fc.safe,
         fc.arrived, fc.cornered, fc.timeout, fc.noway, fc.healed, fc.duel, fc.fought, fc.died, fc.died_after,
         fc.secs / std::max(1, fc.safe + fc.arrived + fc.cornered + fc.timeout + fc.noway + fc.healed + fc.duel + fc.fought + fc.died), fc.shots, rays,
         mc.begun, mc.arrived, mc.failed, mc.asked, mc.held, mc.lone, fc.fight_on, fc.won, fc.lost, fc.neither);
}

}  // namespace

bool MoveTo(X86Context& ctx, uint32_t mech, const float at[3]) {
    if (!Drives(mech) || Down(mech)) return false;
    const uint32_t id = Id(mech);
    if (auto it = errands.find(id); it != errands.end() && Apart(it->second.goal, at) < kSame && std::fabs(it->second.goal[1] - at[1]) < 60)
        return !it->second.failed;
    Errand e;
    std::copy(at, at + 3, e.goal);
    e.began = e.since = e.asked = Now();
    if (!Place(mech, e.at)) return false;
    if (!Ask(ctx, mech, e)) {
        errands.erase(id);
        return false;
    }
    errands[id] = e;
    mc.begun++;
    return true;
}
bool Moving(uint32_t mech) {
    const auto it = Ok(mech, 0x2C) ? errands.find(Id(mech)) : errands.end();
    return it != errands.end() && !it->second.arrived && !it->second.failed;
}
bool Arrived(uint32_t mech) {
    const auto it = Ok(mech, 0x2C) ? errands.find(Id(mech)) : errands.end();
    return it != errands.end() && it->second.arrived;
}
void StopMove(X86Context& ctx, uint32_t mech) {
    if (!Ok(mech, 0x2C)) return;
    const auto it = errands.find(Id(mech));
    if (it == errands.end()) return;
    const bool going = !it->second.arrived && !it->second.failed;
    errands.erase(it);
    if (going) Release(ctx, mech);
}
void SetRetreatGoal(RetreatGoal fn) { g_goal = fn; }
bool Retreating(uint32_t mech) {
    const auto it = Ok(mech, 0x2C) ? flights.find(Id(mech)) : flights.end();
    return it != flights.end() && it->second.on;
}

void MoveFrame(X86Context& ctx, const std::vector<uint32_t>& players) {
    const double now = Now();
    const bool think = now >= next_think || now < next_think - 5;
    if (errands.empty() && !think) return;
    const std::vector<Body> up = Bodies(ctx, players);
    // a death: the end of a retreat, and of the life's count
    for (auto it = flights.begin(); it != flights.end();) {
        bool alive = false;
        for (const Body& b : up) alive = alive || (b.bot && Id(b.mech) == it->first);
        if (alive) {
            ++it;
            continue;
        }
        if (it->second.low) fc.lost++;
        if (now - it->second.trig <= 10) fc.d10++;
        if (now - it->second.trig <= 20) fc.d20++;
        if (it->second.on) fc.died++, fc.secs += now - it->second.began;
        else if (it->second.after && now - it->second.ended <= 10) fc.died_after++;
        if (it->second.on) LOG_FIRST(300, "bots: retreat: 'Mech %u died retreating after %.1f s", it->first, now - it->second.began);
        it = flights.erase(it);
    }
    if (think) {
        next_think = now + 0.5;
        Think(ctx, up, now);
        if (now >= fc.report) {
            if (fc.report > 0) Report("so far");
            fc.report = now + 60;
        }
    }
    Errands(ctx, up, now);
}

bool MoveHoldsStep(X86Context& ctx) {
    if (errands.empty() || R32(ctx.esp + 0xC) != kStepFromAttack) return false;
    const uint32_t ai = R32(ctx.esp + 4);
    if (!Ok(ai, 0x160)) return false;
    const uint32_t mech = R32(ai + 0x20);
    if (!Ok(mech, 0x2C) || R32(mech) != kMechVt || !Moving(mech)) return false;
    mc.held++;
    return true;
}

void MoveEnd() { Report("this match"); }

void MoveForget() {
    errands.clear();
    flights.clear();
    mc = {};
    fc = {};
    rays = 0;
    next_think = 0;
}

}  // namespace mechassault::bots
