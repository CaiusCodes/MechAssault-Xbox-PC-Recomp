// breakdown-recomp patch (j, 2026-11-29, 60 fps on a Steam Deck: "I'd suggest better logging to optimise"): time spent
// in each HLE function (XDK library and kernel exports) on the title thread, for the title thread frame log
// (d3d8.cpp TitleFrame). Only with XBE_PERF or the diagnostics log, and only on the thread TitleFrame runs on: a scope
// costs two TSC reads there and a flag test everywhere else.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <x86intrin.h>  // __rdtsc (clang and gcc)

namespace hleprof {

struct Record {
    const char* name = nullptr;
    uint64_t ticks = 0;  // inclusive (an HLE function that calls back into the title counts its callees too)
    uint64_t calls = 0;
    bool listed = false;
};

inline thread_local bool tl_title = false;  // set by TitleFrame on the title thread when the log is on
inline thread_local int tl_depth = 0;
inline thread_local uint64_t tl_top_ticks = 0;  // time in outermost HLE calls: the title thread's emulation, its callbacks
                                               // into title code included

void List(Record& r);  // first use: into the list Report walks

struct Scope {
    Record* r = nullptr;
    uint64_t t0 = 0;
    explicit Scope(Record& rec) {
        if (!tl_title) return;
        r = &rec;
        if (!rec.listed) List(rec);
        tl_depth++;
        t0 = __rdtsc();
    }
    ~Scope() {
        if (!r) return;
        uint64_t d = __rdtsc() - t0;
        r->ticks += d;
        r->calls++;
        if (--tl_depth == 0) tl_top_ticks += d;
    }
};

double TicksPerMs();
// the top functions by time since the last call, per frame over `frames`, as one log line's text; resets the counts.
// Functions that only wait for the frame (BlockUntilVerticalBlank, Swap: presenting and the frame limiter) are left
// out, their time per frame in *waiting_ms.
std::string Report(uint32_t frames, int top, double* waiting_ms);

}  // namespace hleprof
