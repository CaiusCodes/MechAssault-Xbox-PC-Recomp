// mechassault-recomp patch (overnight audit, from Breakdown's perf pass): sampling profiler, see sampler.h
#include "core/sampler.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>  // SYMBOL_INFO; the functions are loaded at run time

#include <algorithm>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/log.h"

namespace sampler {
namespace {

struct Watched {
    HANDLE thread = nullptr;
    std::string name;
    std::vector<uint64_t> samples;  // each: its depth, then the function starts from the running one outwards
};

std::mutex g_lock;
std::vector<Watched*> g_threads;
thread_local bool tl_watched = false;

// XBE_PROFILE=lines: by source line (call sites) instead of by function
bool Lines() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_PROFILE");
        return v && std::strcmp(v, "lines") == 0;
    }();
    return on;
}

// mechassault-recomp patch (overnight audit): XBE_PROFILE=waits: the waiting samples' stacks are logged too
bool Waits() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_PROFILE");
        return v && std::strcmp(v, "waits") == 0;
    }();
    return on;
}

bool On() {
    static const bool on = std::getenv("XBE_PROFILE") != nullptr;
    return on;
}

// The game DLL (recompiled title code) is built on the player's PC with a PDB named like the exe's, which dbghelp
// then takes for it: its functions are named from its export table instead (sub_XXXXXXXX, the guest address)
std::string GameDllName(uint64_t addr) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(addr), &mod) ||
        !mod || mod == GetModuleHandleA(nullptr))
        return {};
    auto* b = reinterpret_cast<const uint8_t*>(mod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(b);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(b + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress) return {};
    auto* ex = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(b + dir.VirtualAddress);
    const char* dll = reinterpret_cast<const char*>(b + ex->Name);
    if (_strnicmp(dll, "mechassault", 11) != 0) return {};  // only the game DLL; system DLLs have their PDBs
    auto* names = reinterpret_cast<const uint32_t*>(b + ex->AddressOfNames);
    auto* ords = reinterpret_cast<const uint16_t*>(b + ex->AddressOfNameOrdinals);
    auto* funcs = reinterpret_cast<const uint32_t*>(b + ex->AddressOfFunctions);
    uint32_t rva = uint32_t(addr - uint64_t(mod)), best = 0;
    const char* name = nullptr;
    for (uint32_t i = 0; i < ex->NumberOfNames; i++) {
        uint32_t f = funcs[ords[i]];
        if (f <= rva && f >= best) best = f, name = reinterpret_cast<const char*>(b + names[i]);
    }
    if (!name) return {};
    std::string n = name;
    if (rva != best) n += "+" + std::to_string(rva - best);
    return n;
}

// dbghelp, loaded on first use (only the profiler needs it)
struct Symbols {
    using Init = BOOL(WINAPI*)(HANDLE, PCSTR, BOOL);
    using Options = DWORD(WINAPI*)(DWORD);
    using FromAddr = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, void*);
    using Refresh = BOOL(WINAPI*)(HANDLE);
    using Line = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD, IMAGEHLP_LINE64*);
    FromAddr from = nullptr;
    Refresh refresh = nullptr;
    Line line = nullptr;
    bool ok = false;
    std::unordered_map<uint64_t, std::string> names;
    Symbols() {
        HMODULE m = LoadLibraryW(L"dbghelp.dll");
        if (!m) return;
        auto init = reinterpret_cast<Init>(reinterpret_cast<void*>(GetProcAddress(m, "SymInitialize")));
        auto opts = reinterpret_cast<Options>(reinterpret_cast<void*>(GetProcAddress(m, "SymSetOptions")));
        from = reinterpret_cast<FromAddr>(reinterpret_cast<void*>(GetProcAddress(m, "SymFromAddr")));
        refresh = reinterpret_cast<Refresh>(reinterpret_cast<void*>(GetProcAddress(m, "SymRefreshModuleList")));
        line = reinterpret_cast<Line>(reinterpret_cast<void*>(GetProcAddress(m, "SymGetLineFromAddr64")));
        if (!init || !opts || !from) return;
        opts(0x2 /*SYMOPT_UNDNAME*/ | 0x4 /*SYMOPT_DEFERRED_LOADS*/ | 0x10 /*SYMOPT_LOAD_LINES*/);
        // the PDBs sit beside the exe (its pdbaltpath names the file only) and the game DLL
        char exe[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        if (char* slash = std::strrchr(exe, '\\')) *slash = 0;
        ok = init(GetCurrentProcess(), exe, TRUE);
    }
    const std::string& Name(uint64_t addr) {
        auto it = names.find(addr);
        if (it != names.end()) return it->second;
        std::string n = GameDllName(addr);
        if (n.empty() && ok) {
            alignas(8) char buf[sizeof(SYMBOL_INFO) + 512] = {};
            auto* si = reinterpret_cast<SYMBOL_INFO*>(buf);
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen = 511;
            DWORD64 disp = 0;
            if (from(GetCurrentProcess(), addr, &disp, si)) {
                n = si->Name;
                if (disp) n += "+" + std::to_string(disp);
                // with XBE_PROFILE=lines the addresses are the code itself: its source line
                IMAGEHLP_LINE64 li{};
                li.SizeOfStruct = sizeof(li);
                DWORD ldisp = 0;
                if (Lines() && line && line(GetCurrentProcess(), addr, &ldisp, &li) && li.FileName) {
                    const char* file = std::strrchr(li.FileName, '\\');
                    n += std::string(" (") + (file ? file + 1 : li.FileName) + ":" + std::to_string(li.LineNumber) + ")";
                }
            }
        }
        if (n.empty()) {
            HMODULE mod = nullptr;
            char path[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(addr), &mod))
                GetModuleFileNameA(mod, path, MAX_PATH);
            const char* base = std::strrchr(path, '\\');
            char b[64];
            std::snprintf(b, sizeof(b), "+%llX", (unsigned long long)(addr - uint64_t(mod)));
            n = std::string(base ? base + 1 : path) + b;
        }
        return names.emplace(addr, n).first->second;
    }
};

// where the stopped thread is: its own function first, then its callers (function starts, kMaxDepth at most)
constexpr int kMaxDepth = 96;
int Walk(CONTEXT c, uint64_t* out) {
    int n = 0;
    for (; n < kMaxDepth && c.Rip; n++) {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
        // a function by its start; with XBE_PROFILE=lines the address itself (a call site in the callers)
        out[n] = fe && !Lines() ? base + fe->BeginAddress : c.Rip - (n && Lines() ? 1 : 0);
        if (!fe) {  // a leaf function: the return address is on top of the stack
            if (!c.Rsp) break;
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
        } else {
            void* handler = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fe, &c, &handler, &frame, nullptr);
        }
    }
    return n;
}

std::string Top(Symbols& sym, const std::unordered_map<uint64_t, uint32_t>& m, uint64_t total, int count) {
    // by name: a function's samples at several addresses (no symbol for its start) are not merged, which is fine
    std::vector<std::pair<uint32_t, uint64_t>> v;
    for (auto& [a, n] : m) v.push_back({n, a});
    std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.first > y.first; });
    std::string s;
    for (int i = 0; i < count && i < int(v.size()); i++) {
        char b[32];
        std::snprintf(b, sizeof(b), " %.1f%%", 100.0 * v[i].first / double(total));
        s += (i ? ", " : "") + sym.Name(v[i].second) + b;
    }
    return s;
}

void Loop() {
    const double seconds = [] {
        const char* v = std::getenv("XBE_PROFILE_SECONDS");
        double s = v && *v ? std::atof(v) : 10.0;
        return s > 0.5 ? s : 10.0;
    }();
    const int top = [] {
        const char* v = std::getenv("XBE_PROFILE_TOP");
        int n = v && *v ? std::atoi(v) : 15;
        return n > 0 ? n : 15;
    }();
    uint64_t stack[kMaxDepth];
    auto next = GetTickCount64() + uint64_t(seconds * 1000);
    std::unique_ptr<Symbols> sym;
    std::unordered_map<uint64_t, bool> waits;  // a function start: is it a kernel wait (the thread is not running)
    for (;;) {
        Sleep(1);
        std::vector<Watched*> threads;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            threads = g_threads;
        }
        for (Watched* w : threads) {
            // nothing may allocate while the thread is stopped (it may hold the heap's lock)
            if (SuspendThread(w->thread) == DWORD(-1)) continue;
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            int n = GetThreadContext(w->thread, &ctx) ? Walk(ctx, stack) : 0;
            ResumeThread(w->thread);
            if (!n) continue;
            w->samples.push_back(uint64_t(n));
            w->samples.insert(w->samples.end(), stack, stack + n);
        }
        if (GetTickCount64() < next) continue;
        next = GetTickCount64() + uint64_t(seconds * 1000);
        if (!sym) sym = std::make_unique<Symbols>();
        if (sym->refresh) sym->refresh(GetCurrentProcess());
        for (Watched* w : threads) {
            // a sample stopped in a kernel wait (the system call stubs ZwWait..., ZwDelayExecution, ...) is the thread
            // waiting, not working; a yield (ZwYieldExecution) is a spin and counts as work
            std::unordered_map<uint64_t, uint32_t> self, with, waited;
            uint64_t busy = 0, idle = 0;
            for (size_t i = 0; i < w->samples.size();) {
                size_t n = size_t(w->samples[i]);
                uint64_t* s = w->samples.data() + i + 1;
                i += n + 1;
                auto it = waits.find(s[0]);
                if (it == waits.end()) {
                    const std::string& name = sym->Name(s[0]);
                    bool stub = name.rfind("Zw", 0) == 0 || name.rfind("Nt", 0) == 0;
                    bool wait = stub && (name.find("Wait") != std::string::npos || name.find("Delay") != std::string::npos ||
                                         name.find("RemoveIoCompletion") != std::string::npos);
                    it = waits.emplace(s[0], wait).first;
                }
                if (it->second) {
                    idle++;
                    // mechassault-recomp patch (overnight audit): XBE_PROFILE=waits also says where a thread waits
                    if (Waits()) {
                        std::sort(s, s + n);
                        for (size_t k = 0; k < n; k++)
                            if (!k || s[k] != s[k - 1]) waited[s[k]]++;
                    }
                    continue;
                }
                busy++;
                self[s[0]]++;
                std::sort(s, s + n);  // each function once a sample, however deep it recurses
                for (size_t k = 0; k < n; k++)
                    if (!k || s[k] != s[k - 1]) with[s[k]]++;
            }
            if (busy >= 20) {
                LOGR("profile %s: %llu samples, running %.0f%% | own time: %s", w->name.c_str(), (unsigned long long)busy,
                     100.0 * busy / double(busy + idle), Top(*sym, self, busy, top).c_str());
                LOGR("profile %s: with callees: %s", w->name.c_str(), Top(*sym, with, busy, top + 15).c_str());
            }
            if (Waits() && idle >= 20)
                LOGR("profile %s: %llu samples waiting, in: %s", w->name.c_str(), (unsigned long long)idle,
                     Top(*sym, waited, idle, top + 15).c_str());
            w->samples.clear();
        }
    }
}
}  // namespace

void Watch(const char* name) {
    if (!On() || tl_watched) return;
    tl_watched = true;
    auto* w = new Watched;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &w->thread,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
        delete w;
        return;
    }
    w->name = name;
    static std::once_flag started;
    std::call_once(started, [] {
        std::thread(Loop).detach();
        LOGR("profile: sampling every 1 ms (XBE_PROFILE)");
    });
    std::lock_guard<std::mutex> lock(g_lock);
    g_threads.push_back(w);
}

}  // namespace sampler

#else

namespace sampler {
void Watch(const char*) {}
}  // namespace sampler

#endif
