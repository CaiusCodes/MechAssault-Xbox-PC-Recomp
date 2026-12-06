// Shot-down helicopters and planes no longer speed up, and slow down as they do at the console's 30 fps at any frame
// rate (the 2026-12 player report: "Helicopters will also sometimes zoom off at super fast speeds when you kill them").
//
// A flyer AI's update (0x1223E0) moves a dead helicopter with 0x121EE0 and a dead plane with 0x122210 (the AI's
// IsHelicopter flag, +0x3AC, and IsPlane, +0x3CD, as its template loads them at 0x1230E6 and 0x12321C). Each frame
// both rebuild the wreck's horizontal speed (the body's +0x1AC, x and z; gravity, -20 m/s^2, pulls y down) as
//   its direction * len * (1 - 0.03 * dt),
// meant as 3% a second of drag, but len is the game's fast length estimate 0x212760, 0.9398 max + 0.3893 mid +
// 0.2987 min of the components, not the length. For a horizontal speed that is 0.9398 of it for a heading along a
// world axis or diagonal and up to 1.0172 at 22.5 degrees off one: between about 12 and 33 degrees off an axis (nearly
// half of all headings) the wreck gains up to 1.7% a frame and loses as much as 6% on the others. That error comes
// once a frame, not once a second, so the console at 30 fps sped such a wreck up at most 1.67 times a second, the
// port's default 60 fps 2.8 times, 144 fps 12 times. A wreck that lands keeps sliding on: one shot at 100 m/s at
// 22.5 degrees was at 2000 m/s 3 s later at 60 fps, and at 440 even at 30 (out\player-report\wreck_* runs).
//
// A [[hook]] on each update's fmul by the drag (config/mechassault.toml) finds the frame's dt on top of the x87 stack
// (st0), the estimate under it (st1) and the vector it measured still at [esp] (x, 0, z); the estimate becomes
//   len * min(estimate / len, 1) ^ (dt * 30):
// a wreck the estimate slows loses what it did at 30 fps, over a second the same at any rate (dt is the game's own,
// so a hitch is a longer step of the same curve), and one it would speed up keeps its speed less the drag, as the
// console's own wrecks did at the headings where the estimate is right (12 and 33 degrees).
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

#include "cpu/x86_context.h"
#include "kernel/kernel.h"

namespace {
constexpr double kConsoleFps = 30;  // the console's rate: CreateDevice asks for a present every second vertical blank
}

void MechAssaultWreckGlide(X86Context& ctx, uint8_t*) {
    double& estimate = ctx.st[(ctx.top + 1) & 7];
    double dt = ctx.st[ctx.top & 7];
    double x = std::bit_cast<float>(kernel::R32(ctx.esp)), y = std::bit_cast<float>(kernel::R32(ctx.esp + 4)),
           z = std::bit_cast<float>(kernel::R32(ctx.esp + 8));
    double len = std::sqrt(x * x + y * y + z * z);
    if (!(dt > 0) || !(len > 0) || !(estimate > 0)) return;
    estimate = len * std::pow(std::min(estimate / len, 1.0), dt * kConsoleFps);
}
