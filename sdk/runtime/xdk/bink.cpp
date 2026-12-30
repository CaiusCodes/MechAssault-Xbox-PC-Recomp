// BinkGetSummary divides bytes read * 1000 by the read time in ms + 1. Host reads take under a millisecond,
// the time stays 0 and the quotient of a large movie overflows the 32 bit div. Raise the time just enough.
#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_set>

#include "xdk/hle.h"

using namespace kernel;

X86_EXTERN_FUNC(GUEST_ORIG(BinkGetSummary));
X86_FUNC(GUEST(BinkGetSummary)) {
    uint32_t bink = R32(ctx.esp + 4);
    if (bink) {
        // 0x134 bytes read, 0x13C read time in ms
        uint64_t scaled = uint64_t(R32(bink + 0x134)) * 1000;
        uint32_t time = R32(bink + 0x13C);
        if (scaled >> 32 > time) W32(bink + 0x13C, uint32_t(scaled >> 32));
    }
    GUEST_ORIG(BinkGetSummary)(ctx, base);
}

// Movies step one frame per game frame, timed by the console's 30 Hz present. Above 30 fps a frame is decoded
// and advanced only once BinkWait, which follows the movie's own rate and audio, says it is due.
namespace {

constexpr uint32_t kBinkWait = SYM(BinkWait);
std::mutex g_held_lock;
std::unordered_set<uint32_t> g_held;  // movies whose frame was not decoded this game frame

// the last time a movie the size of the screen stepped (a cutscene, not a menu's small one such as a 'Mech's
// picture): the keyboard's Escape skips it as Start does, where it goes back as B in a menu (src/common/keyboard_pad.cpp)
std::atomic<int64_t> g_big_movie_ms{0};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

namespace bink {
bool BigMovieNow() { return NowMs() - g_big_movie_ms.load() < 500; }
}  // namespace bink

X86_EXTERN_FUNC(GUEST_ORIG(BinkDoFrame));
X86_FUNC(GUEST(BinkDoFrame)) {
    uint32_t bink = R32(ctx.esp + 4);
    if (bink) {  // the Bink header starts with the movie's width and height
        const uint32_t w = R32(bink), h = R32(bink + 4);
        static uint32_t logged_w = 0, logged_h = 0;
        if (w != logged_w || h != logged_h) {
            logged_w = w, logged_h = h;
            LOGI("bink: a %ux%u movie steps", w, h);
        }
        if (w >= 512 && w <= 1280 && h >= 200 && h <= 720) g_big_movie_ms = NowMs();
    }
    if (bink && CallGuest(ctx, kBinkWait, {bink})) {
        std::lock_guard<std::mutex> lock(g_held_lock);
        g_held.insert(bink);
        ctx.eax = 0;
        ctx.esp += 8;
        return;
    }
    GUEST_ORIG(BinkDoFrame)(ctx, base);
}

X86_EXTERN_FUNC(GUEST_ORIG(BinkNextFrame));
X86_FUNC(GUEST(BinkNextFrame)) {
    uint32_t bink = R32(ctx.esp + 4);
    {
        std::lock_guard<std::mutex> lock(g_held_lock);
        if (g_held.erase(bink)) {
            ctx.esp += 8;
            return;
        }
    }
    GUEST_ORIG(BinkNextFrame)(ctx, base);
}
