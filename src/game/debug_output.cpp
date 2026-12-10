// The game's debug output (Rev 1 0x28D40, the target of its OutputDebugString import [0x3634E8]) goes to the log
// first. The original asks the kernel's debug service for it (0x1CDC0: int 0x2D, then int3); the recomp stops at that
// int3 with a crash report that does not say why. Its one caller is the game's debug printf (0x28D00), whose one
// caller is its Verify failure report (0x1FFF0: "file(line) : *** Verify failure *** "expression""), so each line
// logged here names the check that failed. Joining an Online Play game by code found one (2026-12-11: "CNAL::
// Initialize called twice", src/game/net_cleanup.cpp).
//
// The game still stops afterwards, as before: a retail Xbox with no debugger steps past the int3 and carries on, but
// a remote player's malformed messages reach several of these checks (fuzzing, 2026-12-09), and carrying on past one
// would run the code it guards with what it found wrong. A [[hook]] at 0x28D40 (config/mechassault.toml) logs the
// text, then the original runs.
#include <cstdint>
#include <string>

#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"

// 0x28D40 entry, cdecl (text): false, the original runs
bool MechAssaultDebugOutput(X86Context& ctx, uint8_t*) {
    std::string text = kernel::ReadCString(kernel::R32(ctx.esp + 4), 400);
    for (char& c : text)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) c = ' ';
    while (!text.empty() && text.back() == ' ') text.pop_back();
    LOGE("game debug output: %s", text.c_str());
    return false;
}
