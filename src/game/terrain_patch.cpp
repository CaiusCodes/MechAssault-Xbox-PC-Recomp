// A splitscreen crash in the terrain patch builder (a player's report on v0.8.1: "the game crashed a couple of times"
// in about an hour of splitscreen; reproduced in a 2-player Grinder soak at 463 s, exception C0000005 in guest
// 0x63130 reading guest FF81FFAE).
//
// 0x63620 builds a (w+1) x (h+1) patch of terrain vertices around a position (its second argument): 0x61540 turns the
// position into the patch's first column and row, x = pos.x / cell and z = pos.z / cell with the position held to the
// terrain's own size (columns [this+4], rows [this+8], cell [this+0x814]), then 0x63130 reads the heights of columns
// x..x+w and rows z..z+h through the row table [this+0x850]. A position at the far edge, or one that is not a number
// (the clamp lets a NaN through as the far edge), starts the patch at the last row or column, so it reads past the end
// of the row table and takes whatever follows it for a row's address: on the console a stray address mostly landed in
// mapped memory (the flash at 0xFF000000 among it) and drew a few wrong vertices, here it faults.
//
// A [[hook]] after 0x61540 returns (config/mechassault.toml) holds the start so the whole patch lies on the terrain.
//
// That alone misses a patch wider or deeper than the terrain itself (issue #12: Catnap I crashed in 0x63130, reading
// guest FF81FFC5, the same word past the row table, when the last enemy 'Mech died). A patch's size comes from a box
// through 0x61880: both corners go through 0x61540, so a box reaching past both edges (or one corner not a number)
// gives w = cols + 1, one more column and row than the terrain has, and no start keeps that on it. A second hook at the
// end of 0x61880 holds w and h to the terrain's size, so every caller (the vertex buffer's size in 0x1B0530 and
// 0x1B0EF0, the patch in 0x63710 and its index list 0x616C0) sees the same size and the vertices and triangles agree.
#include <algorithm>
#include <cstdint>

#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

void MechAssaultTerrainPatchClamp(X86Context& ctx, uint8_t*) {
    const uint32_t self = kernel::R32(ctx.ebp - 0x20);
    const int32_t cols = int32_t(kernel::R32(self + 4)), rows = int32_t(kernel::R32(self + 8));
    const int32_t w = int32_t(kernel::R32(ctx.ebp + 0x10)), h = int32_t(kernel::R32(ctx.ebp + 0x14));
    const int32_t x = int32_t(kernel::R32(ctx.ebp - 0x18)), z = int32_t(kernel::R32(ctx.ebp - 0x14));
    const int32_t cx = std::clamp(x, 0, std::max(cols - w, 0)), cz = std::clamp(z, 0, std::max(rows - h, 0));
    if (cx == x && cz == z) return;
    kernel::W32(ctx.ebp - 0x18, uint32_t(cx));
    kernel::W32(ctx.ebp - 0x14, uint32_t(cz));
    static int logged = 0;
    if (logged < 5 && ++logged)
        LOGR("mechassault: terrain patch at column %d row %d (%dx%d) held to %d %d on a %dx%d terrain", x, z, w + 1,
             h + 1, cx, cz, cols, rows);
}

void MechAssaultTerrainPatchSize(X86Context& ctx, uint8_t*) {
    const uint32_t self = kernel::R32(ctx.ebp - 0x14);
    const int32_t cols = int32_t(kernel::R32(self + 4)), rows = int32_t(kernel::R32(self + 8));
    const uint32_t pw = kernel::R32(ctx.ebp + 0x10), ph = kernel::R32(ctx.ebp + 0x14);
    const int32_t w = int32_t(kernel::R32(pw)), h = int32_t(kernel::R32(ph));
    const int32_t cw = std::clamp(w, 0, std::max(cols, 0)), ch = std::clamp(h, 0, std::max(rows, 0));
    if (cw == w && ch == h) return;
    kernel::W32(pw, uint32_t(cw));
    kernel::W32(ph, uint32_t(ch));
    static int logged = 0;
    if (logged < 5 && ++logged)
        LOGR("mechassault: terrain patch of %dx%d cells held to %dx%d on a %dx%d terrain", w, h, cw, ch, cols, rows);
}
