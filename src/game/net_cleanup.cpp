// XNetCleanup and WSACleanup (Rev 1 0x2717D1 and 0x2717DE, both the network library's shared cleanup 0x2716FE on its
// state at [0x37B548]) answer success. The runtime stands in for XNetStartup and WSAStartup (xdk/xnet.cpp), so the
// library's own state is never made and its cleanup always failed with WSANOTINITIALISED (0x276D). The game's network
// layer (CNAL, 0x3B5948) shuts down only when both succeed (0x1D5900, via 0x1D8250): until then it stays marked as
// running, and the next start of a network session (0x1CC210, any games list, Online Play's own screen) failed its
// "CNAL::Initialize called twice" check and the title asked to leave (HalReturnToFirmware), which restarts it (before
// the debug output went to the log, src/game/debug_output.cpp, the check's report was a crash instead). Found by
// joining an Online Play game by code (2026-12-11); plain System Link did the same: its games list, Back, then the
// games list again restarted the game (measured with two runs, one before this fix and one after, which binds its
// sockets again and carries on). The game has closed its sockets before it calls these. A [[hook]] at each
// (config/mechassault.toml).
// mechassault-recomp patch (j, 2026-12-18): before answering, any socket the title left open is closed and xnet forgets
// the other PCs (xnet::CloseLeftoverSockets), so nothing listens on the network between multiplayer visits.
#include <cstddef>
#include <cstdint>

#include "cpu/x86_context.h"

namespace xnet {
size_t CloseLeftoverSockets();  // xdk/xnet.cpp
}

// entry, stdcall, no arguments: true returns at once (on_true "ret") with 0, success
bool MechAssaultNetCleanup(X86Context& ctx, uint8_t*) {
    xnet::CloseLeftoverSockets();
    ctx.eax = 0;
    return true;
}
