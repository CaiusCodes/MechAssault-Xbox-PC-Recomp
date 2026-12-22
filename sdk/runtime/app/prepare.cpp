// mechassault-recomp patch: --prepare, RecompLauncher's setup step (recomplauncher.json "prepare"). The setup's import
// of the player's copy and the game code build, with no window and nothing asked: RecompLauncher runs it on its own
// setup screen, after every new release and again when the player picks another copy, then starts the game itself.
//   --prepare --package=<disc image or game folder>   (one argument: with keeps_copy the launcher leaves out any
//                                                       argument holding the copy once the player has none)
// It prints "progress <0..1> <text>" lines on stdout, UTF-8 (a GUI program too: the launcher pipes its stdout, and
// with nothing attached the writes go nowhere), each also in the log. Once the game is imported and its code current
// it prints "progress 1 Already built" and needs no copy. A copy the game does not take ends with
// "wrong-input game <reason>" (exit 4), so the launcher asks for another; no copy and none imported exits 3; any other
// failure exits 1 after a last line saying why. Writes the default settings file when there is none, since the
// launcher starts the game directly and the setup screen that would write it never shows.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

#include "app/app.h"
#include "core/game_import.h"
#include "core/log.h"
#ifndef _WIN32
#include "platform/linux/linux_host.h"  // Args()
#endif
#if !defined(_WIN32) && defined(XBE_GAME_CODE_SO)
#include "platform/linux/game_code_linux.h"
#endif

namespace app {
namespace {

namespace fs = std::filesystem;

constexpr int kExitFailed = 1, kExitNoCopy = 3, kExitWrongCopy = 4;
// the share of the bar each part takes: the import, then the game code build
constexpr double kImportShare = 0.35;

// one line on stdout, whole, and in the log
void Say(const std::string& line) {
    std::string text = line + "\n";
#ifdef _WIN32
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    if (out && out != INVALID_HANDLE_VALUE) WriteFile(out, text.data(), DWORD(text.size()), &written, nullptr);
#else
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
#endif
    LOGR("prepare: %s", line.c_str());
}

void Progress(double fraction, const std::string& text) {
    char head[32];
    std::snprintf(head, sizeof(head), "progress %.3f ", std::clamp(fraction, 0.0, 1.0));
    Say(head + text);
}

// the first line of a message, for the launcher's short log
std::string FirstLine(std::string text) {
    size_t end = text.find_first_of("\r\n");
    if (end != std::string::npos) text.resize(end);
    return text;
}

#ifdef _WIN32
std::string Utf8(const std::wstring& w) { return gameimport::Utf8(fs::path(w)); }
#endif

// --package=<path>: the player's copy; empty without one
fs::path PackageArg() {
#ifdef _WIN32
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    fs::path found;
    for (int i = 1; argv && i < argc; i++)
        if (std::wcsncmp(argv[i], L"--package=", 10) == 0) found = argv[i] + 10;
    if (argv) LocalFree(argv);
    return found;
#else
    for (const std::string& a : Args())
        if (a.rfind("--package=", 0) == 0) return fs::path(a.substr(10));
    return {};
#endif
}

// one setup at a time: the game code build's own lock (game_code.cpp's PrepareGameCode takes the same mutex), held
// through the import as well
struct OneAtATime {
#ifdef _WIN32
    HANDLE lock = nullptr;
    OneAtATime() {
        lock = CreateMutexW(nullptr, FALSE, (std::wstring(kGame.name) + L"-GameCode").c_str());
        if (lock) WaitForSingleObject(lock, INFINITE);
    }
    ~OneAtATime() { Release(); }
    void Release() {  // mechassault-recomp patch: before handing over (HandOver), whose program takes it
        if (!lock) return;
        ReleaseMutex(lock);
        CloseHandle(lock);
        lock = nullptr;
    }
#else
    int fd = -1;
    OneAtATime() {
        std::error_code ec;
        fs::create_directories(Paths().runtime, ec);
        fd = open((Paths().runtime / "prepare.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd >= 0) flock(fd, LOCK_EX);
    }
    ~OneAtATime() { Release(); }
    void Release() {  // mechassault-recomp patch: before handing over (HandOver)
        if (fd >= 0) close(fd);  // the lock goes with it
        fd = -1;
    }
#endif
};

// the settings file with the defaults, when there is none (the setup screen writes it on a first start)
void DefaultSettings() {
    std::error_code ec;
    fs::path file = Paths().settings / kGame.settings;
    if (fs::exists(file, ec)) return;
    fs::create_directories(Paths().settings, ec);
    Save();
    LOGR("prepare: wrote the default %s", gameimport::Utf8(file).c_str());
}

// resources/runtime/prepared.txt (recomplauncher.json "done"): written once the game is imported and its code built
// for this program, removed before a run changes either, so a run cut short never looks finished
fs::path ReadyFile() { return Paths().runtime / "prepared.txt"; }
void ClearReady() {
    std::error_code ec;
    fs::remove(ReadyFile(), ec);
}
void MarkReady() {
    std::error_code ec;
    fs::create_directories(Paths().runtime, ec);
    std::FILE* f = nullptr;
#ifdef _WIN32
    f = _wfopen(ReadyFile().c_str(), L"wb");
#else
    f = std::fopen(ReadyFile().c_str(), "wb");
#endif
    if (!f) return;
    std::fprintf(f, "# written by --prepare once the game was imported and its code built\nversion = \"%s\"\n",
                 kGame.version ? kGame.version : "");
    std::fclose(f);
}

// the imported game as the code build wants it, without FindGame's questions (it mounts and asks about other
// releases); Imported() has already checked the xbe is one the game takes
bool ReadImported(GameFiles& game) {
    std::error_code ec;
    for (fs::directory_iterator it(Paths().game, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = gameimport::Utf8(it->path().filename());
        std::transform(name.begin(), name.end(), name.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
        if (name != "default.xbe") continue;
        std::FILE* f = nullptr;
#ifdef _WIN32
        f = _wfopen(it->path().c_str(), L"rb");
#else
        f = std::fopen(it->path().c_str(), "rb");
#endif
        if (!f) return false;
        game.dir = Paths().game;
        game.xbe.clear();
        char buf[1 << 16];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) game.xbe.insert(game.xbe.end(), buf, buf + n);
        std::fclose(f);
        return !game.xbe.empty();
    }
    return false;
}

bool CodeCurrent(const GameFiles& game) {
#ifdef _WIN32
    return !GameCodeStale(game);
#elif defined(XBE_GAME_CODE_SO)
    return !linuxhost::NeedsBuild(game);
#else
    (void)game;
    return true;  // a development build: the game code is linked in
#endif
}

// the game code for this PC; false after saying why
bool BuildCode(const GameFiles& game) {
#ifdef _WIN32
    std::wstring failure = BuildGameCodeNoWindow(game, [](const GameCodeStatus& s) {
        std::wstring text = s.stage + (s.time_left.empty() ? L"" : L" (" + s.time_left + L")");
        Progress(kImportShare + (1 - kImportShare) * s.fraction * 0.98, Utf8(text));
    });
    if (failure.empty()) return true;
    Say(FirstLine(Utf8(failure)) + " The full details are in resources\\logs\\compile.log.");
    return false;
#elif defined(XBE_GAME_CODE_SO)
    if (!linuxhost::NeedsBuild(game)) return true;
    std::atomic<bool> done{false};
    bool ok = false;
    std::thread worker([&] {
        ok = linuxhost::BuildGameCode(game);
        done = true;
    });
    while (!done) {
        const linuxhost::GameCodeProgress& p = linuxhost::Progress();
        const double f = linuxhost::Fraction();  // mechassault-recomp patch: moves all the way (j, 2026-12-20)
        std::string text = "Translating the game's code";
        switch (p.stage.load()) {
            case linuxhost::GameCodeStage::Translating: break;
            case linuxhost::GameCodeStage::Compiling:
                text = "Compiling the game's code, file " +
                       std::to_string(std::min(p.files_done.load() + 1, p.files_total.load())) + " of " +
                       std::to_string(p.files_total.load());
                break;
            default:
                text = "Linking the game's code";
                break;
        }
        Progress(kImportShare + (1 - kImportShare) * f * 0.98, text);
        for (int i = 0; i < 10 && !done; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    worker.join();
    if (ok) return true;
    Say(FirstLine(linuxhost::Failure()) + " The full details are in resources/logs.");
    return false;
#else
    (void)game;
    return true;
#endif
}

}  // namespace

int PrepareCommand() {
    const gameimport::Profile* profile = kGame.profile;
    if (!profile || !Paths().portable) {
        Say("This is not a release folder (no resources folder beside the program): nothing to prepare.");
        return kExitFailed;
    }
    OneAtATime one;
    DefaultSettings();
    const fs::path package = PackageArg();
    LOGR("prepare: copy %s", package.empty() ? "(none given)" : gameimport::Utf8(package).c_str());

    // already imported: no copy needed, only the game code if this release's program is new
    if (gameimport::Imported(Paths().game, *profile)) {
        GameFiles game;
        if (!ReadImported(game)) {
            Say("The imported game could not be read. Pick your copy of " + profile->name + " again.");
            return kExitFailed;
        }
        if (CodeCurrent(game)) {
            MarkReady();  // set up before by the game's own setup screen, or by an earlier run
            Progress(1, "Already built");
            return 0;
        }
        ClearReady();
        Progress(kImportShare, "Building the game's code for this release");
        if (!BuildCode(game)) return kExitFailed;
        MarkReady();
        Progress(1, "Ready");
        return 0;
    }

    if (package.empty()) {
        Say("No copy of " + profile->name + " was given. Pick your disc image (.iso) or the folder with default.xbe.");
        return kExitNoCopy;
    }
    Progress(0, "Checking your copy");
    gameimport::Check check = gameimport::Inspect(package, *profile);
    if (!check.ok) {
        std::string reason = check.problem + (check.fix.empty() ? "" : " " + check.fix);
#ifdef XBE_GAME_CODE_SO
        // mechassault-recomp patch: the original 2002 release, which the Linux version does not run, in plain words
        if (std::string note = linuxhost::ReleaseNote(check); !note.empty()) reason = note;
#endif
        Say("wrong-input game " + FirstLine(reason));
        return kExitWrongCopy;
    }
    LOGR("prepare: %s, %s, xbe %s, %u files", gameimport::KindName(check.kind), check.title_name.c_str(),
         check.xbe_sha1.c_str(), check.files);

    ClearReady();
    gameimport::Progress progress;
    std::string error;
    std::atomic<bool> done{false};
    bool imported = false;
    std::thread worker([&] {
        imported = gameimport::Import(package, Paths().game, *profile, progress, error);
        done = true;
    });
    while (!done) {
        uint64_t total = progress.total, part = progress.done;
        double f = total ? double(part) / double(total) : 0.0;
        char text[96];
        std::snprintf(text, sizeof(text), "Copying the game files, %u of %u", progress.files_done.load(),
                      progress.files_total.load());
        Progress(kImportShare * f, text);
        for (int i = 0; i < 10 && !done; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    worker.join();
    if (!imported) {
        Say("The import failed: " + FirstLine(error));
        return kExitFailed;
    }
    Progress(kImportShare, "Game files copied and checked");

    GameFiles game;
    if (!ReadImported(game)) {
        Say("The imported game could not be read. Pick your copy of " + profile->name + " again.");
        return kExitFailed;
    }
    // mechassault-recomp patch: a release another program of the package runs (the original 2002 one, app.h): its own
    // --prepare builds the code, its lines on this stdout (on Linux it replaces this process)
    if (std::filesystem::path other = ReleaseExe(game.xbe); !other.empty()) {
        LOGR("prepare: handing over to %s", gameimport::Utf8(other).c_str());
        one.Release();
        const int code = HandOver(other, L" --carry-log");
        return code < 0 ? kExitFailed : code;
    }
    if (!BuildCode(game)) return kExitFailed;
    MarkReady();
    Progress(1, "Ready");
    return 0;
}

}  // namespace app
