#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef XBE_GAME_CODE_SO  // breakdown-recomp patch (native Linux build)
#include <dlfcn.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "core/hle_prof.h"  // breakdown-recomp patch
#include "core/log.h"
#include "cpu/x86_ops.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"  // research/grinder-net: the icall trace reads its argument only where committed

#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#ifdef _WIN32
// the C runtime functions the game code DLL calls, passed on to the DLLs that have them
#pragma comment(linker, "/EXPORT:memcpy=vcruntime140.memcpy")
#pragma comment(linker, "/EXPORT:memmove=vcruntime140.memmove")
#pragma comment(linker, "/EXPORT:memset=vcruntime140.memset")
#pragma comment(linker, "/EXPORT:__CxxFrameHandler3=vcruntime140.__CxxFrameHandler3")
#pragma comment(linker, "/EXPORT:_CxxThrowException=vcruntime140._CxxThrowException")
#pragma comment(linker, "/EXPORT:sin=ucrtbase.sin")
#pragma comment(linker, "/EXPORT:cos=ucrtbase.cos")
#pragma comment(linker, "/EXPORT:tan=ucrtbase.tan")
#pragma comment(linker, "/EXPORT:atan2=ucrtbase.atan2")
#pragma comment(linker, "/EXPORT:fmod=ucrtbase.fmod")
#pragma comment(linker, "/EXPORT:remainder=ucrtbase.remainder")
#pragma comment(linker, "/EXPORT:sqrt=ucrtbase.sqrt")
#pragma comment(linker, "/EXPORT:sqrtf=ucrtbase.sqrtf")
#pragma comment(linker, "/EXPORT:log2=ucrtbase.log2")
#pragma comment(linker, "/EXPORT:exp2=ucrtbase.exp2")
#pragma comment(linker, "/EXPORT:ldexp=ucrtbase.ldexp")
#pragma comment(linker, "/EXPORT:frexp=ucrtbase.frexp")
#endif

namespace {

std::vector<X86Func*> g_table;  // one slot per code byte
std::vector<bool> g_continuation;
uint32_t g_lo = 0, g_hi = 0;
#if defined(_WIN32) || defined(XBE_GAME_CODE_SO)
// the recompiled code's tables, exported by the game code DLL (breakdown-recomp patch: or, in the native Linux release,
// the game code's shared library, app/game_code_linux.cpp)
const X86FuncMapping* g_mappings = nullptr;
const uint32_t* g_continuations = nullptr;
uint32_t g_entry = 0;
#else
// the headless harness links them in
const X86FuncMapping* g_mappings = X86FuncMappings;
const uint32_t* g_continuations = X86Continuations;
uint32_t g_entry = X86EntryPoint;
#endif

struct Export {
    const char* name = nullptr;
    kernel::KernelFn fn = nullptr;
    uint32_t data = 0;
};
Export g_exports[400];

}  // namespace

// synthetic guest addresses for kernel functions reached through a pointer
constexpr uint32_t kKernelThunkBase = 0xFE000000;

namespace dispatch {

#if defined(XBE_GAME_CODE_SO)
// breakdown-recomp patch (native Linux build): the executable is linked against the game code's library by name
// (libBreakdown-code.so, a stand-in until the player's is built); its tables are looked up by name in the process
bool Load(const std::filesystem::path&) {
    g_mappings = static_cast<const X86FuncMapping*>(dlsym(RTLD_DEFAULT, "X86FuncMappings"));
    g_continuations = static_cast<const uint32_t*>(dlsym(RTLD_DEFAULT, "X86Continuations"));
    auto* lo = static_cast<const uint32_t*>(dlsym(RTLD_DEFAULT, "X86CodeBase"));
    auto* hi = static_cast<const uint32_t*>(dlsym(RTLD_DEFAULT, "X86CodeEnd"));
    auto* entry = static_cast<const uint32_t*>(dlsym(RTLD_DEFAULT, "X86EntryPoint"));
    if (!g_mappings || !g_continuations || !lo || !hi || !entry) {
        LOGR("dispatch: the game code's tables were not found (%s)", dlerror());
        return false;
    }
    g_lo = *lo;
    g_hi = *hi;
    g_entry = *entry;
    return true;
}
#elif defined(_WIN32)
// the game code DLL and its tables; data comes by name, as the delay loaded imports carry only functions
bool Load(const std::filesystem::path& dll) {
    HMODULE m = LoadLibraryW(dll.c_str());
    if (!m) return false;
    g_mappings = reinterpret_cast<const X86FuncMapping*>(GetProcAddress(m, "X86FuncMappings"));
    g_continuations = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86Continuations"));
    auto* lo = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86CodeBase"));
    auto* hi = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86CodeEnd"));
    auto* entry = reinterpret_cast<const uint32_t*>(GetProcAddress(m, "X86EntryPoint"));
    if (!g_mappings || !g_continuations || !lo || !hi || !entry) return false;
    g_lo = *lo;
    g_hi = *hi;
    g_entry = *entry;
    return true;
}
#endif

uint32_t EntryPoint() { return g_entry; }
bool InCode(uint32_t va) { return va >= g_lo && va < g_hi; }

void Init() {
#if !defined(_WIN32) && !defined(XBE_GAME_CODE_SO)
    g_lo = X86CodeBase;
    g_hi = X86CodeEnd;
#endif
    g_table.assign(g_hi - g_lo, nullptr);
    size_t n = 0;
    for (const X86FuncMapping* m = g_mappings; m->host; m++, n++)
        if (m->guest >= g_lo && m->guest < g_hi) g_table[m->guest - g_lo] = m->host;
    g_continuation.assign(g_hi - g_lo, false);
    for (const uint32_t* c = g_continuations; *c; c++)
        if (*c >= g_lo && *c < g_hi) g_continuation[*c - g_lo] = true;
    LOGI("dispatch: %zu functions over %08X..%08X", n, g_lo, g_hi);
}

// mechassault-recomp patch: the recompiled guest function whose host code holds pc (the one starting nearest below
// it), for crash reports; 0 when none starts within 1 MB below
uint32_t GuestFunctionAt(const void* pc) {
    if (!g_mappings) return 0;
    uintptr_t p = reinterpret_cast<uintptr_t>(pc), best = 0;
    uint32_t guest = 0;
    for (const X86FuncMapping* m = g_mappings; m->host; m++) {
        uintptr_t h = reinterpret_cast<uintptr_t>(m->host);
        if (h <= p && h > best) best = h, guest = m->guest;
    }
    return best && p - best < 0x100000 ? guest : 0;
}

X86Func* Find(uint32_t guest) {
    if (guest >= g_lo && guest < g_hi) return g_table[guest - g_lo];
    return nullptr;
}

// host code the guest may call through a pointer gets an address in this range
constexpr uint32_t kHostThunkBase = 0xFD000000;
static std::vector<X86Func*> g_host_thunks;
static std::mutex g_host_lock;

uint32_t HostThunk(X86Func* fn) {
    std::lock_guard<std::mutex> lock(g_host_lock);
    for (size_t i = 0; i < g_host_thunks.size(); i++)
        if (g_host_thunks[i] == fn) return kHostThunkBase + uint32_t(i) * 4;
    g_host_thunks.push_back(fn);
    return kHostThunkBase + uint32_t(g_host_thunks.size() - 1) * 4;
}

uint32_t KernelThunkAddress(uint32_t ordinal) { return kKernelThunkBase + ordinal * 4; }

}  // namespace dispatch

// mechassault-recomp patch (research): XBE_ICALL_TRACE=<guest hex>[,<guest hex>...] (up to 8) logs the guest return
// address of the first 40 calls through a pointer to each of those functions, to find who calls a virtual function
struct IcallTrace {
    uint32_t target[8] = {};
    int count[8] = {};
    int n = 0;
    IcallTrace() {
        const char* e = std::getenv("XBE_ICALL_TRACE");
        for (char* end = nullptr; e && *e && n < 8; e = *end ? end + 1 : end) {
            target[n++] = uint32_t(std::strtoul(e, &end, 16));
            if (end == e) break;
        }
    }
};
static IcallTrace g_icall_trace;

void x86_icall(X86Context& ctx, uint8_t* base, uint32_t target) {
    ctx.last_icall = target;
    // research/grinder-net: XBE_ICALL_TRACE_MAX raises the 40, and each line gains the first two stack arguments and
    // the first one's first word and +0x28 (an object's vtable and id)
    static const int trace_max = [] {
        const char* e = std::getenv("XBE_ICALL_TRACE_MAX");
        return e ? std::atoi(e) : 40;
    }();
    for (int i = 0; i < g_icall_trace.n; i++)
        if (target == g_icall_trace.target[i] && g_icall_trace.count[i]++ < trace_max) {
            const uint32_t a1 = kernel::R32(ctx.esp + 4), a2 = kernel::R32(ctx.esp + 8);
            const bool obj = a1 >= 0x10000 && mem::IsCommitted(a1) && mem::IsCommitted(a1 + 0x2B);
            const uint32_t vt = obj ? kernel::R32(a1) : 0, id = obj ? kernel::R32(a1 + 0x28) : 0;
            LOGR("icall %08X from %08X (ecx %08X) args %08X %08X vt %08X +28 %08X", target, kernel::R32(ctx.esp), ctx.ecx,
                 a1, a2, vt, id);
        }
    if (target >= g_lo && target < g_hi && g_continuation[target - g_lo]) throw X86Resume{target, ctx.esp};
    if (X86Func* f = dispatch::Find(target)) {
        // mechassault-recomp patch: the return address the caller pushed, for the callee's ret to check (an indirect
        // jump keeps its own function's: the same slot, so the same address)
        X86_CALL_IN(kernel::R32(ctx.esp));
        f(ctx, base);
        X86_CALL_OUT();
        return;
    }
    if (target >= kKernelThunkBase && target < kKernelThunkBase + 400 * 4) {
        x86_kernel(ctx, base, (target - kKernelThunkBase) / 4);
        return;
    }
    if (target >= dispatch::kHostThunkBase) {
        size_t i = (target - dispatch::kHostThunkBase) / 4;
        X86Func* f = nullptr;
        {
            std::lock_guard<std::mutex> lock(dispatch::g_host_lock);
            if (i < dispatch::g_host_thunks.size()) f = dispatch::g_host_thunks[i];
        }
        if (f) {
            f(ctx, base);
            return;
        }
    }
    uint32_t ret = kernel::R32(ctx.esp);
    LOGE("indirect call to %08X has no recompiled function (return address %08X, esp %08X)", target, ret, ctx.esp);
    LOGE("add 0x%X to [functions] in the image's config/*.toml and rebuild", target);
    x86_trap(ctx, ret, "indirect call to unknown code");
}

void x86_resume(X86Context& ctx, uint8_t* base, const X86Resume& r) {
    ctx.esp = r.esp;
    dispatch::Find(r.target)(ctx, base);
}

void x86_kernel(X86Context& ctx, uint8_t* base, uint32_t ordinal) {
    if (ordinal < 400 && g_exports[ordinal].fn) {
        static hleprof::Record records[400];  // breakdown-recomp patch: the title thread frame log
        hleprof::Record& rec = records[ordinal];
        if (!rec.name) rec.name = g_exports[ordinal].name;
        hleprof::Scope scope{rec};
        g_exports[ordinal].fn(ctx, base);
        return;
    }
    LOGE("kernel export %u (%s) is not implemented, return address %08X", ordinal, kernel::ExportName(ordinal),
         kernel::R32(ctx.esp));
    x86_trap(ctx, kernel::R32(ctx.esp), "unimplemented kernel export");
}

namespace kernel {

void RegisterExport(uint32_t ordinal, const char* name, KernelFn fn) {
    g_exports[ordinal].name = name;
    g_exports[ordinal].fn = fn;
}

static uint32_t g_kdata_next = mem::kKernelDataBase + 0x1000;

uint32_t RegisterData(uint32_t ordinal, const char* name, uint32_t size) {
    static std::mutex m;
    std::lock_guard<std::mutex> lock(m);
    if (g_exports[ordinal].data) return g_exports[ordinal].data;
    uint32_t a = (g_kdata_next + 15) & ~15u;
    g_kdata_next = a + ((size + 15) & ~15u);
    g_exports[ordinal].name = name;
    g_exports[ordinal].data = a;
    return a;
}

uint32_t DataAddress(uint32_t ordinal) { return ordinal < 400 ? g_exports[ordinal].data : 0; }
const char* ExportName(uint32_t ordinal) { return ordinal < 400 && g_exports[ordinal].name ? g_exports[ordinal].name : OrdinalName(ordinal); }
bool HasExport(uint32_t ordinal) { return ordinal < 400 && (g_exports[ordinal].fn || g_exports[ordinal].data); }

uint32_t CallGuest(X86Context& ctx, uint32_t fn, const uint32_t* args, size_t count) {
    // the D3D and DirectSound hooks call this several times a draw: no heap, only the registers put back are kept
    struct {
        uint32_t eax, ecx, edx, ebx, esi, edi, ebp;
    } saved{ctx.eax, ctx.ecx, ctx.edx, ctx.ebx, ctx.esi, ctx.edi, ctx.ebp};
    uint32_t esp = ctx.esp;
    for (const uint32_t* p = args + count; p != args;) {
        ctx.esp -= 4;
        W32(ctx.esp, *--p);
    }
    ctx.esp -= 4;
    W32(ctx.esp, 0xFFFFFFF0u);  // never used as a target, calls return through the host stack
    x86_icall(ctx, g_base, fn);
    uint32_t result = ctx.eax;
    ctx.eax = saved.eax;
    ctx.ecx = saved.ecx;
    ctx.edx = saved.edx;
    ctx.ebx = saved.ebx;
    ctx.esi = saved.esi;
    ctx.edi = saved.edi;
    ctx.ebp = saved.ebp;
    ctx.esp = esp;
    return result;
}

}  // namespace kernel

namespace kernel {
// return addresses found on the guest stack, the cheapest way to place a guest event
void LogGuestStack(X86Context& ctx, int words) {
    LOGE("  eax %08X ecx %08X edx %08X ebx %08X esp %08X ebp %08X esi %08X edi %08X", ctx.eax, ctx.ecx, ctx.edx, ctx.ebx,
         ctx.esp, ctx.ebp, ctx.esi, ctx.edi);
    for (int i = 0; i < words; i++) {
        uint32_t a = ctx.esp + uint32_t(i) * 4;
        if (!mem::IsCommitted(a)) break;
        uint32_t v = R32(a);
        if (dispatch::InCode(v)) LOGE("  [esp+%03X] %08X", i * 4, v);
    }
}
}  // namespace kernel

void x86_trap(X86Context& ctx, uint32_t va, const char* what) {
    LOGE("guest trap at %08X: %s", va, what);
    kernel::LogGuestStack(ctx, 64);
    logx::Flush();
#ifdef _WIN32
    __debugbreak();
#endif
    std::abort();
}

// mechassault-recomp patch: a guest ret about to take a return address its call never pushed: the guest overwrote it,
// as a buffer overrun on the stack does (the System Link fuzz crash in 0x1CB9E0 was one). The host returns to the
// caller either way, but the caller's saved registers came off that same overwritten stack, so it would run on with
// values the overrun chose: the game stops here instead. XBE_RET_CHECK=log only logs it (finding any false alarm).
void x86_bad_return(X86Context& ctx, uint32_t va) {
    static const bool stop = [] {
        const char* v = std::getenv("XBE_RET_CHECK");
        return !(v && std::strcmp(v, "log") == 0);
    }();
    const uint32_t d = ctx.ret_depth - 1, pushed = d < ctx.ret_cap ? ctx.ret_stack[d] : 0, found = kernel::R32(ctx.esp);
    static std::atomic<uint32_t> count{0};
    const uint32_t n = ++count;
    if (!stop && n > 20 && (n & (n - 1)) != 0) return;  // the first 20, then the 32nd, 64th, ...
    LOGE("guest ret at %08X: its call pushed return address %08X but the stack holds %08X (overwritten; %u so far)", va,
         pushed, found, n);
    if (!stop) return;
    x86_trap(ctx, va, "a return address on the guest stack was overwritten");
}

uint32_t x86_trace(X86Context& ctx, uint32_t va, uint32_t ret) {
    using kernel::R32;
    if (!ret) {
        ret = R32(ctx.esp);
        LOGI("trace %08X from %08X (%08X, %08X, %08X, %08X) ecx %08X", va, ret, R32(ctx.esp + 4), R32(ctx.esp + 8),
             R32(ctx.esp + 12), R32(ctx.esp + 16), ctx.ecx);
    } else {
        LOGI("trace %08X returned %08X to %08X", va, ctx.eax, ret);
    }
    return ret;
}

void x86_priv(X86Context& ctx, uint32_t va, const char* what) {
    static std::mutex m;
    static std::unordered_set<uint32_t> seen;
    std::lock_guard<std::mutex> lock(m);
    if (seen.insert(va).second) LOGW("privileged instruction %s at %08X ignored", what, va);
    (void)ctx;
}

// the guest measured time against a 733.33 MHz time stamp counter
uint64_t x86_rdtsc() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    auto ns = duration_cast<nanoseconds>(steady_clock::now() - start).count();
    uint64_t sec = uint64_t(ns) / 1000000000ull, rem = uint64_t(ns) % 1000000000ull;
    return sec * 733333333ull + rem * 733333333ull / 1000000000ull;
}

void x86_cpuid(X86Context& ctx) {
    switch (ctx.eax) {
        case 0:
            ctx.eax = 2;
            ctx.ebx = 0x756E6547;  // GenuineIntel
            ctx.edx = 0x49656E69;
            ctx.ecx = 0x6C65746E;
            break;
        case 1:
            ctx.eax = 0x0000068A;  // family 6 model 8, Pentium III Coppermine
            ctx.ebx = 0;
            ctx.ecx = 0;
            ctx.edx = 0x0383F9FF;  // fpu tsc cx8 cmov mmx fxsr sse
            break;
        default:
            ctx.eax = ctx.ebx = ctx.ecx = ctx.edx = 0;
            break;
    }
}
