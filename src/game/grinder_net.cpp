// Research, test only (research/grinder-net, 2026-12-11): can Grinder be played over System Link and Online Play?
// The New Game list (Rev 1 0x93A30) skips game type 6, Grinder, unless the session is Local Xbox (mode 2). With
// XBE_TEST_GRINDER_NET=1 a [[hook]] at its check (0x93A4D, config/mechassault.toml) lets it through, so two copies
// can be started on Grinder to see what the game shares between them. Never on by default.
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

// true: Grinder stays in the list (on_true jumps past the "type 6 and not Local Xbox" skip)
bool MechAssaultGrinderNetGate(X86Context&, uint8_t*) {
    static const bool on = [] {
        const bool v = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
        if (v) LOGI("grinder test: Grinder offered in System Link's New Game list (XBE_TEST_GRINDER_NET)");
        return v;
    }();
    return on;
}

// research: an AI behaviour (esi) whose 'Mech (+0x20) is not set skips its update (on_true 0x1A58C1); logged a few
// times with the behaviour's vtable and its +0x24
bool MechAssaultGrinderAiGuard(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    if (!on || kernel::R32(ctx.esi + 0x20) != 0) return false;
    static int logged = 0;
    if (logged < 20) {
        logged++;
        LOGI("grinder test: AI behaviour %08X (vtable %08X, +0x24 %08X) has no 'Mech: update skipped", ctx.esi,
             kernel::R32(ctx.esi), kernel::R32(ctx.esi + 0x24));
    }
    return true;
}

// research: in the state message's handler, ebp is the object the state is for; one this PC runs (flags without
// 0x30000) is its own and keeps its place in the send list (on_true 0x1CF6F1 leaves the handler)
bool MechAssaultGrinderOwnState(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    if (!on || !ctx.ebp) return false;
    if (kernel::R32(ctx.ebp + 4) & 0x30000) return false;
    static int logged = 0;
    if (logged < 10) {
        logged++;
        LOGI("grinder test: state for this PC's own object %u (flags %08X) ignored", kernel::R32(ctx.ebp + 0x28),
             kernel::R32(ctx.ebp + 4));
    }
    return true;
}

// research: the step of the host's spawner (0x12A4AD) the spawn message's handler skips: a 'Mech clone gets the
// template's paint scheme, +0x9B0 (0x14980 assigns it), which names the model the level loaded
void MechAssaultGrinderSpawnPaint(X86Context& ctx, uint8_t*) {
    static const bool on = std::getenv("XBE_TEST_GRINDER_NET") != nullptr;
    const uint32_t clone = ctx.esi, tmpl = ctx.edi;
    if (!on || !clone || !tmpl) return;
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = clone;
    const bool mech = (kernel::CallGuest(ctx, 0x6EF90, {kernel::R32(0x3B3C24)}) & 0xFF) != 0;
    if (mech) {
        ctx.ecx = clone;
        kernel::CallGuest(ctx, 0x14980, {kernel::R32(tmpl + 0x9B0)});
    }
    ctx.ecx = ecx;
    static int logged = 0;
    if (logged < 10) {
        logged++;
        LOGI("grinder test: spawn %u from template %u: %s", kernel::R32(clone + 0x28), kernel::R32(tmpl + 0x28),
             mech ? "paint scheme copied" : "not a 'Mech");
    }
}

// research: XBE_MECHPOS=<ms> logs every 'Mech (every object with a position: XBE_MECHPOS_ALL) in the world (vtable 0x31FCA0, from the world's id table: the game
// object [0x3B06F8] +0xA8, buckets at +0x30..+0x34, entries {next, id, object}) every that many ms of game time: its
// id, flags (bit 17: another PC's), position and +0x2B0 (the value the state message sends next to it), so two
// copies can be compared 'Mech by 'Mech. Called each frame from NetRate (src/common/net_rate.cpp).
namespace mechassault {
namespace {
bool Readable(uint32_t va, uint32_t size) {
    return va >= 0x10000 && mem::IsCommitted(va) && mem::IsCommitted(va + size - 1);
}
}  // namespace

void GrinderCensus(uint32_t clock_ms) {
    static const uint32_t every = [] {
        const char* e = std::getenv("XBE_MECHPOS");
        return e ? uint32_t(std::strtoul(e, nullptr, 10)) : 0u;
    }();
    if (!every) return;
    static uint32_t last = 0xFFFFFFFF;
    const uint32_t slot = clock_ms / every;
    if (slot == last) return;
    last = slot;
    const uint32_t game = kernel::R32(0x3B06F8);
    if (!Readable(game, 0xAC)) return;
    const uint32_t world = kernel::R32(game + 0xA8);
    if (!Readable(world, 0x38)) return;
    const uint32_t b0 = kernel::R32(world + 0x30), b1 = kernel::R32(world + 0x34);
    if (!b0 || b1 < b0 || b1 - b0 > 4 * 65536) return;
    int n = 0;
    for (uint32_t b = b0; b < b1; b += 4) {
        int guard = 0;
        for (uint32_t e = kernel::R32(b); Readable(e, 12) && guard < 1024; e = kernel::R32(e), guard++) {
            const uint32_t obj = kernel::R32(e + 8);
            if (!Readable(obj, 0x2B4)) continue;
            const uint32_t vt = kernel::R32(obj);
            static const bool all = std::getenv("XBE_MECHPOS_ALL") != nullptr;
            if (!all && vt != 0x31FCA0) continue;
            uint32_t p = kernel::R32(obj + 0xA4);
            if (!Readable(p, 12)) {
                const uint32_t frame = kernel::R32(obj + 0xA0);
                if (!Readable(frame, 0x54)) continue;
                p = frame + 0x48;
            }
            float xyz[3];
            for (int i = 0; i < 3; i++) {
                const uint32_t bits = kernel::R32(p + 4 * i);
                std::memcpy(&xyz[i], &bits, 4);
            }
            LOGR("mechpos %u %08X %.1f %.1f %.1f v %08X vt %08X ms %u", kernel::R32(obj + 0x28), kernel::R32(obj + 4),
                 xyz[0], xyz[1], xyz[2], kernel::R32(obj + 0x2B0), vt, clock_ms);
            // a spawned enemy (local id): the parts a clone may lack (model +0xA8, +0xAC, ankles +0x4D0/+0x4D4,
            // behaviours +0x5A4, owner +8, team +0x90, spawner +0x148)
            if (vt == 0x31FCA0 && kernel::R32(obj + 0x28) >= 0x80000000u && slot % 4 == 1)
                LOGR("mechparts %u a8 %08X ac %08X 4d0 %08X 4d4 %08X 5a4 %08X 8 %08X 90 %08X 148 %08X 9b0 %08X",
                     kernel::R32(obj + 0x28), kernel::R32(obj + 0xA8), kernel::R32(obj + 0xAC), kernel::R32(obj + 0x4D0),
                     kernel::R32(obj + 0x4D4), kernel::R32(obj + 0x5A4), kernel::R32(obj + 8), kernel::R32(obj + 0x90),
                     kernel::R32(obj + 0x148), kernel::R32(obj + 0x9B0));
            n++;
        }
    }
    LOGR("mechpos count %d ms %u", n, clock_ms);

    // the session's holders (objects this PC sends: session 0x3B5770, vector at +0x614/+0x618; holder +0 id, +4
    // object), and the peer count the builder loops over ([0x3C9BF0])
    const uint32_t session = kernel::R32(0x3B5770);
    if (!Readable(session, 0x61C) || kernel::R32(session) != 0x337100) return;
    const uint32_t h0 = kernel::R32(session + 0x614), h1 = kernel::R32(session + 0x618);
    if (!h0 || h1 < h0 || h1 - h0 > 4 * 1024) return;
    std::string line;
    char buf[64];
    for (uint32_t h = h0; h < h1; h += 4) {
        const uint32_t holder = kernel::R32(h);
        if (!Readable(holder, 0x148)) continue;
        const uint32_t obj = kernel::R32(holder + 4);
        const uint32_t oid = Readable(obj, 0x2C) ? kernel::R32(obj + 0x28) : 0;
        const uint32_t fl = Readable(obj, 0x2C) ? kernel::R32(obj + 4) : 0;
        std::snprintf(buf, sizeof(buf), " %u/%u/%X", kernel::R32(holder), oid, fl);
        line += buf;
    }
    LOGR("holders %u peers %u mode %u ms %u:%s", (h1 - h0) / 4, kernel::R32(0x3C9BF0), kernel::R32(session + 0x35C),
         clock_ms, line.c_str());
}
}  // namespace mechassault
