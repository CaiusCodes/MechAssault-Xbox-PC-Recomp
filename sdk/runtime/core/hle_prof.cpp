// breakdown-recomp patch: see hle_prof.h
#include "core/hle_prof.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string_view>
#include <thread>

namespace hleprof {
namespace {
std::mutex g_m;
std::vector<Record*> g_list;
}  // namespace

void List(Record& r) {
    std::lock_guard lock(g_m);
    if (r.listed) return;
    r.listed = true;
    g_list.push_back(&r);
}

double TicksPerMs() {
    static const double v = [] {
        auto c0 = std::chrono::steady_clock::now();
        uint64_t t0 = __rdtsc();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        uint64_t t1 = __rdtsc();
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
        return double(t1 - t0) / ms;
    }();
    return v;
}

std::string Report(uint32_t frames, int top, double* waiting_ms) {
    std::vector<Record*> list;
    {
        std::lock_guard lock(g_m);
        list = g_list;
    }
    std::sort(list.begin(), list.end(), [](const Record* a, const Record* b) { return a->self > b->self; });
    const double tpm = TicksPerMs(), n = std::max<uint32_t>(frames, 1);
    std::string out;
    char item[224];
    double waiting = 0;
    int shown = 0;
    for (size_t i = 0; i < list.size() && list[i]->calls; i++) {
        const Record& r = *list[i];
        std::string_view name = r.name ? r.name : "?";
        if (name.find("BlockUntilVerticalBlank") != std::string_view::npos || name.find("D3DDevice_Swap") != std::string_view::npos) {
            waiting += r.ticks / tpm / n;
            continue;
        }
        if (shown >= top) continue;
        int i_shown = shown++;
        std::snprintf(item, sizeof(item), "%s%s %.2f ms (%.0f calls, %.1f us each", i_shown ? ", " : "", r.name,
                      r.self / tpm / n, r.calls / n, r.self / tpm * 1000.0 / double(r.calls));
        out += item;
        // what ran inside it, when that was timed too
        if (r.ticks > r.self + r.self / 10) {
            std::snprintf(item, sizeof(item), "; %.2f ms with what ran inside", r.ticks / tpm / n);
            out += item;
        }
        out += ")";
    }
    for (Record* r : list) r->ticks = r->self = r->calls = 0;
    if (waiting_ms) *waiting_ms = waiting;
    return out;
}

}  // namespace hleprof
