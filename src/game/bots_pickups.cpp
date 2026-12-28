// AI bots in multiplayer: going for pick-ups (docs/BOTS.md). The host only, in a match with bots only (bots.cpp calls
// PickupsFrame from its Frame after its own checks), and only for a bot's 'Mech it drives (bots::Drives).
//
// What the game has. A pick-up is an MAPowerUp (vtable 0x31C448, class 0x37492C, its kind id at [0x3B39D4]), a child of
// the level's terrain entity ([0x3B3ACC]; its first child at +0x10, the next at +0xC). What it gives is in its fields
// (its property setter 0xDB5C0): +0x194 hit points for each of a 'Mech's parts ("Armor", -1 all of them), +0x198,
// +0x19C, +0x1A0 one more level for the primary (energy), secondary (ballistic) and tactical (missile) weapons, +0x1A8
// the AMS, +0x1AC the special weapon, +0x1B0 an ammo refill, +0x1B1 a cloak; +0x1C4 the HUD's picture
// (\Sprites\HUD\Salvage\ArmorSalvage.tif, EnergySalvage, BallisticSalvage, MissileSalvage). A timed one (+0x1B9) counts
// +0x1BC down (about 60 s) and then fades (+0x1C0) and is gone (its update 0xDAB80).
// Where they come from: an MAPowerupDrop (+0x98 the pick-up's template, +0x9C how many) under a 'Mech or a building
// makes them when its parent is destroyed (0x1A2480, the host only), and an arena's respawn spots (MACrateGenerator,
// vtable 0x333750, "Powerup respawner (Multiplayer only)"; place +0x98, respawn time +0xA4, last time +0xA8) make one
// at their place from their own drops in turn, the respawn time after the last one there was taken or ran out
// (0x193480: a pick-up within 15 units counts as there). In the stock arenas every pick-up runs out after a minute.
// How a 'Mech takes one: by touching it. The 'Mech's collision (0xFE660) with a pick-up, when the 'Mech belongs to a
// player (a bot is one) asks the pick-up whether it is of use to it (0xDA510: a repair when a part is not whole, an
// upgrade when the class can go up, the refill when ammo is short), and on the host gives it (0xDAA50, the network's
// pick-up message for the other PCs) and removes it. A bot's 'Mech takes them as a person's does; the campaign AI just
// never walks to one.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/release.h"
#include "core/log.h"
#include "cpu/x86_context.h"
#include "game/bots.h"
#include "game/bots_pickups.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace mechassault::bots {

const char* PickupName(int kind) {
    static const char* const kNames[kPickupKinds] = {"repair", "energy", "ballistic", "missile", "ammo", "cloak", "other"};
    return kind >= 0 && kind < kPickupKinds ? kNames[kind] : "?";
}

namespace {

using kernel::R32;
using kernel::W32;

constexpr uint32_t kPowerUpVt = 0x31C448, kSpotVt = 0x333750;
constexpr uint32_t kTerrainPtr = 0x3B3ACC;      // the level's terrain entity: the pick-ups' parent
constexpr uint32_t kOfUse = 0xDA510;            // thiscall (pick-up; entity) -> it would take it
constexpr uint32_t kMechOf = 0xDDED0, kMechVt = 0x31FCA0;
constexpr uint32_t kSees = 0x124610;            // cdecl (entity, 'Mech, range, 0) -> in sight within range
constexpr uint32_t kFindPath = 0x239400;        // thiscall (path; from place, to place, radius)
constexpr uint32_t kSetMode = 0x1A55F0;         // thiscall (AI; mode, 3)
constexpr float kSpotNear = 15;                 // as the respawn spot's own test (0x193480)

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
uint32_t Ai(X86Context& ctx, uint32_t mech) {
    const uint32_t ai = Call(ctx, R32(R32(mech) + 0xA8), mech, {});
    return Ok(ai, 0x160) ? ai : 0;
}
float Share(uint32_t mech) {  // hit points, of the most it has (its damage object: +4 the most, +8 now)
    const uint32_t d = R32(mech + 0x1E4);
    if (!Ok(d, 0xC)) return 1;
    const int most = int(R32(d + 4)), hp = int(R32(d + 8));
    return most > 0 ? float(hp) / float(most) : 1;
}

// --- the level's pick-ups

uint32_t Find(uint32_t db, uint32_t id) {  // an entity by its id, in an entity table (as bots.cpp's Find)
    if (!Ok(db, 0x60) || !id) return 0;
    const uint32_t b0 = R32(db + 0x30), b1 = R32(db + 0x34);
    if (!b0 || b1 <= b0) return 0;
    int guard = 0;
    for (uint32_t e = R32(b0 + 4 * (id % ((b1 - b0) / 4))); Ok(e, 12) && guard < 4096; e = R32(e), guard++)
        if (R32(e + 4) == id) return R32(e + 8);
    return 0;
}

int KindOf(uint32_t p, int& amount) {
    if (const int armor = int(R32(p + 0x194)); armor != 0) return amount = armor, kRepair;
    if (const int n = int(R32(p + 0x198)); n > 0) return amount = n, kEnergy;
    if (const int n = int(R32(p + 0x19C)); n > 0) return amount = n, kBallistic;
    if (const int n = int(R32(p + 0x1A0)); n > 0) return amount = n, kMissile;
    amount = 0;
    if (kernel::G<uint8_t>(p + 0x1B0)) return kAmmo;
    if (kernel::G<uint8_t>(p + 0x1B1)) return kCloak;
    return kOtherPickup;
}

struct Seen {  // a pick-up as last seen, to tell taken from run out when it is gone
    float at[3];
    int kind;
    double left;  // seconds it had to go (1e9 untimed)
    double last;
};
struct Level {
    uint32_t terrain = 0;
    std::vector<Pickup> list;
    double read = -100;
    std::unordered_map<uint32_t, Seen> seen;  // by id
    bool logged = false;
    // the counts: taken by bots and by people, by kind; gone without anyone; bots sent and how it went
    int by_bot[kPickupKinds] = {}, by_person[kPickupKinds] = {}, ran_out = 0, unknown = 0;
    int sent = 0, taken_sent = 0, gone = 0, changed = 0, timeout = 0, noway = 0, touches = 0;
    double report = 0;
} lv;

struct Mover {  // where a 'Mech was at the last two reads, to name the one that took a pick-up
    uint32_t mech;
    float at[3];
    bool bot;
};
std::vector<Mover> movers, movers_before;

void Credit(const Seen& s) {
    const Mover* best = nullptr;
    float d = 45;
    for (const auto* list : {&movers, &movers_before})
        for (const Mover& m : *list)
            if (const float e = std::hypot(Apart(m.at, s.at), m.at[1] - s.at[1]); e < d) d = e, best = &m;
    if (!best) {
        lv.unknown++;
        return;
    }
    (best->bot ? lv.by_bot : lv.by_person)[std::clamp(s.kind, 0, kPickupKinds - 1)]++;
}

void Read(X86Context& ctx, double now) {
    const uint32_t terrain = R32(kTerrainPtr);
    if (!Ok(terrain, 0x30)) {
        lv.list.clear();
        return;
    }
    lv.terrain = terrain;
    std::vector<Pickup> list, spots;
    std::vector<std::string> spot_kinds;
    int guard = 0;
    for (uint32_t c = R32(terrain + 0x10); Ok(c, 0x30) && guard < 8192; c = R32(c + 0xC), guard++) {
        const uint32_t vt = R32(c);
        if (vt == kPowerUpVt && Ok(c, 0x1D0) && !(R32(c + 4) & 0x10)) {
            Pickup p;
            p.obj = c, p.id = R32(c + 0x28), p.up = true;
            p.kind = KindOf(c, p.amount);
            if (!Place(c, p.at)) continue;
            const bool timed = kernel::G<uint8_t>(c + 0x1B9) != 0, fading = kernel::G<uint8_t>(c + 0x1C0) != 0;
            if (fading) continue;  // blinking away: no use going
            p.until = timed ? now + std::max(0.0f, Float(c + 0x1BC)) : 1e9;
            list.push_back(p);
        } else if (vt == kSpotVt && Ok(c, 0xB0)) {
            Pickup s;
            s.spot = true;
            for (uint32_t i = 0; i < 3; i++) s.at[i] = Float(c + 0x98 + 4 * i);
            s.until = double(Float(c + 0xA8)) + double(Float(c + 0xA4));
            // the kind it makes next is its drops' in turn; the first drop's template tells the usual kind
            s.kind = kOtherPickup;
            s.amount = int(Float(c + 0xA4) * 10);  // (the log's respawn time)
            std::string kinds;  // what its drops make, in turn (MAPowerupDrop: +0x98 the template, +0x9C how many)
            int g2 = 0;
            for (uint32_t d = R32(c + 0x10); Ok(d, 0xA0) && g2 < 16; d = R32(d + 0xC), g2++) {
                const uint32_t t = Find(R32(d + 0x68), R32(d + 0x98));  // the template, in the drop's own table (as 0x1A2480 makes it)
                int n = 0;
                if (Ok(t, 0x1D0) && R32(t) == kPowerUpVt) kinds += std::string(kinds.empty() ? "" : ", ") + PickupName(KindOf(t, n));
            }
            spot_kinds.push_back(kinds);
            spots.push_back(s);
        }
    }
    for (Pickup& s : spots) {
        bool filled = false;
        for (Pickup& p : list)
            if (std::hypot(Apart(p.at, s.at), p.at[1] - s.at[1]) < kSpotNear) p.spot = true, filled = true;
        if (!filled) {
            Pickup t = s;
            t.amount = 0;
            list.push_back(t);
        }
    }
    // the ones gone since the last read: taken (time left, and a 'Mech was near) or run out
    for (auto it = lv.seen.begin(); it != lv.seen.end();) {
        bool there = false;
        for (const Pickup& p : list) there = there || p.id == it->first;
        if (there) {
            ++it;
            continue;
        }
        if (it->second.left - (now - it->second.last) > 0.8) Credit(it->second);
        else lv.ran_out++;
        it = lv.seen.erase(it);
    }
    for (const Pickup& p : list)
        if (p.id) lv.seen[p.id] = {{p.at[0], p.at[1], p.at[2]}, p.kind, p.until - now, now};
    lv.list = std::move(list);
    if (!lv.logged && !spots.empty()) {  // the arena's respawn spots, once a level
        lv.logged = true;
        for (const Pickup& s : spots) LOGI("bots: pick-up spot at (%.0f, %.0f, %.0f), back %.0f s after it is gone: %s", s.at[0], s.at[1], s.at[2],
                                           s.amount / 10.0, spot_kinds[&s - spots.data()].c_str());
    }
}

// --- the map of ways, as far as the choice needs it: which piece of it a place is on
struct Piece {
    uint32_t map = 0;
    std::vector<std::array<float, 3>> at;
    std::vector<uint32_t> node;
    std::vector<int> piece;
    std::unordered_map<int64_t, std::vector<uint32_t>> cells;
    double read = -100;
} pc;
constexpr float kCell = 50, kNearWay = 120;
int64_t Cell(int64_t x, int64_t z) { return x * 1000003 + z; }
uint32_t MapOf(uint32_t ai) {
    const uint32_t db = Ok(ai, 0x120) ? R32(ai + 0x11C) : 0, map = Ok(db, 0xB8) ? R32(db + 0xA4) : 0;
    return Ok(map, 0x3C) ? map : 0;
}
void ReadPieces(uint32_t map, double now) {
    if (!map || (map == pc.map && now - pc.read < 5 && now >= pc.read)) return;
    pc = {};
    pc.map = map, pc.read = now;
    const uint32_t a = R32(map + 4), b = R32(map + 8);
    if (!Ok(a, 4) || b <= a || b - a > 4 * 40000 || !Ok(a, b - a)) return;
    std::unordered_map<uint32_t, uint32_t> index;
    for (uint32_t p = a; p < b; p += 4)
        if (const uint32_t n = R32(p); Ok(n, 0x34)) {
            index.emplace(n, uint32_t(pc.node.size()));
            pc.node.push_back(n);
            pc.at.push_back({Float(n + 0xC), Float(n + 0x10), Float(n + 0x14)});
            pc.cells[Cell(int64_t(std::floor(pc.at.back()[0] / kCell)), int64_t(std::floor(pc.at.back()[2] / kCell)))].push_back(
                uint32_t(pc.node.size() - 1));
        }
    pc.piece.assign(pc.node.size(), -1);
    int pieces = 0;
    for (uint32_t i = 0; i < pc.node.size(); i++) {
        if (pc.piece[i] >= 0) continue;
        std::vector<uint32_t> todo{i};
        pc.piece[i] = pieces;
        while (!todo.empty()) {
            const uint32_t n = pc.node[todo.back()];
            todo.pop_back();
            const uint32_t l = R32(n + 0x18), stop = R32(n + 0x1C);
            if (!l || stop <= l || stop - l > 4 * 256 || !Ok(l, stop - l)) continue;
            for (uint32_t q = l; q < stop; q += 4)
                if (const auto it = index.find(R32(q)); it != index.end() && pc.piece[it->second] < 0) pc.piece[it->second] = pieces, todo.push_back(it->second);
        }
        pieces++;
    }
}
int NearestWay(const float* at) {
    int best = -1;
    float d = kNearWay * kNearWay;
    const int r = int(std::ceil(kNearWay / kCell));
    const int64_t cx = int64_t(std::floor(at[0] / kCell)), cz = int64_t(std::floor(at[2] / kCell));
    for (int64_t i = cx - r; i <= cx + r; i++)
        for (int64_t k = cz - r; k <= cz + r; k++) {
            const auto it = pc.cells.find(Cell(i, k));
            if (it == pc.cells.end()) continue;
            for (uint32_t n : it->second) {
                const float dx = pc.at[n][0] - at[0], dy = pc.at[n][1] - at[1], dz = pc.at[n][2] - at[2];
                if (const float e = dx * dx + dy * dy + dz * dz; e < d) d = e, best = int(n);
            }
        }
    return best;
}

// --- the choice
//
// A pick-up is worth what it gives the bot now, against how far it is (straight; the map's way is longer) and who is
// about. Repair: the more hurt, the more it is worth and the farther a bot goes for it (a hurt bot with foes near goes
// for one only away from them, never past them). An upgrade: when no foe is near, or when it lies almost on the way.
// Never one a foe stands nearer to than the bot (it would walk into the fight, or the foe takes it first), one that
// runs out before it gets there, one on another piece of the map, or one another bot is nearer and already after.
// Easy bots go for less and less far, Expert farther.
constexpr float kReach[4] = {0.45f, 0.8f, 1.0f, 1.25f};  // how far a bot goes for a pick-up, by skill
constexpr float kRepairFar = 420, kUpgradeFar = 300, kOnTheWay = 110, kFoeNear = 300, kSpeed = 18;
constexpr float kHurt = 0.55f;  // under this share a repair comes before anything else
constexpr double kKeep = 25;    // the longest a bot keeps after one pick-up

struct Errand {  // what a bot is after
    uint32_t id = 0;
    float at[3] = {};
    int kind = 0;
    double since = 0, asked = -100;
    uint32_t node = 0;
    float from[3] = {};  // where the bot was at the last look
    bool touched = false;
};
std::unordered_map<uint32_t, Errand> errands;  // by the bot's 'Mech id

bool PastFoe(const float* me, const float* to, const std::vector<std::array<float, 3>>& foes, float nearer = 0.9f) {
    const float d = Apart(me, to);
    for (const auto& f : foes) {
        const float fd = Apart(f.data(), to);
        if (fd < d * nearer && fd < 350) return true;  // nearer it than the bot: in the way, or there first
        // across the line to it, within 60 units of it, between
        const float dx = to[0] - me[0], dz = to[2] - me[2];
        if (d > 1) {
            const float along = ((f[0] - me[0]) * dx + (f[2] - me[2]) * dz) / d;
            const float off = std::fabs((f[0] - me[0]) * dz - (f[2] - me[2]) * dx) / d;
            if (along > 0 && along < d && off < 66 * nearer) return true;
        }
    }
    return false;
}

}  // namespace

const std::vector<Pickup>& Pickups(X86Context& ctx) {
    static const std::vector<Pickup> none;
    if (!Active()) return none;
    const double now = Now();
    if (now - lv.read >= 0.5 || now < lv.read) lv.read = now, Read(ctx, now);
    return lv.list;
}

const Pickup* ChoosePickup(X86Context& ctx, const PickupAsk& ask) {
    if (!Drives(ask.mech)) return nullptr;
    const std::vector<Pickup>& list = Pickups(ctx);
    const double now = Now();
    const float hp = Share(ask.mech), reach = kReach[std::clamp(ask.skill, 0, 3)];
    float foe = 1e9f;
    for (const auto& f : ask.foes) foe = std::min(foe, Apart(f.data(), ask.at));
    const uint32_t ai = Ai(ctx, ask.mech);
    ReadPieces(MapOf(ai), now);
    const int mine = NearestWay(ask.at);
    const uint32_t me_id = R32(ask.mech + 0x28);
    const Pickup* best = nullptr;
    float best_score = 0;
    const auto mine_now = errands.find(me_id);
    const uint32_t current = mine_now != errands.end() ? mine_now->second.id : 0;
    const char* why_not = nullptr;  // why the one it is after is no longer the choice (the log, at first)
    for (const Pickup& p : list) {
        if (!p.up || !p.obj) continue;
        // the one it is after keeps its place more easily: farther, in a fight, a foe nearer it
        const bool kept = p.id == current;
        const char* no = nullptr;
        const float d = std::hypot(Apart(p.at, ask.at), p.at[1] - ask.at[1]);
        float worth = 0, far = 0;
        if (p.until < now + d / kSpeed + (kept ? 0 : 1)) no = "runs out first";
        if (p.kind == kRepair) {
            if (hp > (kept ? 0.97f : 0.9f)) no = "whole";
            worth = 1.5f * (1 - hp) + (hp < kHurt ? 1 : 0);
            far = kRepairFar * (hp < kHurt ? 1.0f : 0.6f);
        } else if (p.kind == kEnergy || p.kind == kBallistic || p.kind == kMissile || p.kind == kAmmo) {
            if (ask.skill == 0 && d > kOnTheWay) no = "easy";  // Easy: only what is at its feet
            worth = 0.8f;
            far = (foe > kFoeNear && !ask.fighting) || kept ? kUpgradeFar : kOnTheWay;
            if (hp < kHurt && !kept) far = std::min(far, kOnTheWay);  // a repair first
        } else {
            worth = 0.5f, far = kOnTheWay;
        }
        far *= reach * (kept ? 1.3f : 1.0f);
        if (!no && d > far) no = "too far";
        if (!no && ask.fighting && d > kOnTheWay && !kept && !(p.kind == kRepair && hp < kHurt)) no = "fighting";
        if (!no && PastFoe(ask.at, p.at, ask.foes, kept ? 0.6f : 0.9f)) no = "past a foe";
        if (!no && !(Call(ctx, kOfUse, p.obj, {ask.mech}) & 0xFF)) no = "of no use";  // the game's own test: it would not take it
        if (!no && mine >= 0) {  // on its piece of the map
            const int there = NearestWay(p.at);
            if (there < 0 || pc.piece[size_t(there)] != pc.piece[size_t(mine)]) no = "no way";
        }
        if (!no)  // another bot after it and nearer (the first after it keeps it unless the other is much nearer)
            for (const auto& [id, e] : errands)
                if (id != me_id && e.id == p.id && Apart(e.from, p.at) < d * (kept ? 0.6f : 1.0f)) no = "another bot";
        if (no) {
            if (kept) why_not = no;
            continue;
        }
        const float total = (worth * (1.0f - d / (far + 1)) + 0.05f) * (kept ? 1.6f : 1.0f);
        if (total <= best_score) continue;
        best_score = total, best = &p;
    }
    if (current && (!best || best->id != current))
        LOG_FIRST(80, "bots: 'Mech %u leaves its pick-up: %s", me_id, why_not ? why_not : best ? "a better one" : "gone");
    return best;
}

bool PickupRetreatGoal(X86Context& ctx, uint32_t mech, const float at[3], float out[3]) {
    if (!Drives(mech)) return false;
    const uint32_t side = R32(mech + 0x90);
    std::vector<std::array<float, 3>> foes;
    for (const Mover& m : movers)
        if (m.mech != mech && Ok(m.mech, 0x94) && R32(m.mech + 0x90) != side) foes.push_back({m.at[0], m.at[1], m.at[2]});
    const Pickup* best = nullptr;
    float d = 500;
    for (const Pickup& p : Pickups(ctx)) {
        if (!p.up || !p.obj || p.kind != kRepair) continue;
        const float e = Apart(p.at, at);
        if (e >= d || PastFoe(at, p.at, foes) || !(Call(ctx, kOfUse, p.obj, {mech}) & 0xFF)) continue;
        d = e, best = &p;
    }
    if (!best) return false;
    std::copy(best->at, best->at + 3, out);
    return true;
}

namespace {

// TEMP (until the merge with bots_move.cpp): a bot is sent to its pick-up as bots_move.cpp's MoveTo does it, by the
// game's pathfinder from the place on the map of ways nearest it to the one nearest the pick-up and the AI's mode 1
// (follow the path). The merge replaces GoTemp/StopTemp with MoveTo/StopMove.
constexpr float kRadius = 2;
bool GoTemp(X86Context& ctx, uint32_t mech, Errand& e, const float* me, double now) {
    const uint32_t ai = Ai(ctx, mech), map = MapOf(ai);
    if (!ai || !map) return false;
    if (R32(ai + 0x100) == 1 && e.node && R32(ai + 0x130) == e.node) return true;  // on its way
    if (now - e.asked < 1) return true;
    e.asked = now;
    const int from = NearestWay(me), to = NearestWay(e.at);
    if (from < 0 || to < 0) return false;
    e.node = pc.node[size_t(to)];
    if (from == to) return true;
    W32(ai + 0x13C, map);
    Call(ctx, kFindPath, ai + 0x120, {pc.node[size_t(from)], e.node, Bits(kRadius)});
    if (R32(ai + 0x124) - R32(ai + 0x120) < 4) return false;
    W32(ai + 0x100, 4);
    Call(ctx, kSetMode, ai, {1, 3});
    return R32(ai + 0x100) == 1;
}
void StopTemp(X86Context& ctx, uint32_t mech) {
    if (const uint32_t ai = Ok(mech, 0x8C8) && R32(mech) == kMechVt && !Down(mech) ? Ai(ctx, mech) : 0; ai && R32(ai + 0x100) == 1) W32(ai + 0x100, 4);
}

// The map of ways ends up to 14 units short of a pick-up (its places are 20 apart), and a 'Mech takes one only by
// touching it: the last steps go straight at it, as the AI's mode 4 steers straight at the place at AI +0x104
constexpr float kLastSteps = 35;
void Touch(X86Context& ctx, uint32_t mech, Errand& e) {
    const uint32_t ai = Ai(ctx, mech);
    if (!ai) return;
    for (uint32_t i = 0; i < 3; i++) kernel::G<float>(ai + 0x104 + 4 * i) = e.at[i];
    if (R32(ai + 0x100) != 4) {
        W32(ai + 0x100, 4);
        if (!e.touched) lv.touches++, e.touched = true;
    }
}

bool Seeking() {  // XBE_BOTS_PICKUPS=0 (tests): count only, send no bot
    static const bool on = [] {
        const char* v = std::getenv("XBE_BOTS_PICKUPS");
        return !(v && v[0] == '0');
    }();
    return on;
}

struct Hp {
    int hp = -1;
    double hurt = -100;
};
std::unordered_map<uint32_t, Hp> hps;  // by 'Mech id
double next_think = 0;

void Report(const char* when) {
    auto sum = [](const int* a) {
        int s = 0;
        for (int k = 0; k < kPickupKinds; k++) s += a[k];
        return s;
    };
    LOGI("bots: pick-ups %s: bots took %d (repair %d, energy %d, ballistic %d, missile %d), people %d (repair %d, upgrades %d); %d ran out, %d "
         "gone with nobody near; bots sent %d times: %d took it, %d gone before (taken or ran out), %d changed their mind, %d too long, %d no "
         "way; %d last steps straight at it",
         when, sum(lv.by_bot), lv.by_bot[kRepair], lv.by_bot[kEnergy], lv.by_bot[kBallistic], lv.by_bot[kMissile], sum(lv.by_person),
         lv.by_person[kRepair], lv.by_person[kEnergy] + lv.by_person[kBallistic] + lv.by_person[kMissile], lv.ran_out, lv.unknown, lv.sent,
         lv.taken_sent, lv.gone, lv.changed, lv.timeout, lv.noway, lv.touches);
}

}  // namespace

void PickupsFrame(X86Context& ctx, const std::vector<uint32_t>& players) {
    if (!Active()) return;
    const double now = Now();
    if (now < next_think && next_think - now < 1) return;
    next_think = now + 0.5;
    if (now >= lv.report) {
        if (lv.report > 0) Report("so far");
        lv.report = now + 60;
    }
    struct Body {
        uint32_t mech;
        float at[3];
        bool bot;
        uint32_t side;
    };
    std::vector<Body> up;
    movers_before = std::move(movers);
    movers.clear();
    for (uint32_t p : players) {
        const uint32_t m = Call(ctx, kMechOf, p, {});
        Body b{m, {}, Drives(m), 0};
        if (!Ok(m, 0x8C8) || R32(m) != kMechVt || Down(m) || Spectator(m) || !Place(m, b.at)) continue;
        b.side = R32(m + 0x90);
        up.push_back(b);
        movers.push_back({m, {b.at[0], b.at[1], b.at[2]}, b.bot});
    }
    const std::vector<Pickup>& list = Pickups(ctx);  // also counts the ones taken since the last read
    const int skill = Chosen().skill;
    for (const Body& me : up) {
        if (!me.bot || (R32(me.mech + 4) & 0x30000)) continue;
        const uint32_t id = R32(me.mech + 0x28);
        Hp& h = hps[id];
        const int hp = int(Share(me.mech) * 10000);
        if (h.hp >= 0 && hp < h.hp) h.hurt = now;
        h.hp = hp;
        PickupAsk ask;
        ask.mech = me.mech, ask.skill = skill;
        std::copy(me.at, me.at + 3, ask.at);
        const uint32_t ai = Ai(ctx, me.mech);
        const bool firing = ai && now - kernel::G<float>(ai + 0xE4) < 4;
        ask.fighting = now - h.hurt < 3;
        for (const Body& f : up) {
            if (f.mech == me.mech || f.side == me.side) continue;
            ask.foes.push_back({f.at[0], f.at[1], f.at[2]});
            if (firing && !ask.fighting && Apart(f.at, me.at) < 400) {
                const float range = 400;
                ask.fighting = (kernel::CallGuest(ctx, kSees, {f.mech, me.mech, Bits(range), 0}) & 0xFF) != 0;
            }
        }
        auto it = errands.find(id);
        const Pickup* want = Seeking() ? ChoosePickup(ctx, ask) : nullptr;
        if (it != errands.end()) {  // what it was after: still there, and still the one?
            bool there = false;
            for (const Pickup& p : list) there = there || (p.id == it->second.id && p.up);
            if (!there) {
                // gone: taken by this bot if it was within reach of it
                if (Apart(me.at, it->second.at) < 45) lv.taken_sent++;
                else lv.gone++;
                StopTemp(ctx, me.mech);
                errands.erase(it);
                it = errands.end();
            } else if (!want || want->id != it->second.id || now - it->second.since > kKeep) {
                (now - it->second.since > kKeep ? lv.timeout : lv.changed)++;
                StopTemp(ctx, me.mech);
                errands.erase(it);
                it = errands.end();
            }
        }
        if (!want) continue;
        if (it == errands.end()) {
            Errand e;
            e.id = want->id, e.kind = want->kind, e.since = now;
            std::copy(want->at, want->at + 3, e.at);
            it = errands.emplace(id, e).first;
            lv.sent++;
            LOG_FIRST(150, "bots: 'Mech %u (%.0f%% hp) goes for a %s pick-up %.0f units off", id, Share(me.mech) * 100, PickupName(want->kind),
                      Apart(me.at, want->at));
        }
        std::copy(me.at, me.at + 3, it->second.from);
        if (Apart(me.at, it->second.at) < kLastSteps) {
            Touch(ctx, me.mech, it->second);
        } else if (!GoTemp(ctx, me.mech, it->second, me.at, now)) {  // TEMP: MoveTo(ctx, me.mech, it->second.at) after the merge
            lv.noway++;
            errands.erase(it);
        }
    }
}

void PickupsEnd() {
    if (lv.terrain) Report("in the match");
}

void PickupsForget() {
    lv = {};
    pc = {};
    errands.clear();
    hps.clear();
    movers.clear();
    movers_before.clear();
    next_think = 0;
}

}  // namespace mechassault::bots
