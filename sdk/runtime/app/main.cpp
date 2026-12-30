// the host: window, message loop, crash dumps; the game is described by app::kGame
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <shellapi.h>  // mechassault-recomp patch: CommandLineToArgvW
#include <timeapi.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>  // mechassault-recomp patch: ImportedReleaseExe
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <backends/imgui_impl_win32.h>

#include "app/app.h"
#include "app/overlay.h"  // breakdown-recomp patch
#include "app/session.h"  // mechassault-recomp patch
#include "app/update.h"   // mechassault-recomp patch
#include "core/game_import.h"  // breakdown-recomp patch
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/kernel.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace dispatch {
uint32_t GuestFunctionAt(const void* pc);  // cpu/dispatch.cpp
}
namespace mechassault {
int CheckCopyCommand(const std::wstring& path, bool open = true);  // mechassault-recomp patch: src/common/check_copy.cpp
}

namespace app {

namespace {

HWND g_hwnd = nullptr;
constexpr UINT kApplyDisplay = WM_APP + 1, kOpenWindow = WM_APP + 2;
bool g_mode_changed = false;
bool g_apply_posted = false;  // a display apply is waiting in the queue or running
// mechassault-recomp patch (issue #15, FollowWindowDisplay)
bool g_size_move = false;  // a drag or resize is under way: the display is read when it ends
bool g_applying = false;   // ApplyNow is placing the window itself

// mechassault-recomp patch: XBE_BACKGROUND=1 (test runs on a PC someone is using): no splash, and the window opens
// windowed in the bottom-right corner of the screen without taking the focus
bool Background() {
    static const bool on = std::getenv("XBE_BACKGROUND") != nullptr;
    return on;
}

// mechassault-recomp patch (from breakdown-recomp): an address as module+offset, which places it in a local copy of the
// same build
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

// mechassault-recomp patch (from breakdown-recomp): the crash itself and the host thread's call stack in the log,
// unwound from the exception's context with the modules' unwind tables (no symbols needed on the player's PC)
void LogHostCrash(EXCEPTION_POINTERS* e) {
    if (!e) {
        LOGE("crash: abort() on thread %lu", GetCurrentThreadId());
        return;
    }
    auto* r = e->ExceptionRecord;
    LOGE("crash: exception %08lX at %s on thread %lu", r->ExceptionCode, Where(uintptr_t(r->ExceptionAddress)).c_str(),
         GetCurrentThreadId());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        LOGE("crash: %s of %016llX", r->ExceptionInformation[0] == 8 ? "execute" : r->ExceptionInformation[0] ? "write" : "read",
             (unsigned long long)r->ExceptionInformation[1]);
    CONTEXT c = *e->ContextRecord;
    LOGE("crash: rax %016llX rbx %016llX rcx %016llX rdx %016llX rsp %016llX rbp %016llX rsi %016llX rdi %016llX",
         c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsp, c.Rbp, c.Rsi, c.Rdi);
    for (int i = 0; i < 48 && c.Rip; i++) {
        LOGE("crash:   #%02d %s", i, Where(c.Rip).c_str());
        DWORD64 image = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
        if (!fn) {
            // no unwind data: a leaf function or a call through a bad pointer, whose return address is at rsp
            // (only the first frame may be one; beyond it the walk stops rather than guess)
            MEMORY_BASIC_INFORMATION mb{};
            if (i > 0 || !VirtualQuery(reinterpret_cast<void*>(c.Rsp), &mb, sizeof(mb)) || mb.State != MEM_COMMIT ||
                (mb.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) == 0 ||
                (mb.Protect & PAGE_GUARD))
                break;
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        void* handler = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler, &frame, nullptr);
    }
}

// a test run (background window, scripted input, unattended setup or self test) never waits on a message box
bool TestRun() {
    for (const char* v : {"XBE_BACKGROUND", "XBE_PAD_SCRIPT", "XBE_SETUP_TEST", "XBE_SELFTEST"})
        if (std::getenv(v)) return true;
    return false;
}

// crash dump in CrashDumps beside the exe
LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS* e) {
    // mechassault-recomp patch: once, a crash while writing the dump does not start another; the host stack first
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
    LogHostCrash(e);
    logx::Flush();
    // the dump holds no guest memory: the guest registers and return addresses go to the log
    if (kernel::Thread* t = kernel::Current(); e && t && t->ctx) {
        auto* r = e->ExceptionRecord;
        LOGE("exception %08lX at %p on guest thread %X", r->ExceptionCode, r->ExceptionAddress, t->id);
        // mechassault-recomp patch: which recompiled function faulted
        if (uint32_t fn = dispatch::GuestFunctionAt(r->ExceptionAddress)) LOGE("  in guest function %08X", fn);
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
            uint64_t va = r->ExceptionInformation[1], g = uint64_t(reinterpret_cast<uintptr_t>(kernel::g_base));
            LOGE("  %s %llX, guest %08llX", r->ExceptionInformation[0] ? "write" : "read", (unsigned long long)va,
                 (unsigned long long)(va - g));
        }
        kernel::LogGuestStack(*t->ctx, 256);
    }
    auto dir = Paths().logs / "CrashDumps";  // breakdown-recomp patch: Paths()
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"%ls.%04u.%02u.%02u_%02u.%02u.%02u.dmp", kGame.name, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    HANDLE f = CreateFileW((dir / name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), e, FALSE};
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                      MINIDUMP_TYPE(MiniDumpWithDataSegs | MiniDumpWithHandleData | MiniDumpWithThreadInfo |
                                    MiniDumpWithUnloadedModules | MiniDumpWithIndirectlyReferencedMemory),
                      e ? &info : nullptr, nullptr, nullptr);
    CloseHandle(f);
    LOGE("crash: dump written to %ls", (dir / name).c_str());
    logx::Flush();
    // mechassault-recomp patch: tell the player what to send (not in a test run, which must never wait)
    if (!TestRun()) {
        wchar_t text[768];
        swprintf(text, 768,
                 L"%ls has crashed, sorry.\n\nA log and a crash dump were saved in\n%ls\n\nSave a problem report "
                 L"(a zip with them) on your Desktop now, to send?",
                 kGame.title, Paths().logs.c_str());
        // mechassault-recomp patch: the report is made by a new copy of the program (MechAssault.exe --save-report),
        // not from this crashed one; there are no .bat files in the package (antivirus programs flag them)
        if (MessageBoxW(nullptr, text, kGame.short_title, MB_YESNO | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND) == IDYES) {
            wchar_t exe[MAX_PATH];
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            ShellExecuteW(nullptr, L"open", exe, L"--save-report", nullptr, SW_SHOWNORMAL);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// mechassault-recomp patch: crash dumps are about 35 MB each and nothing removed them, so a player who crashed
// often had gigabytes in logs\CrashDumps; at start only the newest kKeepDumps stay (a report takes the newest 3). Never
// in the crash handler itself, where the heap may be what broke.
void PruneCrashDumps() {
    constexpr size_t kKeepDumps = 5;
    std::error_code ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> dumps;
    for (const auto& e : std::filesystem::directory_iterator(Paths().logs / "CrashDumps", ec))
        if (e.is_regular_file(ec) && e.path().extension() == L".dmp") dumps.emplace_back(e.last_write_time(ec), e.path());
    if (dumps.size() <= kKeepDumps) return;
    std::sort(dumps.begin(), dumps.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = kKeepDumps; i < dumps.size(); i++) std::filesystem::remove(dumps[i].second, ec);
    LOGR("crash dumps: removed %zu old ones, kept the newest %zu", dumps.size() - kKeepDumps, kKeepDumps);
}

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 32);
        }
}

// window thread only; mechassault-recomp patch: mode false leaves the display mode as it is (a window that opens
// minimized sets it when the player brings it back, as one minimized while playing does)
void ApplyNow(bool mode = true) {
    g_applying = true;
    struct Done {
        ~Done() { g_applying = false; }
    } done;
    const Settings& s = Get();
    // mechassault-recomp patch: the chosen display (Settings::monitor); a mode set on another one goes back first
    static std::wstring mode_device;
    HMONITOR mon = static_cast<HMONITOR>(ChosenMonitor());
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    if (g_mode_changed) {
        ChangeDisplaySettingsExW(mode_device.empty() ? mi.szDevice : mode_device.c_str(), nullptr, nullptr, 0, nullptr);
        g_mode_changed = false;
    }
    mode_device = mi.szDevice;
    Mode out = Output();
    LONG_PTR visible = IsWindowVisible(g_hwnd) ? WS_VISIBLE : 0;  // a window held back for a splash or handover stays so
    // mechassault-recomp patch: and is not activated: a relaunch's window, set up hidden while the old one still shows
    // the last picture, took the focus from it for the whole load (and from whatever the player had gone to)
    UINT hidden = visible ? 0 : SWP_NOACTIVATE;
    DEVMODEW desktop{};
    desktop.dmSize = sizeof(desktop);
    EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &desktop);
    // the desktop's own size is no mode change: switching to it anyway blanks the screen for nothing
    // breakdown-recomp patch: nor its own refresh rate; another (refresh_hz) is a mode change at any size
    uint32_t want_w = s.width && s.height ? s.width : desktop.dmPelsWidth;
    uint32_t want_h = s.width && s.height ? s.height : desktop.dmPelsHeight;
    bool other_hz = s.refresh_hz && s.refresh_hz != desktop.dmDisplayFrequency;
    if (mode && s.display_mode == DisplayMode::Fullscreen &&
        (want_w != desktop.dmPelsWidth || want_h != desktop.dmPelsHeight || other_hz)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        dm.dmPelsWidth = want_w;
        dm.dmPelsHeight = want_h;
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        if (other_hz) {
            dm.dmDisplayFrequency = s.refresh_hz;
            dm.dmFields |= DM_DISPLAYFREQUENCY;
        }
        g_mode_changed = ChangeDisplaySettingsExW(mi.szDevice, &dm, nullptr, CDS_FULLSCREEN, nullptr) == DISP_CHANGE_SUCCESSFUL;
        if (!g_mode_changed && other_hz) {
            // breakdown-recomp patch: a rate this size doesn't have: the size alone, at the display's choice of rate
            LOGR("display: no %u Hz at %ux%u, keeping the display's rate", s.refresh_hz, want_w, want_h);
            dm.dmFields &= ~DWORD(DM_DISPLAYFREQUENCY);
            if (want_w != desktop.dmPelsWidth || want_h != desktop.dmPelsHeight)
                g_mode_changed =
                    ChangeDisplaySettingsExW(mi.szDevice, &dm, nullptr, CDS_FULLSCREEN, nullptr) == DISP_CHANGE_SUCCESSFUL;
        }
        GetMonitorInfoW(mon, &mi);
    }
    if (s.display_mode == DisplayMode::Windowed) {
        RECT r{0, 0, LONG(out.width), LONG(out.height)};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        int w = r.right - r.left, h = r.bottom - r.top;
        const RECT& a = mi.rcWork;
        // mechassault-recomp patch: a window larger than the desktop's work area (the desktop resolution, the default,
        // is always: frame and taskbar) went past the screen's edges with its title bar above the top, where it can't
        // be dragged; it is made smaller to fit, in the same shape
        int fw = w - int(out.width), fh = h - int(out.height);  // the frame's share
        int aw = a.right - a.left, ah = a.bottom - a.top;
        if (out.width && out.height && (w > aw || h > ah) && aw > fw && ah > fh) {
            double k = std::min(double(aw - fw) / out.width, double(ah - fh) / out.height);
            w = int(out.width * k) + fw;
            h = int(out.height * k) + fh;
        }
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | visible);
        if (Background())
            SetWindowPos(g_hwnd, HWND_BOTTOM, a.right - w, a.bottom - h, w, h, SWP_FRAMECHANGED | SWP_NOACTIVATE);
        else
            SetWindowPos(g_hwnd, HWND_NOTOPMOST, a.left + (a.right - a.left - w) / 2, a.top + (a.bottom - a.top - h) / 2,
                         w, h, SWP_FRAMECHANGED | hidden);
    } else {
        const RECT& m = mi.rcMonitor;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, WS_POPUP | visible);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | hidden);
    }
}

// mechassault-recomp patch (issue #15): the game opens on the display it was last on. A window the player moved to
// another display (dragged, snapped, Win+Shift+arrow) makes that display the F1 > Display > Monitor choice, saved, so
// the next start, and Alt+Enter, use it instead of the main display. A resolution that display doesn't have goes back
// to its desktop size, as a pick in the menu does. A fullscreen window moved over is set up again to fill its display.

std::string DeviceName(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    std::string device;
    if (!mon || !GetMonitorInfoW(mon, &mi)) return device;
    for (const wchar_t* c = mi.szDevice; *c; c++) device += char(*c < 0x80 ? *c : '?');
    return device;
}

void FollowWindowDisplay(HWND hwnd) {
    if (g_applying || g_size_move || kernel::g_relaunching || PreviousWindow()) return;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return;
    HMONITOR now = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    if (!now) return;
    Settings& s = Get();
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(now, &mi)) return;
    std::string device = DeviceName(now);
    // Automatic (no choice) opens on the main display: staying there changes nothing
    if (device == s.monitor || (s.monitor.empty() && (mi.dwFlags & MONITORINFOF_PRIMARY))) return;
    LOGR("display: the window moved to %s, the game opens there from now on", device.c_str());
    s.monitor = device;
    if (s.width && s.height) {
        bool has = false;
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        for (DWORD i = 0; !has && EnumDisplaySettingsW(mi.szDevice, i, &dm); i++)
            has = dm.dmPelsWidth == s.width && dm.dmPelsHeight == s.height;
        if (!has) s.width = s.height = 0;
    }
    s.refresh_hz = 0;
    Save();
    if (s.display_mode != DisplayMode::Windowed) ApplyDisplay();
}

// mechassault-recomp patch: a relaunch's window, still hidden, set up in the old instance's window's place
// (handover.cpp): on its monitor, and windowed where the player had it, at its size. The game window it replaces
// was the same, so the player sees one window through the relaunch instead of a new one opening at the default place.
void PlaceAsPrevious(HWND previous) {
    NoWindowAnimations(g_hwnd);
    WINDOWPLACEMENT wp{sizeof(wp)};
    bool placed = GetWindowPlacement(previous, &wp);
    if (placed) {
        wp.flags = 0;
        wp.showCmd = SW_HIDE;
        SetWindowPlacement(g_hwnd, &wp);  // first on the old window's monitor, the settings' display when none is named
    }
    ApplyNow(!IsIconic(previous));
    if (placed && Get().display_mode == DisplayMode::Windowed) SetWindowPlacement(g_hwnd, &wp);
}

// at the handover: right under the old window, which leaves next and gives this one the focus if it had it
// (GiveForeground); minimized or maximized as it is
void ShowAsPrevious(HWND previous) {
    bool zoomed = Get().display_mode == DisplayMode::Windowed && IsZoomed(previous);
    if (IsIconic(previous)) {
        ShowWindow(g_hwnd, SW_SHOWMINNOACTIVE);
        return;
    }
    if (zoomed && GetForegroundWindow() == previous) {
        ShowWindow(g_hwnd, SW_SHOWMAXIMIZED);
        return;
    }
    if (zoomed) {  // the player is elsewhere and maximizing would take the focus: the same rectangle, not maximized
        RECT r;
        GetWindowRect(previous, &r);
        SetWindowPos(g_hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    SetWindowPos(g_hwnd, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    {
        std::lock_guard lock(UiLock());
        if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    }
    if (intptr_t result = 0; kGame.message && kGame.message(hwnd, msg, wp, lp, &result)) return result;
    switch (msg) {
        case WM_KEYDOWN:
            // mechassault-recomp patch: F3 (every thread's guest stack into the log and a GPU frame capture) is a
            // developer's key: in a player's release it did nothing useful and could write a capture, so only a
            // development layout, a test run or MECHASSAULT_DEBUG_KEYS=1 has it
            if (wp == VK_F3 && !(lp & 0x40000000) &&
                (update::DevelopmentLayout() || TestRun() || std::getenv("MECHASSAULT_DEBUG_KEYS")))
                DumpThreads();
            if (wp == VK_F8 && !(lp & 0x40000000)) MarkBug();  // mechassault-recomp patch: a play tester marks a bug
            if (wp == VK_F1 && !(lp & 0x40000000)) ToggleMenu();  // breakdown-recomp patch: settings menu, not on repeats
            // breakdown-recomp patch: F2 steps the performance overlay: off, FPS counter, counter and diagnostics
            if (wp == VK_F2 && !(lp & 0x40000000)) {
                Get().perf_overlay = (Get().perf_overlay + 1) % 3;
                Save();
            }
            return 0;
        // mechassault-recomp patch (j, 2026-12-24): Alt+Enter switches between the window and fullscreen (DXGI's own is
        // off, d3d12.cpp); not on repeats. Its WM_SYSCHAR is taken too, or Windows beeps for a menu that isn't there.
        case WM_SYSKEYDOWN:
            if (wp == VK_RETURN && (lp & 0x20000000)) {
                if (!(lp & 0x40000000)) ToggleFullscreen();
                return 0;
            }
            break;
        case WM_SYSCHAR:
            if (wp == VK_RETURN) return 0;
            break;
        // mechassault-recomp patch (issue #15): the display the window is on is remembered (FollowWindowDisplay)
        case WM_ENTERSIZEMOVE:
            g_size_move = true;
            FreezeWatchWindowBusy(true);
            break;
        case WM_EXITSIZEMOVE:
            g_size_move = false;
            FreezeWatchWindowBusy(false);
            FollowWindowDisplay(hwnd);
            break;
        case WM_WINDOWPOSCHANGED:
            if (!(reinterpret_cast<const WINDOWPOS*>(lp)->flags & SWP_NOMOVE)) FollowWindowDisplay(hwnd);
            break;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) {
                // a changed display mode steps aside for the desktop, minimized, and comes back on return; not while
                // handing over to the next instance, which runs in the same mode
                // mechassault-recomp patch: nor for the downloadable content folder picker (F1 > Game), owned by this
                // window: minimizing it hid the picker with it, leaving the game disabled under nothing to answer
                if (g_mode_changed && !kernel::g_relaunching && DlcImportStatus().state != DlcStatus::Choosing) {
                    MONITORINFOEXW mi{};
                    mi.cbSize = sizeof(mi);
                    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
                    ChangeDisplaySettingsExW(mi.szDevice, nullptr, nullptr, 0, nullptr);
                    g_mode_changed = false;
                    ShowWindow(hwnd, SW_MINIMIZE);
                }
            } else if (Get().display_mode == DisplayMode::Fullscreen &&
                       ((Get().width && Get().height) || Get().refresh_hz) && !g_mode_changed &&
                       IsWindowVisible(hwnd) && !g_apply_posted) {
                // once: restoring the window activates it again from inside the apply, and a second apply switched
                // the mode back and forth, after which presents were not taken for a while (the game stood still
                // until the next alt-tab)
                g_apply_posted = true;
                PostMessageW(hwnd, kApplyDisplay, 0, 0);
            }
            break;
        case kApplyDisplay:
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            ApplyNow();
            g_apply_posted = false;
            return 0;
        case kOpenWindow:
            CloseSplash();
            if (wp) ApplyNow();
            // mechassault-recomp patch: handed over, in the old window's place
            if (HWND previous = static_cast<HWND>(PreviousWindow())) {
                ShowAsPrevious(previous);
                return 0;
            }
            ShowWindow(hwnd, Background() ? SW_SHOWNOACTIVATE : SW_SHOW);
            if (!Background()) SetForegroundWindow(hwnd);
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

std::filesystem::path ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return std::filesystem::path(p).parent_path();
}

// mechassault-recomp patch: app.h, one package for two releases
std::filesystem::path ReleaseExe(const std::vector<uint8_t>& xbe) {
    if (!kGame.release_exe || !Paths().portable) return {};
    const wchar_t* name = kGame.release_exe(xbe);
    if (!name) return {};
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::filesystem::path exe = PackageDir() / name;
    std::error_code ec;
    if (std::filesystem::equivalent(exe, self, ec)) return {};
    return exe;
}

bool HandedOver() { return std::wcsstr(GetCommandLineW(), L"--handed-over") != nullptr; }
bool Relaunched() { return std::wcsstr(GetCommandLineW(), L"--relaunched") != nullptr; }

int HandOver(const std::filesystem::path& exe, const wchar_t* extra) {
    std::wstring line = GetCommandLineW();
    size_t args = line[0] == L'"' ? line.find(L'"', 1) + 1 : line.find(L' ');
    line = L"\"" + exe.wstring() + L"\"" + (args == std::wstring::npos ? L"" : line.substr(args)) + extra;
    if (line.find(L"--handed-over") == std::wstring::npos) line += L" --handed-over";
    LOGR("Handing over to %ls", exe.c_str());
    logx::Flush();
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;  // --prepare's progress lines go to the launcher's pipe
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        std::wstring text = L"Your copy of the game is a release this program does not run itself, and the one that "
                            L"does is missing:\n" + exe.wstring() + L"\n\nExtract the whole release again.";
        LOGE("Hand over: %ls could not start (%lu)", exe.c_str(), GetLastError());
        MessageBoxW(nullptr, text.c_str(), kGame.short_title, MB_ICONERROR);
        return -1;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return int(code);
}

// the imported game's xbe, read before anything else (no log yet): the program for its release, if not this one
std::filesystem::path ImportedReleaseExe() {
    if (!kGame.release_exe || !Paths().portable) return {};
    std::ifstream f(Paths().game / IMAGE_XBE, std::ios::binary);
    if (!f) return {};
    std::vector<uint8_t> xbe((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return ReleaseExe(xbe);
}

// set by the setup when the copy it imported is another program's release (setup.cpp)
bool g_hand_over_after_setup = false;

int Instance() {
    static const int n = [] {
        const wchar_t* p = std::wcsstr(GetCommandLineW(), L"--instance");
        return p ? std::max(0, std::min(8, _wtoi(p + 10))) : 0;
    }();
    return n;
}

void* Window() { return g_hwnd; }

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() { PostMessageW(g_hwnd, kApplyDisplay, 0, 0); }
void OpenGameWindow(bool apply) { SendMessageW(g_hwnd, kOpenWindow, apply, 0); }

namespace {

// the game window's monitor's refresh rate, read again each second (a mode change, a move to another monitor); 0
// when unreadable
uint32_t RefreshRate() {
    static uint32_t rate = 0;
    static ULONGLONG next = 0;
    if (ULONGLONG now = GetTickCount64(); now >= next) {
        next = now + 1000;
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        rate = GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi) &&
                       EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1
                   ? mode.dmDisplayFrequency
                   : 0;
    }
    return rate;
}

}  // namespace

bool SyncToDisplay() {
    const Settings& s = Get();
    if (!s.vsync) return false;
    uint32_t hz = RefreshRate();
    return !(s.fps_cap > kFpsCapRefresh && hz && s.fps_cap > hz + 1);
}

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = RefreshRate();
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
    // mechassault-recomp patch: a high-resolution waitable timer sleeps to within 0.3 ms of the deadline, so the last
    // 2 ms are no longer spent yielding in a loop (a share of a core at 60 fps); Sleep(1) steps where it is missing
    static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer) {
        auto left = next - clock::now() - std::chrono::microseconds(300);
        if (left > std::chrono::microseconds(100)) {
            LARGE_INTEGER due;
            due.QuadPart = -int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(left).count() / 100);
            if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(timer, 100);
        }
    } else {
        while (clock::now() + std::chrono::milliseconds(2) < next) Sleep(1);
    }
    while (clock::now() < next) std::this_thread::yield();
}

}  // namespace app

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetUnhandledExceptionFilter(app::WriteCrashDump);
    std::signal(SIGABRT, [](int) { app::WriteCrashDump(nullptr); });
    timeBeginPeriod(1);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // one log a session: a relaunch into another image carries on its predecessor's
    bool relaunched = std::wcsstr(GetCommandLineW(), L"--relaunched") != nullptr;
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    // mechassault-recomp patch: --check-updates and --install-update are runs of their own, logged apart (app/update.h)
    bool check_updates = std::wcsstr(GetCommandLineW(), L"--check-updates") != nullptr;
    bool install_update = std::wcsstr(GetCommandLineW(), L"--install-update") != nullptr;
    // mechassault-recomp patch: --save-report too ("Make a problem report.bat"), into the same log as the updater's
    bool save_report = std::wcsstr(GetCommandLineW(), L"--save-report") != nullptr;
    // and --check-copy [path] ("Check my MechAssault copy.bat", src/common/check_copy.cpp)
    bool check_copy = std::wcsstr(GetCommandLineW(), L"--check-copy") != nullptr;
    // and --prepare, RecompLauncher's setup step (app/prepare.cpp), logged on its own
    bool prepare = std::wcsstr(GetCommandLineW(), L"--prepare") != nullptr;
    if (check_updates || install_update || save_report || check_copy) log += "-update";
    if (prepare) log += "-prepare";
    // mechassault-recomp patch: this program waits for the game, which runs as its child (app/session.h): leaving a
    // mission restarts the game, and what started this one must not take that for the end of play. Not under a debugger,
    // nor on Wine, where Proton itself waits for every program
    if (!(check_updates || install_update || save_report || check_copy || prepare) && !relaunched && !app::Hosted() &&
        !IsDebuggerPresent() && !app::OnWine())
        if (int code = 0; app::HostSession(&code)) return code;
    // mechassault-recomp patch: a game already imported that another program of the package runs (the original 2002
    // release): that one starts in this one's place, for the game, its setup and --prepare alike
    if (!(check_updates || install_update || save_report || check_copy) && !app::HandedOver())
        if (std::filesystem::path other = app::ImportedReleaseExe(); !other.empty()) return app::HandOver(other);
    // mechassault-recomp patch: a program handed over to in the middle of a setup carries on its log (--carry-log)
    bool carry_log = std::wcsstr(GetCommandLineW(), L"--carry-log") != nullptr;
    logx::Init(app::Paths().logs.string(), log, relaunched || carry_log);  // breakdown-recomp patch: Paths()
    if (prepare) logx::FileOnly();  // mechassault-recomp patch: RecompLauncher reads its own lines only
    // mechassault-recomp patch: the build first
    LOGR("%s %s", app::kGame.log, *app::kGame.version ? app::kGame.version : "(no version: built outside git)");
    app::update::Cleanup();  // what an update left behind, at every start
    if (!(check_updates || install_update || save_report || check_copy || prepare)) app::PruneCrashDumps();
    if (save_report) return app::ReportCommand();
    if (prepare) {
        app::Load();
        int code = app::PrepareCommand();
        logx::Flush();
        return code;
    }
    if (check_copy) {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::wstring path;
        for (int i = 1; argv && i + 1 < argc; i++)
            if (std::wcscmp(argv[i], L"--check-copy") == 0) path = argv[i + 1];
        if (argv) LocalFree(argv);
        int code = mechassault::CheckCopyCommand(path);
        logx::Flush();
        return code;
    }
    if (check_updates || install_update) {
        app::Load();
        int code = app::update::CommandLine(install_update);
        logx::Flush();
        return code;
    }
    app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else app::LogSystem();

    // breakdown-recomp patch: a portable release opens its installer while the game is not imported or its code not
    // built for this exe (the first start, an update)
    app::GameFiles game;
    bool have_game = false;
    if (const gameimport::Profile* profile = app::kGame.profile; profile && app::Paths().portable) {
        bool imported = gameimport::Imported(app::Paths().game, *profile);
        if (imported) {
            if (!app::FindGame(game)) return 1;
            have_game = true;
        }
        // mechassault-recomp patch: --setup (an update's restart) opens the setup whatever it finds
        // mechassault-recomp patch: not again in a relaunch at a mission's end, which keeps the command line
        bool asked = std::wcsstr(GetCommandLineW(), L"--setup") != nullptr && !relaunched;
        if (!imported || asked || app::GameCodeStale(game)) {
            bool done = app::RunSetup(*profile, game, have_game);
            // mechassault-recomp patch: the copy just imported is another program's release: its setup carries on
            if (app::g_hand_over_after_setup) {
                std::filesystem::path other = app::ReleaseExe(game.xbe);
                return other.empty() ? 1 : app::HandOver(other, L" --setup --setup-build --carry-log");
            }
            if (!done) return 0;
            have_game = true;
        }
    }
    if (!have_game && !app::FindGame(game)) return 1;
    if (!app::PrepareGameCode(game)) return 1;

    bool splash = !app::Background() && app::OpenSplash(), handover = app::StartHandover();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = app::WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = app::kGame.name;
    RegisterClassExW(&wc);
    app::g_hwnd = CreateWindowExW(0, wc.lpszClassName, app::kGame.title, WS_POPUP, 0, 0, 1280, 720,
                                  nullptr, nullptr, inst, nullptr);
    // behind a splash the window stays hidden until the game's first frame; handed over, it is set up hidden
    if (handover) {
        // mechassault-recomp patch: in the old window's place when the old instance named it
        if (HWND previous = static_cast<HWND>(app::PreviousWindow())) app::PlaceAsPrevious(previous);
        else app::ApplyNow();
    } else if (!splash) {
        app::ApplyNow();
        ShowWindow(app::g_hwnd, app::Background() ? SW_SHOWNOACTIVATE : SW_SHOW);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    app::LoadMenuFont();  // mechassault-recomp patch: the menu font, before the renderer builds the font atlas
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplWin32_Init(app::g_hwnd);

    input::Init();
    if (app::kGame.window) app::kGame.window(app::g_hwnd);
    // breakdown-recomp patch: the hard disk in Paths().saves; a second instance's beside it with its number
    std::filesystem::path hdd = app::SavesDir();  // mechassault-recomp patch: the player's save location
    if (app::Instance() > 1) hdd += std::to_wstring(app::Instance());
    if (app::Instance())
        SetWindowTextW(app::g_hwnd, (std::wstring(app::kGame.title) + L" [" + std::to_wstring(app::Instance()) + L"]").c_str());
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), hdd.string())) {
        MessageBoxW(app::g_hwnd, L"The game failed to start, see the log in the logs folder.", app::kGame.short_title,
                    MB_ICONERROR);
        return 1;
    }
    app::StartFreezeWatch();  // mechassault-recomp patch: a freeze report after 10 s with no new frame

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (app::g_mode_changed) ChangeDisplaySettingsW(nullptr, 0);
    logx::Flush();
    kernel::Shutdown(0);
}
