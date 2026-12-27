// breakdown-recomp patch (native Linux build): the host on Linux, in place of app/main.cpp: an SDL3 window (Wayland or
// X11, the D3D12 renderer draws into it through vkd3d-proton), its event loop on the main thread, ImGui's SDL3 backend,
// crash logging, frame pacing. The game is described by app::kGame as on Windows.
#include <SDL3/SDL.h>

#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>  // mechassault-recomp patch: ImportedReleaseExe
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>

#include <windows.h>  // the Win32 messages and keys the game's window hook takes

#include "app/app.h"
#include "app/overlay.h"
#include "app/update.h"
#include "core/diag.h"
#include "core/game_import.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/kernel.h"
#include "platform/linux/linux_host.h"
#include "platform/linux/game_code_linux.h"

namespace dispatch {
uint32_t GuestFunctionAt(const void* pc);  // cpu/dispatch.cpp
}

namespace app {

namespace {

SDL_Window* g_window = nullptr;
std::vector<std::string> g_args;
Uint32 g_event_apply = 0, g_event_open = 0;
std::mutex g_open_lock;
std::condition_variable g_open_cv;
uint64_t g_open_asked = 0, g_open_done = 0;

// a crash: the fault, the thread and a host backtrace into the log and to stderr, then the default action
void Crash(int sig, siginfo_t* info, void* uc) {
    char name[32] = "?", line[200];
    pthread_getname_np(pthread_self(), name, sizeof name);
    int n = std::snprintf(line, sizeof line, "crash: signal %d at address %p in thread '%s'\n", sig, info->si_addr, name);
    if (n > 0) (void)!write(2, line, size_t(n));
    LOGR("crash: signal %d at address %p in thread '%s'", sig, info->si_addr, name);
    // mechassault-recomp patch: what the Windows crash handler logs too (main.cpp WriteCrashDump): the guest thread,
    // the recompiled function that faulted (from the host program counter in the signal's context), the fault's guest
    // address and the guest registers and stack; a Deck crash log said only where in the host program it happened
    if (kernel::Thread* t = kernel::Current(); t && t->ctx) {
        const void* pc = nullptr;
#if defined(__x86_64__)
        if (uc) pc = reinterpret_cast<const void*>(static_cast<ucontext_t*>(uc)->uc_mcontext.gregs[REG_RIP]);
#endif
        LOGR("crash: signal %d at %p on guest thread %X", sig, pc, t->id);
        if (uint32_t fn = pc ? dispatch::GuestFunctionAt(pc) : 0) LOGR("  in guest function %08X", fn);
        if (sig == SIGSEGV || sig == SIGBUS) {
            uint64_t va = uint64_t(reinterpret_cast<uintptr_t>(info->si_addr));
            uint64_t g = uint64_t(reinterpret_cast<uintptr_t>(kernel::g_base));
            LOGR("  access %llX, guest %08llX", (unsigned long long)va, (unsigned long long)(va - g));
        }
        kernel::LogGuestStack(*t->ctx, 256);
        logx::Flush();
    }
    void* frames[64];
    int count = backtrace(frames, 64);
    backtrace_symbols_fd(frames, count, 2);
    if (char** syms = backtrace_symbols(frames, count)) {
        for (int i = 0; i < count; i++) LOGR("crash: #%02d %s", i, syms[i]);
        free(syms);
    }
    logx::Flush();
    signal(sig, SIG_DFL);
    raise(sig);
}

bool HasArg(const char* a) {
    return std::find(g_args.begin(), g_args.end(), std::string(a)) != g_args.end();
}

// window thread only: the window's size and fullscreen state from the settings (a test run: a small window)
void ApplyNow() {
    if (!g_window) return;
    if (Testing()) {
        int w = 480, h = 360;
        if (std::string ws = TestOption("window"); !ws.empty()) {
            int tw = 0, th = 0;
            if (std::sscanf(ws.c_str(), "%dx%d", &tw, &th) == 2 && tw >= 160 && th >= 120) w = tw, h = th;
        }
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowSize(g_window, w, h);
        return;
    }
    const Settings& s = Get();
    if (s.display_mode == DisplayMode::Windowed) {
        Mode out = Output();
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowSize(g_window, int(out.width), int(out.height));
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    } else {
        // Linux has no display mode change for a window (Wayland never, X11 rarely): borderless fullscreen at the
        // desktop's mode either way; the render scale sets the picture's size
        SDL_SetWindowFullscreenMode(g_window, nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    }
}

void ShowWindowNow() {
    if (!g_window) return;
    SDL_ShowWindow(g_window);
    if (!Testing() && !Background()) SDL_RaiseWindow(g_window);
}

// the game's own window hook (GameInfo::message) takes Win32 messages: the keys it asks about are passed on so
int Vk(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 'A' + (sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return '1' + (sc - SDL_SCANCODE_1);
    if (sc == SDL_SCANCODE_0) return '0';
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return 0x70 + (sc - SDL_SCANCODE_F1);
    switch (sc) {
        case SDL_SCANCODE_RETURN: return 0x0D;
        case SDL_SCANCODE_ESCAPE: return 0x1B;
        case SDL_SCANCODE_BACKSPACE: return 0x08;
        case SDL_SCANCODE_TAB: return 0x09;
        case SDL_SCANCODE_SPACE: return 0x20;
        case SDL_SCANCODE_LEFT: return 0x25;
        case SDL_SCANCODE_UP: return 0x26;
        case SDL_SCANCODE_RIGHT: return 0x27;
        case SDL_SCANCODE_DOWN: return 0x28;
        case SDL_SCANCODE_GRAVE: return 0xC0;
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
        case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
        case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
        default: return 0;
    }
}

void HostKey(int vk, bool repeat) {
    if (repeat) return;
    if (vk == 0x70) ToggleMenu();  // F1: the settings menu
    if (vk == 0x71) {              // F2: the performance overlay, off, FPS counter, counter and diagnostics
        Get().perf_overlay = (Get().perf_overlay + 1) % 3;
        Save();
    }
    if (vk == 0x77) MarkBug();  // F8: a play tester marks a bug
    // mechassault-recomp patch (j, 2026-12-24): Alt+Enter, the window to fullscreen and back
    if (vk == 0x0D && (SDL_GetModState() & SDL_KMOD_ALT)) ToggleFullscreen();
}

// a Win32 message to the game's window hook (GameInfo::message), made of an SDL event
void ToGame(uint32_t msg, uintptr_t wp, intptr_t lp) {
    intptr_t result = 0;
    if (kGame.message) kGame.message(g_window, msg, wp, lp, &result);
}

// a mouse position in the window, in pixels, as Win32's client coordinates
intptr_t PointParam(float x, float y) {
    float d = SDL_GetWindowPixelDensity(g_window);
    return MAKELPARAM(int(x * d), int(y * d));
}

bool HandleEvent(const SDL_Event& e) {
    {
        std::lock_guard lock(UiLock());
        if (ImGui::GetCurrentContext()) ImGui_ImplSDL3_ProcessEvent(&e);
    }
    if (e.type == g_event_apply) {
        ApplyNow();
        return true;
    }
    if (e.type == g_event_open) {
        if (e.user.code) ApplyNow();
        ShowWindowNow();
        std::lock_guard lock(g_open_lock);
        g_open_done++;
        g_open_cv.notify_all();
        return true;
    }
    switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            return false;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            int vk = Vk(e.key.scancode);
            bool down = e.type == SDL_EVENT_KEY_DOWN;
            intptr_t result = 0;
            uintptr_t lp = (e.key.repeat ? 0x40000000u : 0) | (down ? 0 : 0xC0000000u);
            if (vk && kGame.message && kGame.message(g_window, down ? WM_KEYDOWN : WM_KEYUP, uintptr_t(vk), intptr_t(lp), &result))
                break;
            if (down && vk) HostKey(vk, e.key.repeat);
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            ToGame(WM_MOUSEMOVE, 0, PointParam(e.motion.x, e.motion.y));
            // the counts moved, fractions kept for the next event (mouse look takes whole ones)
            static float fx = 0, fy = 0;
            fx += e.motion.xrel;
            fy += e.motion.yrel;
            int dx = int(fx), dy = int(fy);
            fx -= float(dx);
            fy -= float(dy);
            if (dx || dy) ToGame(WM_INPUT, 0, linuxhost::MotionParam(dx, dy));
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            uint32_t msg = e.button.button == SDL_BUTTON_LEFT    ? (down ? WM_LBUTTONDOWN : WM_LBUTTONUP)
                           : e.button.button == SDL_BUTTON_RIGHT ? (down ? WM_RBUTTONDOWN : WM_RBUTTONUP)
                           : e.button.button == SDL_BUTTON_MIDDLE ? (down ? WM_MBUTTONDOWN : WM_MBUTTONUP)
                                                                  : (down ? WM_XBUTTONDOWN : WM_XBUTTONUP);
            ToGame(msg, 0, PointParam(e.button.x, e.button.y));
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            int notches = int(e.wheel.y * WHEEL_DELTA);
            if (notches) ToGame(WM_MOUSEWHEEL, uintptr_t(uint16_t(int16_t(notches))) << 16, PointParam(e.wheel.mouse_x, e.wheel.mouse_y));
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            ToGame(WM_ACTIVATE, WA_ACTIVE, 0);
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            ToGame(WM_ACTIVATE, WA_INACTIVE, 0);
            ToGame(WM_KILLFOCUS, 0, 0);
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            ToGame(WM_SIZE, 0, MAKELPARAM(e.window.data1, e.window.data2));
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED:
            input::DeviceEvent(e.gdevice.which, e.type == SDL_EVENT_GAMEPAD_ADDED);
            break;
        default:
            linuxhost::WindowEvent(e);
            break;
    }
    return true;
}

}  // namespace

std::filesystem::path ExeDir() {
    static const std::filesystem::path dir = [] {
        std::error_code ec;
        std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
        return ec ? std::filesystem::current_path() : p.parent_path();
    }();
    return dir;
}

// mechassault-recomp patch: one package for two releases, as on Windows (app/main.cpp; app.h): the original 2002
// release's program lives in resources/runtime/2002 and the main program hands a 2002 copy over to it
std::filesystem::path ReleaseExe(const std::vector<uint8_t>& xbe) {
    if (!kGame.release_exe || !Paths().portable) return {};
    const wchar_t* name = kGame.release_exe(xbe);
    if (!name) return {};
    std::filesystem::path exe = PackageDir() / std::filesystem::path(name);
    std::error_code ec;
    if (std::filesystem::equivalent(exe, "/proc/self/exe", ec)) return {};
    return exe;
}

bool HandedOver() { return HasArg("--handed-over"); }
bool Relaunched() { return HasArg("--relaunched"); }

int HandOver(const std::filesystem::path& exe, const wchar_t* extra) {
    std::vector<std::string> args{exe.string()};
    for (const std::string& a : g_args) args.push_back(a);
    std::string word;
    for (const wchar_t* c = extra; c; c++) {  // the extra arguments, ASCII words separated by spaces
        if (*c == L' ' || !*c) {
            if (!word.empty()) args.push_back(word);
            word.clear();
            if (!*c) break;
        } else {
            word += char(*c);
        }
    }
    if (!HasArg("--handed-over")) args.push_back("--handed-over");
    LOGR("Handing over to %s", exe.c_str());
    logx::Flush();
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execv(exe.c_str(), argv.data());
    const int err = errno;
    LOGE("Hand over: %s could not start (%s)", exe.c_str(), std::strerror(err));
    logx::Flush();
    std::string text = "Your copy of the game is a release this program does not run itself, and the one that does "
                       "could not start:\n" + exe.string() + "\n(" + std::strerror(err) + ")\n\nExtract the whole "
                       "release again.";
    std::fprintf(stderr, "%s\n", text.c_str());
    if (!Testing() && (std::getenv("DISPLAY") || std::getenv("WAYLAND_DISPLAY")))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, GameName().c_str(), text.c_str(), nullptr);
    return -1;
}

// the imported game's xbe, read before anything else (no log yet): the program for its release, if not this one
std::filesystem::path ImportedReleaseExe() {
    if (!kGame.release_exe || !Paths().portable) return {};
    std::ifstream f(Paths().game / IMAGE_XBE, std::ios::binary);
    if (!f) return {};
    std::vector<uint8_t> xbe((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return ReleaseExe(xbe);
}

int Instance() {
    static const int n = [] {
        for (size_t i = 0; i + 1 < g_args.size(); i++)
            if (g_args[i] == "--instance") return std::max(0, std::min(8, std::atoi(g_args[i + 1].c_str())));
        return 0;
    }();
    return n;
}

void* Window() { return g_window; }

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() {
    SDL_Event e{};
    e.type = g_event_apply;
    SDL_PushEvent(&e);
}

// any thread but the window thread's: returns once the window is up
void OpenGameWindow(bool apply) {
    uint64_t ticket;
    {
        std::lock_guard lock(g_open_lock);
        ticket = ++g_open_asked;
    }
    SDL_Event e{};
    e.type = g_event_open;
    e.user.code = apply ? 1 : 0;
    SDL_PushEvent(&e);
    std::unique_lock lock(g_open_lock);
    g_open_cv.wait_for(lock, std::chrono::seconds(5), [&] { return g_open_done >= ticket; });
}

// no splash, no handover between instances on Linux (yet): the window shows at start
bool OpenSplash() { return false; }
void SplashFirstFrame() {}
void CloseSplash() {}
bool StartHandover() { return false; }
bool HandingOver() { return false; }
void FinishHandover() {}

// the console's blank follows the timer on Linux (no wait for the display's own vertical blank)
bool WaitDisplayVBlank() { return false; }
double DisplayHz() { return linuxhost::RefreshRate(); }
int VBlankEvery() { return 0; }

bool SyncToDisplay() {  // mechassault-recomp patch: as on Windows (app/main.cpp)
    const Settings& s = Get();
    if (!s.vsync) return false;
    uint32_t hz = uint32_t(linuxhost::RefreshRate() + 0.5);
    return !(s.fps_cap > kFpsCapRefresh && hz && s.fps_cap > hz + 1);
}

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = uint32_t(linuxhost::RefreshRate() + 0.5);
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
    while (clock::now() + std::chrono::milliseconds(2) < next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (clock::now() < next) std::this_thread::yield();
}

const std::vector<std::string>& Args() { return g_args; }

// mechassault-recomp patch: the end of --import (and --build-code): the game code built without a window, then the
// program exits, so the first start from Steam's Game Mode goes straight into the game
int BuildCodeNow(const std::string& name) {
#ifdef XBE_GAME_CODE_SO
    GameFiles imported;
    if (!FindGame(imported)) return 1;
    if (linuxhost::NeedsBuild(imported)) {
        std::printf("Building the game code for this PC (a few minutes, once)...\n");
        std::fflush(stdout);
        if (!linuxhost::BuildGameCode(imported)) {
            std::fprintf(stderr, "%s: the game code build failed: %s\n", name.c_str(), linuxhost::Failure().c_str());
            return 1;
        }
    }
#endif
    std::printf("Ready: start %s\n", name.c_str());
    logx::Flush();
    return 0;
}

}  // namespace app

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) app::g_args.push_back(argv[i]);
    struct sigaction sa = {};
    sa.sa_sigaction = app::Crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);

    // Wayland directly on a Wayland desktop (through Xwayland the picture froze every few seconds under KDE on the
    // Deck, GoldenEye's port found); X11 otherwise, and under gamescope (Game Mode) which offers X11
    if (!std::getenv("SDL_VIDEO_DRIVER") && std::getenv("WAYLAND_DISPLAY") && !std::getenv("GAMESCOPE_WAYLAND_DISPLAY"))
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
    // mechassault-recomp patch: the game's own name
    const std::string name = app::GameName();
    std::string app_id = name + "-recomp";
    for (char& c : app_id) c = char(std::tolower(static_cast<unsigned char>(c)));
    SDL_SetHint(SDL_HINT_APP_ID, app_id.c_str());
    SDL_SetHint(SDL_HINT_APP_NAME, name.c_str());

    bool relaunched = app::HasArg("--relaunched");
    // mechassault-recomp patch: --check-updates and --install-update are runs of their own, logged apart, as on
    // Windows (app/update.h; update_linux.cpp)
    bool check_updates = app::HasArg("--check-updates"), install_update = app::HasArg("--install-update");
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    if (app::Testing()) log += "-test";
    if (check_updates || install_update) log += "-update";
    const bool prepare = app::HasArg("--prepare");  // mechassault-recomp patch: RecompLauncher's setup step, its own log
    if (prepare) log += "-prepare";
    // mechassault-recomp patch: a game already imported that another program of the package runs (the original 2002
    // release): that one starts in this one's place, for the game, --import and --prepare alike, as on Windows
    if (!(check_updates || install_update) && !app::HandedOver())
        if (std::filesystem::path other = app::ImportedReleaseExe(); !other.empty()) return app::HandOver(other) < 0 ? 1 : 0;
    // mechassault-recomp patch: a program handed over to in the middle of a setup carries on its log (--carry-log)
    logx::Init((app::Testing() ? app::TestOut() : app::Paths().logs).string(), log, relaunched || app::HasArg("--carry-log"));
    if (prepare) logx::FileOnly();  // mechassault-recomp patch: RecompLauncher reads --prepare's own lines only
    // mechassault-recomp patch: the build first
    LOGR("%s %s, native Linux build", app::kGame.log, *app::kGame.version ? app::kGame.version : "(no version: built outside git)");
    app::update::Cleanup();  // what an update left behind, at every start
    if (check_updates || install_update) {
        app::Load();
        int code = app::update::CommandLine(install_update);
        logx::Flush();
        return code;
    }
    app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched) LOGR("Relaunched: %s", IMAGE_XBE);  // mechassault-recomp patch: as on Windows, where a log reader looks

    // mechassault-recomp patch: --prepare[ --package=<copy>], RecompLauncher's setup step (app/prepare.cpp)
    if (prepare) {
        int code = app::PrepareCommand();
        logx::Flush();
        return code;
    }

    app::GameFiles game;
    bool have_game = false;
    // --import <folder or disc image>: the setup's import without a window (Game Mode, a script)
    if (const gameimport::Profile* profile = app::kGame.profile; profile && app::Paths().portable) {
        const std::vector<std::string>& args = app::Args();
        for (size_t i = 0; i + 1 < args.size(); i++) {
            if (args[i] != "--import") continue;
            gameimport::Check check = gameimport::Inspect(args[i + 1], *profile);
            if (!check.ok) {
                // mechassault-recomp patch: the original 2002 release named in plain words
                std::string note = linuxhost::ReleaseNote(check);
                std::fprintf(stderr, "%s: %s cannot be imported: %s %s\n", name.c_str(), args[i + 1].c_str(),
                             note.empty() ? check.problem.c_str() : note.c_str(), note.empty() ? check.fix.c_str() : "");
                return 1;
            }
            std::printf("Importing %s (%u files, %.1f GB)...\n", args[i + 1].c_str(), check.files,
                        check.bytes / 1073741824.0);
            gameimport::Progress progress;
            std::string error;
            if (!gameimport::Import(args[i + 1], app::Paths().game, *profile, progress, error)) {
                std::fprintf(stderr, "%s: the import failed: %s\n", name.c_str(), error.c_str());
                return 1;
            }
            std::printf("Imported into %s\n", app::Paths().game.c_str());
            // mechassault-recomp patch: a copy another program of the package runs (the original 2002 release)
            // builds its code there (--build-code)
            {
                app::GameFiles imported;
                if (!app::FindGame(imported)) return 1;
                if (std::filesystem::path other = app::ReleaseExe(imported.xbe); !other.empty()) {
                    std::fflush(stdout);
                    app::g_args = {"--build-code", "--carry-log"};
                    return app::HandOver(other) < 0 ? 1 : 0;
                }
            }
            return app::BuildCodeNow(name);
        }
    }
    // mechassault-recomp patch: --build-code, the end of a --import handed over by the main program
    if (app::HasArg("--build-code") && app::kGame.profile && app::Paths().portable) return app::BuildCodeNow(name);
    if (const gameimport::Profile* profile = app::kGame.profile; profile && app::Paths().portable) {
        bool imported = gameimport::Imported(app::Paths().game, *profile);
        if (imported) {
            if (!app::FindGame(game)) return 1;
            have_game = true;
        }
        if (app::Testing() && !imported) {
            LOGR("test: the game is not imported: start the game normally once first");
            app::TestEnd("not set up: start the game normally once first");
            return 2;
        }
        if (!app::Testing() && !imported) {
            if (!linuxhost::RunSetup(*profile, game)) return 0;
            // mechassault-recomp patch: the setup only imports; the copy it made is read here, or the first build
            // translated an empty default.xbe ("default.xbe: not an XBE", issue #5)
            if (!app::FindGame(game)) return 1;
            // mechassault-recomp patch: a copy another program of the package runs (the original 2002 release): that
            // one carries on, building its code with its window, then the game
            if (std::filesystem::path other = app::ReleaseExe(game.xbe); !other.empty()) {
                app::g_args.push_back("--carry-log");
                return app::HandOver(other) < 0 ? 1 : 0;
            }
            have_game = true;
        }
    }
    if (!have_game && !app::FindGame(game)) return 1;
    if (!app::PrepareGameCode(game)) return 1;

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        LOGE("SDL video failed to start: %s", SDL_GetError());
        std::fprintf(stderr, "%s: no display (%s)\n", name.c_str(), SDL_GetError());
        return 1;
    }
    app::g_event_apply = SDL_RegisterEvents(2);
    app::g_event_open = app::g_event_apply + 1;
    LOGR("display: SDL video driver %s", SDL_GetCurrentVideoDriver());

    std::string title = name;
    if (app::Instance()) title += " [" + std::to_string(app::Instance()) + "]";
    if (app::Testing()) title += " [test]";
    app::g_window = SDL_CreateWindow(title.c_str(), 1280, 720,
                                     SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!app::g_window) {
        LOGE("no window: %s", SDL_GetError());
        return 1;
    }
    linuxhost::SetWindowIcon(app::g_window);
    app::LogSystem();  // the displays known now
    app::ApplyNow();
    app::ShowWindowNow();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    app::LoadMenuFont();
    ImGui_ImplSDL3_InitForVulkan(app::g_window);
    // the menu reads every controller itself (overlay.cpp), as on Windows
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);

    input::Init();
    if (app::kGame.window) app::kGame.window(app::g_window);
    std::filesystem::path hdd = app::SavesDir();  // mechassault-recomp patch: the player's save location
    if (app::Instance() > 1) hdd += std::to_string(app::Instance());
    if (app::Testing()) hdd = app::TestOut() / "hdd";
    if (app::Testing()) app::TestStart();
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), hdd.string())) {
        app::TestEnd("the game failed to start");
        if (app::Testing()) return 1;
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, name.c_str(),
                                 "The game failed to start, see the log in the logs folder.", app::g_window);
        return 1;
    }

    for (bool running = true; running;) {
        SDL_Event e;
        if (!SDL_WaitEventTimeout(&e, 250)) {
            logx::Flush();
            continue;
        }
        do {
            running = app::HandleEvent(e);
        } while (running && SDL_PollEvent(&e));
    }
    app::TestEnd("closed before the end");
    logx::Flush();
    kernel::Shutdown(0);
}
