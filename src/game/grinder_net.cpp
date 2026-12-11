// Research, test only (research/grinder-net, 2026-12-11): can Grinder be played over System Link and Online Play?
// The New Game list (Rev 1 0x93A30) skips game type 6, Grinder, unless the session is Local Xbox (mode 2). With
// XBE_TEST_GRINDER_NET=1 a [[hook]] at its check (0x93A4D, config/mechassault.toml) lets it through, so two copies
// can be started on Grinder to see what the game shares between them. Never on by default.
#include <cstdint>
#include <cstdlib>
#include <cstring>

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
            n++;
        }
    }
    LOGR("mechpos count %d ms %u", n, clock_ms);
}
}  // namespace mechassault
