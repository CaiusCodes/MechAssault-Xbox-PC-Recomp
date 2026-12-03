// breakdown-recomp patch (native Linux build): the part of Win32 the runtime and the game's hooks use, on SDL3 and
// POSIX. The COM basics (HRESULT, GUID, IUnknown's macros) are vkd3d-proton's, so the D3D12 interfaces it declares
// and this agree. HWND stands for the game's SDL_Window.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <vkd3d_windows.h>
#include <vkd3d_d3dcommon.h>  // IUnknown, and HWND, HMODULE, LUID and RECT as vkd3d-proton declares them

#include <SDL3/SDL.h>
#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <iterator>
#include <string>
#include <thread>

typedef void* HINSTANCE;
typedef void* HCURSOR;
typedef void* HICON;
typedef void* HMONITOR;
typedef void* HDC;
typedef void* FARPROC;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef uintptr_t UINT_PTR;
typedef intptr_t INT_PTR;
typedef uintptr_t DWORD_PTR;
typedef unsigned short WORD;
typedef short SHORT;
typedef unsigned short USHORT;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG;
typedef const wchar_t* PCWSTR;
typedef wchar_t* PWSTR;
typedef char* LPSTR;
typedef void* LPVOID;
typedef const void* LPCVOID;
typedef DWORD* LPDWORD;
#ifndef CALLBACK
#define CALLBACK
#endif
#ifndef APIENTRY
#define APIENTRY
#endif

typedef RECT* LPRECT;
struct POINT {
    LONG x, y;
};
typedef union _LARGE_INTEGER {
    struct {
        DWORD LowPart;
        LONG HighPart;
    };
    LONGLONG QuadPart;
} LARGE_INTEGER;

#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#define LOWORD(v) ((WORD)((uintptr_t)(v) & 0xFFFF))
#define HIWORD(v) ((WORD)(((uintptr_t)(v) >> 16) & 0xFFFF))
#define MAKELPARAM(l, h) ((LPARAM)(DWORD)(((WORD)(l)) | ((DWORD)((WORD)(h))) << 16))
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#define GET_WHEEL_DELTA_WPARAM(wp) ((short)HIWORD(wp))
#define WHEEL_DELTA 120
#define MAKEINTRESOURCEW(i) ((const wchar_t*)(uintptr_t)(uint16_t)(i))
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED 0xFFFFFFFFu
#define ZeroMemory(p, n) std::memset((p), 0, (n))
#define _countof(a) std::size(a)
enum { THREAD_PRIORITY_LOWEST = -2, THREAD_PRIORITY_BELOW_NORMAL = -1, THREAD_PRIORITY_NORMAL = 0,
       THREAD_PRIORITY_ABOVE_NORMAL = 1, THREAD_PRIORITY_HIGHEST = 2 };
struct SYSTEMTIME {
    WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
};

// window messages the game's hooks name (GameInfo::message gets the ones the Linux host makes from SDL events)
enum : uint32_t {
    WM_DESTROY = 0x0002, WM_MOVE = 0x0003, WM_SIZE = 0x0005, WM_ACTIVATE = 0x0006, WM_SETFOCUS = 0x0007,
    WM_KILLFOCUS = 0x0008, WM_CLOSE = 0x0010, WM_SETCURSOR = 0x0020, WM_NCLBUTTONDOWN = 0x00A1,
    WM_NCRBUTTONDOWN = 0x00A4, WM_INPUT = 0x00FF, WM_KEYDOWN = 0x0100, WM_KEYUP = 0x0101, WM_CHAR = 0x0102,
    WM_SYSKEYDOWN = 0x0104, WM_SYSKEYUP = 0x0105, WM_MOUSEMOVE = 0x0200, WM_LBUTTONDOWN = 0x0201,
    WM_LBUTTONUP = 0x0202, WM_RBUTTONDOWN = 0x0204, WM_RBUTTONUP = 0x0205, WM_MBUTTONDOWN = 0x0207,
    WM_MBUTTONUP = 0x0208, WM_MOUSEWHEEL = 0x020A, WM_XBUTTONDOWN = 0x020B, WM_XBUTTONUP = 0x020C,
    WM_ENTERSIZEMOVE = 0x0231, WM_EXITSIZEMOVE = 0x0232, WM_APP = 0x8000,
};
enum { WA_INACTIVE = 0, WA_ACTIVE = 1, HTCLIENT = 1 };
// virtual keys
enum : int {
    VK_LBUTTON = 0x01, VK_RBUTTON = 0x02, VK_CANCEL = 0x03, VK_MBUTTON = 0x04, VK_XBUTTON1 = 0x05, VK_XBUTTON2 = 0x06, VK_BACK = 0x08,
    VK_TAB = 0x09, VK_RETURN = 0x0D, VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12, VK_PAUSE = 0x13,
    VK_CAPITAL = 0x14, VK_ESCAPE = 0x1B, VK_SPACE = 0x20, VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_END = 0x23,
    VK_HOME = 0x24, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2D, VK_DELETE = 0x2E,
    VK_LWIN = 0x5B, VK_RWIN = 0x5C, VK_NUMPAD0 = 0x60, VK_NUMPAD1 = 0x61, VK_NUMPAD2 = 0x62, VK_NUMPAD3 = 0x63,
    VK_NUMPAD4 = 0x64, VK_NUMPAD5 = 0x65, VK_NUMPAD6 = 0x66, VK_NUMPAD7 = 0x67, VK_NUMPAD8 = 0x68, VK_NUMPAD9 = 0x69, VK_MULTIPLY = 0x6A, VK_ADD = 0x6B, VK_SUBTRACT = 0x6D,
    VK_DECIMAL = 0x6E, VK_DIVIDE = 0x6F, VK_F1 = 0x70, VK_F2 = 0x71, VK_F3 = 0x72, VK_F4 = 0x73, VK_F5 = 0x74,
    VK_F6 = 0x75, VK_F7 = 0x76, VK_F8 = 0x77, VK_F9 = 0x78, VK_F10 = 0x79, VK_F11 = 0x7A, VK_F12 = 0x7B,
    VK_LSHIFT = 0xA0, VK_RSHIFT = 0xA1, VK_LCONTROL = 0xA2, VK_RCONTROL = 0xA3, VK_LMENU = 0xA4, VK_RMENU = 0xA5,
    VK_OEM_1 = 0xBA, VK_OEM_PLUS = 0xBB, VK_OEM_COMMA = 0xBC, VK_OEM_MINUS = 0xBD, VK_OEM_PERIOD = 0xBE,
    VK_OEM_2 = 0xBF, VK_OEM_3 = 0xC0, VK_OEM_4 = 0xDB, VK_OEM_5 = 0xDC, VK_OEM_6 = 0xDD, VK_OEM_7 = 0xDE,
};

// message boxes
enum : unsigned {
    MB_OK = 0, MB_OKCANCEL = 1, MB_YESNOCANCEL = 3, MB_YESNO = 4, MB_ICONERROR = 0x10, MB_ICONQUESTION = 0x20,
    MB_ICONWARNING = 0x30, MB_ICONINFORMATION = 0x40, MB_DEFBUTTON2 = 0x100, MB_TOPMOST = 0x40000,
};
enum { IDOK = 1, IDCANCEL = 2, IDYES = 6, IDNO = 7 };
enum { CP_UTF8 = 65001 };

namespace win32compat {
std::string Utf8(const wchar_t* w);
std::wstring Wide(const char* s);
int MessageBox(void* window, const std::string& text, const std::string& caption, unsigned flags);
bool KeyDown(int vk);  // the keyboard and mouse as SDL last saw them
void Close(void* window);
}  // namespace win32compat

#ifndef XBE_COMPAT_SLEEP  // winsock2.h's stand-in has it too
#define XBE_COMPAT_SLEEP
inline void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
#endif
inline ULONGLONG GetTickCount64() { return SDL_GetTicks(); }
inline DWORD GetTickCount() { return DWORD(SDL_GetTicks()); }
inline BOOL QueryPerformanceCounter(LARGE_INTEGER* c) {
    c->QuadPart = LONGLONG(SDL_GetPerformanceCounter());
    return TRUE;
}
inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* f) {
    f->QuadPart = LONGLONG(SDL_GetPerformanceFrequency());
    return TRUE;
}
inline SHORT GetAsyncKeyState(int vk) { return win32compat::KeyDown(vk) ? SHORT(0x8000) : 0; }
inline SHORT GetKeyState(int vk) { return GetAsyncKeyState(vk); }
inline int MessageBoxW(HWND w, const wchar_t* text, const wchar_t* caption, unsigned flags) {
    return win32compat::MessageBox(w, win32compat::Utf8(text), win32compat::Utf8(caption), flags);
}
inline int MessageBoxA(HWND w, const char* text, const char* caption, unsigned flags) {
    return win32compat::MessageBox(w, text ? text : "", caption ? caption : "", flags);
}
inline BOOL PostMessageW(HWND w, UINT msg, WPARAM, LPARAM) {
    if (msg == WM_CLOSE) win32compat::Close(w);
    return TRUE;
}
// a module: the process's own namespace (the exe and the libraries it links, vkd3d-proton's d3d12 among them)
inline HMODULE GetModuleHandleW(const wchar_t*) { return dlopen(nullptr, RTLD_NOW); }
inline HMODULE GetModuleHandleA(const char*) { return dlopen(nullptr, RTLD_NOW); }
inline FARPROC GetProcAddress(HMODULE m, const char* name) { return m ? dlsym(m, name) : nullptr; }
// the game's window has the keyboard focus or not
inline HWND GetForegroundWindow() { return SDL_WasInit(SDL_INIT_VIDEO) ? HWND(SDL_GetKeyboardFocus()) : nullptr; }
inline DWORD GetWindowThreadProcessId(HWND w, DWORD* pid) {
    if (pid) *pid = DWORD(getpid());
    return w ? 1 : 0;
}
// the drawable size in pixels (the Linux host gives the hooks mouse positions in pixels too)
inline BOOL GetClientRect(HWND w, RECT* r) {
    int pw = 0, ph = 0;
    if (!w || !SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(w), &pw, &ph)) return FALSE;
    *r = {0, 0, pw, ph};
    return TRUE;
}
inline HCURSOR LoadCursorW(void*, const wchar_t*) { return nullptr; }
inline HCURSOR SetCursor(HCURSOR) { return nullptr; }
inline DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* buf, DWORD size) {
    const char* v = std::getenv(win32compat::Utf8(name).c_str());
    if (!v) return 0;
    std::wstring w = win32compat::Wide(v);
    if (!buf || size <= w.size()) return DWORD(w.size() + 1);
    std::wmemcpy(buf, w.c_str(), w.size() + 1);
    return DWORD(w.size());
}
inline DWORD GetEnvironmentVariableA(const char* name, char* buf, DWORD size) {
    const char* v = std::getenv(name);
    if (!v) return 0;
    size_t n = std::strlen(v);
    if (!buf || size <= n) return DWORD(n + 1);
    std::memcpy(buf, v, n + 1);
    return DWORD(n);
}
inline int WideCharToMultiByte(UINT, DWORD, const wchar_t* w, int n, char* out, int size, const char*, BOOL*) {
    std::string s = win32compat::Utf8(n < 0 ? std::wstring(w).c_str() : std::wstring(w, size_t(n)).c_str());
    if (n < 0) s.push_back('\0');
    if (!out || !size) return int(s.size());
    int k = std::min(int(s.size()), size);
    std::memcpy(out, s.data(), size_t(k));
    return k;
}
inline int MultiByteToWideChar(UINT, DWORD, const char* s, int n, wchar_t* out, int size) {
    std::wstring w = win32compat::Wide(n < 0 ? std::string(s).c_str() : std::string(s, size_t(n)).c_str());
    if (n < 0) w.push_back(L'\0');
    if (!out || !size) return int(w.size());
    int k = std::min(int(w.size()), size);
    std::wmemcpy(out, w.data(), size_t(k));
    return k;
}
inline FILE* _wfopen(const wchar_t* path, const wchar_t* mode) {
    return std::fopen(win32compat::Utf8(path).c_str(), win32compat::Utf8(mode).c_str());
}
// std::filesystem::path::c_str() is narrow on Linux
inline FILE* _wfopen(const char* path, const wchar_t* mode) { return std::fopen(path, win32compat::Utf8(mode).c_str()); }
inline void OutputDebugStringA(const char* s) { std::fputs(s, stderr); }
inline HANDLE GetCurrentThread() { return nullptr; }
inline DWORD GetCurrentThreadId() { return DWORD(gettid()); }
// a thread's priority as its nice value (Linux threads each have one): below normal is nicer
inline BOOL SetThreadPriority(HANDLE, int priority) {
    return setpriority(PRIO_PROCESS, id_t(gettid()), -2 * priority) == 0;
}
inline void GetLocalTime(SYSTEMTIME* st) {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tm t;
    localtime_r(&ts.tv_sec, &t);
    *st = {WORD(t.tm_year + 1900), WORD(t.tm_mon + 1), WORD(t.tm_wday), WORD(t.tm_mday), WORD(t.tm_hour),
           WORD(t.tm_min), WORD(t.tm_sec), WORD(ts.tv_nsec / 1000000)};
}
// events as vkd3d-proton takes them on Linux (ID3D12Fence::SetEventOnCompletion): an eventfd as the handle
inline HANDLE CreateEventW(void*, BOOL, BOOL initial, const wchar_t*) {
    int fd = eventfd(initial ? 1 : 0, EFD_CLOEXEC);
    if (fd == 0) {  // a handle of 0 reads as none
        fd = dup(fd);
        close(0);
    }
    return fd > 0 ? reinterpret_cast<HANDLE>(intptr_t(fd)) : nullptr;
}
inline HANDLE CreateEventA(void* sa, BOOL manual, BOOL initial, const char*) { return CreateEventW(sa, manual, initial, nullptr); }
#define CreateEvent CreateEventA
inline BOOL SetEvent(HANDLE h) {
    uint64_t one = 1;
    return h && write(int(intptr_t(h)), &one, sizeof one) == sizeof one;
}
inline DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    if (!h) return WAIT_FAILED;
    pollfd p{int(intptr_t(h)), POLLIN, 0};
    int r = poll(&p, 1, ms == INFINITE ? -1 : int(ms));
    if (r == 0) return WAIT_TIMEOUT;
    if (r < 0) return WAIT_FAILED;
    uint64_t v;
    (void)!read(p.fd, &v, sizeof v);
    return WAIT_OBJECT_0;
}
inline BOOL CloseHandle(HANDLE h) { return h && close(int(intptr_t(h))) == 0; }
inline HMODULE LoadLibraryA(const char*) { return dlopen(nullptr, RTLD_NOW); }
inline HMODULE LoadLibraryW(const wchar_t*) { return dlopen(nullptr, RTLD_NOW); }
inline BOOL FreeLibrary(HMODULE) { return TRUE; }
inline DWORD GetCurrentProcessId() { return DWORD(getpid()); }
inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(intptr_t(-1)); }
[[noreturn]] inline BOOL TerminateProcess(HANDLE, UINT code) { _exit(int(code)); }
enum : DWORD { NORMAL_PRIORITY_CLASS = 0x20, IDLE_PRIORITY_CLASS = 0x40, BELOW_NORMAL_PRIORITY_CLASS = 0x4000 };
// a test run asks for a lower priority to leave the PC to its user: not on Linux, where a nice value is per thread and
// the game's threads at different values lost the frame to each other (and Proton ignores it too)
inline BOOL SetPriorityClass(HANDLE, DWORD) { return TRUE; }
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_NORMAL 0x80u
inline DWORD GetFileAttributesA(const char* path) {
    struct stat st;
    if (!path || stat(path, &st) != 0) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}
inline DWORD GetFileAttributesW(const wchar_t* path) { return GetFileAttributesA(win32compat::Utf8(path).c_str()); }
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define _wcsicmp wcscasecmp
