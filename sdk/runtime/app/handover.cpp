// A title may relaunch itself between the front end and a level (a quick reboot on the Xbox, a new process here).
// The old instance keeps its window up in kernel::Relaunch until this one has presented its first frames, so the
// kept picture stays on screen through the switch. Here the window is created hidden and opens at that point.
// mechassault-recomp patch: and it opens in the old window's place, so the player sees one window throughout: the old
// instance names its window to this one (PassWindow, through the environment the new process inherits), main.cpp sets
// the new window up where the old one is and shows it right under it, and the old instance hands over the focus if it
// had it (GiveForeground) before it leaves. Neither window animates.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <thread>

#include "app/app.h"
#include "core/log.h"
#include "kernel/kernel.h"

namespace app {

namespace {
HANDLE g_ready = nullptr;
std::atomic<bool> g_handing{false};
std::atomic<HWND> g_previous{nullptr};  // mechassault-recomp patch: the old instance's game window, until the handover
constexpr wchar_t kPreviousWindow[] = L"XBE_PREVIOUS_WINDOW";

bool IsGameWindow(HWND h) {
    wchar_t cls[64];
    return h && IsWindow(h) && GetClassNameW(h, cls, 64) && std::wcscmp(cls, kGame.name) == 0;
}
}  // namespace

void NoWindowAnimations(void* hwnd) {
    BOOL off = TRUE;
    DwmSetWindowAttribute(static_cast<HWND>(hwnd), DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
}

bool StartHandover() {
    g_ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, kernel::HandoverEvent(GetCurrentProcessId()).c_str());
    g_handing = g_ready != nullptr;
    // mechassault-recomp patch: the old window, named by the instance that started this one
    wchar_t name[32] = {};
    if (GetEnvironmentVariableW(kPreviousWindow, name, 32) && name[0]) {
        SetEnvironmentVariableW(kPreviousWindow, nullptr);  // not passed on to what this instance starts
        HWND h = reinterpret_cast<HWND>(uintptr_t(std::wcstoull(name, nullptr, 16)));
        if (g_handing && IsGameWindow(h)) g_previous = h;
    }
    if (g_handing) LOGI("handover: the previous instance waits for the first frames%s", g_previous ? ", in its window's place" : "");
    // mechassault-recomp patch (restart review): a start that draws nothing for 30 s (stuck, or very slow) opens its
    // window anyway and lets the old instance go, which waits 45 s at most (kernel::Relaunch). Before, the window
    // stayed hidden until the first frames, and the game seemed gone while it still ran
    if (g_handing)
        std::thread([] {
            for (int i = 0; i < 300 && g_handing; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!g_handing) return;
            LOGR("handover: nothing drawn after 30 s, the window opens anyway");
            FinishHandover();
        }).detach();
    return g_handing;
}

bool HandingOver() { return g_handing; }

void* PreviousWindow() {
    HWND h = g_previous;
    return IsWindow(h) ? h : nullptr;
}

void FinishHandover() {
    if (!g_handing.exchange(false)) return;
    OpenGameWindow(false);
    SetEvent(g_ready);
    CloseHandle(g_ready);
    g_previous = nullptr;
}

void PassWindow() {
    HWND hwnd = static_cast<HWND>(Window());
    if (!hwnd) return;
    NoWindowAnimations(hwnd);  // the new window is under it when it goes: no closing animation
    wchar_t name[32];
    std::swprintf(name, 32, L"%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)));
    SetEnvironmentVariableW(kPreviousWindow, name);
}

void GiveForeground(unsigned long process) {
    HWND mine = static_cast<HWND>(Window());
    if (!mine || GetForegroundWindow() != mine) return;  // the player is elsewhere: the new window stays behind
    struct Find {
        DWORD process;
        HWND found;
    } f{process, nullptr};
    EnumWindows(
        [](HWND h, LPARAM p) -> BOOL {
            auto& f = *reinterpret_cast<Find*>(p);
            DWORD owner = 0;
            GetWindowThreadProcessId(h, &owner);
            if (owner != f.process || !IsWindowVisible(h) || !IsGameWindow(h)) return TRUE;
            f.found = h;
            return FALSE;
        },
        LPARAM(&f));
    // this instance has the foreground, so it may give it away (the new one's own right lapses with any input)
    if (f.found && !SetForegroundWindow(f.found)) LOGW("handover: the new window did not take the focus");
}

}  // namespace app
