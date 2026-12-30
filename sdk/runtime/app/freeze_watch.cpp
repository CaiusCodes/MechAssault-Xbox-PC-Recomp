// mechassault-recomp patch (j 2026-12-30): a freeze report. When the game stops putting up new frames for 10 seconds
// while it should be drawing, the log gets what each thread was doing (every thread's host call stack, as module+offset,
// and every game thread's registers and guest return addresses), and logs\CrashDumps gets a small dump of the threads'
// stacks, so a hang can be traced as a crash is; the problem report (--save-report) takes both. The game is left to run:
// a freeze that ends is logged with how long it lasted, and a later one is reported again.
//
// What does not count: the time before the first frame (the setup, building the game's code, the boot), a restart under
// way (the old instance stops drawing while the new one starts), a window drag or resize (Windows holds the window's
// thread then) and a debugger. Loading screens and first-time shader builds keep frames coming in this game, so they do
// not set it off (checked: no gap over 1.6 s in a mission load).
//
// Nothing personal beyond the log's own: the dump holds only the threads' stacks and the list of loaded modules
// (no data segments, no heap); the log lines are addresses and register values.
#include "app/app.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "core/frame_stats.h"
#include "core/log.h"
#include "kernel/kernel.h"

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#endif

namespace app {

namespace {
std::atomic<bool> g_window_busy{false};
}  // namespace

// the window thread: a drag or resize of the window started (true) or ended (false)
void FreezeWatchWindowBusy(bool busy) { g_window_busy = busy; }

#ifdef _WIN32
namespace {

std::string Where(uint64_t addr) {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH] = L"?";
    char out[MAX_PATH + 32];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &mod) &&
        GetModuleFileNameW(mod, path, MAX_PATH)) {
        const wchar_t* name = std::wcsrchr(path, L'\\');
        std::snprintf(out, sizeof(out), "%ls+%llX", name ? name + 1 : path,
                      (unsigned long long)(addr - reinterpret_cast<uintptr_t>(mod)));
    } else {
        std::snprintf(out, sizeof(out), "%016llX", (unsigned long long)addr);
    }
    return out;
}

// a suspended thread's return addresses, from its context with the modules' unwind tables, into a fixed array: no heap
// while it is stopped (it may hold the heap's lock)
constexpr int kFrames = 40;
int Unwind(CONTEXT c, uint64_t (&out)[kFrames]) {
    int n = 0;
    for (; n < kFrames && c.Rip; n++) {
        out[n] = c.Rip;
        DWORD64 image = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
        if (!fn) {  // a leaf: its return address at rsp, the first frame only
            MEMORY_BASIC_INFORMATION mb{};
            if (n > 0 || !VirtualQuery(reinterpret_cast<void*>(c.Rsp), &mb, sizeof(mb)) || mb.State != MEM_COMMIT ||
                (mb.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) == 0 || (mb.Protect & PAGE_GUARD))
                return n + 1;
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        void* handler = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler, &frame, nullptr);
    }
    return n;
}

void LogHostThreads() {
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    std::vector<DWORD> ids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) ids.push_back(te.th32ThreadID);
    CloseHandle(snap);
    for (DWORD id : ids) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
        if (!h) continue;
        std::string name;
        PWSTR desc = nullptr;
        if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc) {
            for (const wchar_t* p = desc; *p && name.size() < 48; p++) name += *p < 128 ? char(*p) : '?';
            LocalFree(desc);
        }
        uint64_t frames[kFrames] = {};
        int n = 0;
        if (SuspendThread(h) != DWORD(-1)) {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(h, &c)) n = Unwind(c, frames);
            ResumeThread(h);
        }
        CloseHandle(h);
        LOGE("freeze: host thread %lu%s%s%s, %d frames", id, name.empty() ? "" : " (", name.c_str(), name.empty() ? "" : ")", n);
        for (int i = 0; i < n; i++) LOGE("freeze:   #%02d %s", i, Where(frames[i]).c_str());
    }
}

void WriteDump() {
    std::error_code ec;
    const auto dir = Paths().logs / "CrashDumps";
    std::filesystem::create_directories(dir, ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[96];
    swprintf(name, 96, L"%ls.%04u.%02u.%02u_%02u.%02u.%02u.freeze.dmp", kGame.name, t.wYear, t.wMonth, t.wDay, t.wHour,
             t.wMinute, t.wSecond);
    HANDLE f = CreateFileW((dir / name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                                      MINIDUMP_TYPE(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                                      nullptr, nullptr, nullptr);
    CloseHandle(f);
    if (ok) LOGE("freeze: dump of the threads' stacks written to %ls", (dir / name).c_str());
}

void Report(double seconds, uint64_t frames) {
    LOGE("freeze: no new frame for %.0f s (%llu frames before it): what each thread is doing", seconds,
         (unsigned long long)frames);
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGE("freeze: game thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 64);
        }
    LogHostThreads();
    WriteDump();
    logx::Flush();
}

}  // namespace

// started once the game has booted (main.cpp)
void StartFreezeWatch() {
    static bool started = false;
    if (started || std::getenv("MECHASSAULT_NO_FREEZE_REPORT")) return;
    started = true;
    std::thread([] {
        using clock = std::chrono::steady_clock;
        const char* e = std::getenv("XBE_FREEZE_SECONDS");  // tests: a shorter wait
        const double limit = e && std::atof(e) > 0 ? std::atof(e) : 10.0;
        uint64_t seen = framestats::Title().Count();
        auto since = clock::now();
        bool reported = false;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const uint64_t now_count = framestats::Title().Count();
            const auto now = clock::now();
            const double stalled = std::chrono::duration<double>(now - since).count();
            if (now_count != seen) {
                if (reported) LOGW("freeze: frames again after %.1f s", stalled);
                seen = now_count;
                since = now;
                reported = false;
                continue;
            }
            // not drawing on purpose: before the first frame, a restart, a window drag, a debugger
            if (now_count == 0 || kernel::g_relaunching || g_window_busy || IsDebuggerPresent()) {
                since = now;
                continue;
            }
            if (!reported && stalled >= limit) {
                reported = true;
                Report(stalled, now_count);
            }
        }
    }).detach();
}
#else
void StartFreezeWatch() {}
#endif

// developers' test (XBE_TEST_FREEZE=<frame>:<seconds>): the title thread stops that long once, at that frame
void FreezeWatchTestHang() {
    static const char* e = std::getenv("XBE_TEST_FREEZE");
    static bool done = false;
    if (!e || done) return;
    unsigned frame = 0;
    double seconds = 0;
    if (std::sscanf(e, "%u:%lf", &frame, &seconds) != 2 || framestats::Title().Count() < frame) return;
    done = true;
    LOGW("freeze test: the title thread stops for %.0f s", seconds);
    std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(seconds * 1000)));
}

}  // namespace app
