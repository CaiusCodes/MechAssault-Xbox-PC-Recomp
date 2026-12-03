// breakdown-recomp patch (native Linux build): the recompiled game code built on the player's PC, as app/game_code.cpp
// does on Windows. xbe_recomp translates the player's xbe to C++, clang compiles it and ld.lld links it into
// resources/runtime/lib<game>-code.so, all from resources/runtime/compiler. The executable is linked against that
// library by name (a stand-in with the same names and no game code ships in lib/), so a start that finds no library of
// its own, or one built from another xbe or for another executable, builds it and starts itself again. Finished
// objects are kept: a closed window or a crash loses only the files in progress.
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <toml++/toml.hpp>

#include "app/app.h"
#include "core/log.h"
#include "image_symbols.h"
#include "kernel/disc.h"
#include "platform/linux/game_code_linux.h"
#include "platform/linux/linux_host.h"

namespace dispatch {
bool Load(const std::filesystem::path& dll);  // cpu/dispatch.cpp
}

namespace linuxhost {

namespace {

namespace fs = std::filesystem;

// as XbeRecompLinux.cmake compiles the game code for a development build, with the library's own needs
constexpr const char* kClangFlags[] = {
    "-target", "x86_64-linux-gnu", "-std=c++20", "-O2", "-march=x86-64-v2", "-fno-strict-aliasing", "-fPIC", "-fno-plt",
    "-DNDEBUG", "-DX86_GAME_CODE", "-nostdinc", "-nostdinc++", "-w"};
constexpr uint64_t kJobMemory = 512ull << 20;  // a compiler's peak on the biggest file is about half of this
constexpr uint64_t kDiskNeeded = 1ull << 30;
// mechassault-recomp patch: lib<name>-code.so, the name the executable was linked against (XbeRecompLinux.cmake)
const std::string& LibraryName() {
    static const std::string n = "lib" + app::GameName() + "-code.so";
    return n;
}
#define kLibrary LibraryName().c_str()

struct Image {
    std::string exe;  // the executable it serves, from GameInfo::images
    std::string xbe;
    fs::path config;
    fs::path entry;  // mechassault-recomp patch: the config to recompile from (main.toml includes game.toml)
};

fs::path CompilerDir() { return app::Paths().runtime / "compiler"; }
fs::path WorkDir(const Image& image) { return CompilerDir() / "work" / image.exe; }
fs::path StampFile(const Image& image) { return WorkDir(image) / "built.txt"; }
fs::path CodeLibrary() { return app::Paths().runtime / kLibrary; }
fs::path CompileLog() { return app::Paths().logs / "compile.log"; }

GameCodeProgress g_progress;
std::string g_failure;

bool Fail(const std::string& what) {
    g_failure = what;
    LOGE("Game code: %s", what.c_str());
    return false;
}

// the config in compiler/config whose [xbe] path is this xbe; entry gets the config that includes it, if any
// (mechassault-recomp patch, as app/game_code.cpp: main.toml includes game.toml and the title's hand-checked symbols
// and hooks; building from game.toml alone made a library that crashed in DirectSound)
fs::path ConfigFor(const std::string& xbe, fs::path* entry = nullptr) {
    std::error_code ec;
    std::vector<std::pair<fs::path, toml::table>> configs;
    for (auto& e : fs::directory_iterator(CompilerDir() / "config", ec)) {
        try {
            configs.push_back({e.path(), toml::parse_file(e.path().string())});
        } catch (const toml::parse_error&) {
        }
    }
    fs::path found;
    for (auto& [path, t] : configs)
        if (fs::path(t["xbe"]["path"].value_or(std::string())).filename() == xbe) found = path;
    fs::path own = found;
    for (int depth = 0; !found.empty() && depth < 4; depth++) {
        fs::path parent;
        for (auto& [path, t] : configs)
            if (auto inc = t["includes"].as_array())
                for (auto& i : *inc)
                    if (i.value_or(std::string()) == found.filename().string()) parent = path;
        if (parent.empty()) break;
        found = parent;
    }
    if (entry) *entry = found;
    return own;
}

std::vector<Image> Images() {
    std::vector<Image> images;
    for (auto& [xbe, exe] : app::kGame.images) {
        Image image{exe, xbe, {}, {}};
        image.config = ConfigFor(xbe, &image.entry);
        images.push_back(image);
    }
    return images;
}

uint32_t PartitionCount(const Image& image) {
    try {
        toml::table t = toml::parse_file(image.config.string());
        return uint32_t(t["xbe"]["partitions"].value_or(int64_t(0)));
    } catch (const toml::parse_error&) {
        return 0;
    }
}

// the library serves the executable it was built for and the xbe it was translated from
std::string StampFor(const std::vector<uint8_t>& xbe) {
    struct stat st{};
    std::string exe = (app::ExeDir() / fs::path("/proc/self/exe").filename()).string();
    if (stat("/proc/self/exe", &st) != 0) return {};
    return std::to_string(st.st_size) + " " + std::to_string(st.st_mtim.tv_sec) + " " + app::Sha1(xbe);
}

bool ReadXbe(const app::GameFiles& game, const std::string& name, std::vector<uint8_t>& out) {
    if (name == IMAGE_XBE) {
        out = game.xbe;
        return true;
    }
    std::ifstream f(game.dir / name, std::ios::binary);
    if (f) {
        out.assign(std::istreambuf_iterator<char>(f), {});
        return true;
    }
    const kernel::Disc* disc = kernel::MountedDisc();
    return disc && disc->Load(name, out);
}

// the stand-in from lib/ is loaded, not a library built here
bool StandIn() { return dlsym(RTLD_DEFAULT, "X86CodeIsStub") != nullptr; }

struct Target {
    Image image;
    std::vector<uint8_t> xbe;
    std::string stamp;
};

std::vector<Target> StaleTargets(const app::GameFiles& game) {
    std::vector<Target> stale;
    bool stand_in = StandIn();
    for (Image& image : Images()) {
        Target t{image};
        if (!ReadXbe(game, image.xbe, t.xbe)) {
            LOGR("Game code: no %s in the game files, %s is not built", image.xbe.c_str(), image.exe.c_str());
            continue;
        }
        t.stamp = StampFor(t.xbe);
        std::ifstream f(StampFile(image));
        std::string line;
        bool current = !stand_in && f && std::getline(f, line) && line == t.stamp;
        if (!current) stale.push_back(std::move(t));
    }
    return stale;
}

// the build's processes: their output into logs/compile.log, ended with this one
class Processes {
public:
    Processes() { log_ = open(CompileLog().c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); }
    ~Processes() {
        Cancel();
        if (log_ >= 0) close(log_);
    }
    pid_t Start(const std::vector<std::string>& argv, const fs::path& dir) {
        std::vector<char*> args;
        for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        pid_t parent = getpid();
        pid_t pid = fork();
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);  // ends with the game
            if (getppid() != parent) _exit(127);
            if (log_ >= 0) {
                dup2(log_, 1);
                dup2(log_, 2);
            }
            if (chdir(dir.c_str()) != 0) _exit(127);
            setpriority(PRIO_PROCESS, 0, 5);  // below the desktop's
            execv(args[0], args.data());
            _exit(127);
        }
        if (pid > 0) running_.push_back(pid);
        return pid;
    }
    // the next process to end and its exit status (-1 failed to wait)
    pid_t WaitAny(int& code) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid > 0) running_.erase(std::remove(running_.begin(), running_.end(), pid), running_.end());
        code = pid > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        return pid;
    }
    bool WaitAll() {
        bool ok = true;
        while (!running_.empty()) {
            int code = 0;
            if (WaitAny(code) <= 0) return false;
            ok &= code == 0;
        }
        return ok;
    }
    bool Cancel() {
        for (pid_t p : running_) kill(p, SIGKILL);
        for (pid_t p : running_) waitpid(p, nullptr, 0);
        running_.clear();
        return false;
    }
    int Log() const { return log_; }

private:
    int log_ = -1;
    std::vector<pid_t> running_;
};

bool Translate(std::vector<Target>& targets, Processes& run) {
    for (Target& t : targets) {
        fs::path work = WorkDir(t.image);
        fs::path xbe = work / t.image.xbe;
        std::ofstream(xbe, std::ios::binary).write(reinterpret_cast<const char*>(t.xbe.data()), std::streamsize(t.xbe.size()));
        std::vector<std::string> argv{(CompilerDir() / "xbe_recomp").string(), t.image.entry.string(), xbe.string(),
                                      work.string(), "--xdk", (CompilerDir() / "xdk").string()};
        if (run.Start(argv, work) <= 0) return Fail("xbe_recomp could not be started.");
    }
    if (!run.WaitAll()) return Fail("Translating the game's code failed.");
    return true;
}

struct Job {
    fs::path source, object;
    uint64_t bytes = 0;
};

fs::file_time_type SharedInputsTime(const Image& image) {
    std::error_code ec;
    fs::file_time_type newest = fs::last_write_time(WorkDir(image) / "x86_recomp_shared.h", ec);
    newest = std::max(newest, fs::last_write_time(CompilerDir() / "clang", ec));
    for (auto& e : fs::recursive_directory_iterator(CompilerDir() / "include", ec))
        newest = std::max(newest, e.last_write_time(ec));
    return newest;
}

void AddJobs(const Image& image, std::vector<Job>& jobs) {
    fs::path work = WorkDir(image);
    std::vector<std::string> names{"x86_func_mapping"};
    for (uint32_t i = 0; i < PartitionCount(image); i++) names.push_back("x86_recomp." + std::to_string(i));
    fs::file_time_type shared = SharedInputsTime(image);
    for (const std::string& name : names) {
        Job job{work / (name + ".cpp"), work / (name + ".o")};
        std::error_code ec;
        job.bytes = fs::file_size(job.source, ec);
        fs::file_time_type built = fs::last_write_time(job.object, ec);
        if (!ec && built > shared && built > fs::last_write_time(job.source, ec)) continue;
        jobs.push_back(std::move(job));
    }
}

size_t Slots() {
    // the memory the system can give without swapping (page cache included), from /proc/meminfo
    uint64_t free = kJobMemory;
    std::ifstream f("/proc/meminfo");
    for (std::string key; f >> key;) {
        uint64_t kb = 0;
        f >> kb;
        if (key == "MemAvailable:") free = kb * 1024;
        f.ignore(64, '\n');
    }
    size_t by_memory = size_t(free / kJobMemory);
    size_t by_cpu = std::max(1u, std::thread::hardware_concurrency());
    return std::clamp<size_t>(std::min(by_memory, by_cpu), 1, 32);
}

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool Compile(std::vector<Job>& jobs, Processes& run) {
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.bytes > b.bytes; });
    size_t slots = Slots();
    LOGR("Game code: compiling %zu files, %zu at a time", jobs.size(), slots);
    for (const Job& j : jobs) g_progress.bytes_total += j.bytes;
    g_progress.files_total = uint32_t(jobs.size());
    g_progress.first_wave = uint32_t(std::min(slots, jobs.size()));
    g_progress.compile_start = NowMs();
    g_progress.stage = GameCodeStage::Compiling;
    fs::path include = CompilerDir() / "include";
    std::map<pid_t, const Job*> running;
    size_t next = 0;
    while (next < jobs.size() || !running.empty()) {
        for (; running.size() < slots && next < jobs.size(); next++) {
            const Job& j = jobs[next];
            std::vector<std::string> argv{(CompilerDir() / "clang").string()};
            for (const char* f : kClangFlags) argv.push_back(f);
            argv.insert(argv.end(), {"-isystem", (include / "freestanding").string(), "-I" + include.string(), "-c",
                                     j.source.filename().string(), "-o", j.object.filename().string() + ".tmp"});
            pid_t pid = run.Start(argv, j.source.parent_path());
            if (pid <= 0) {
                Fail("clang could not be started.");
                return run.Cancel();
            }
            running[pid] = &j;
        }
        int code = 0;
        pid_t done = run.WaitAny(code);
        if (g_progress.cancel) return run.Cancel();
        auto it = running.find(done);
        if (it == running.end()) {
            Fail("Waiting on the compilers failed.");
            return run.Cancel();
        }
        const Job& j = *it->second;
        running.erase(it);
        if (code != 0) {
            Fail("Compiling " + j.source.parent_path().filename().string() + "/" + j.source.filename().string() + " failed.");
            return run.Cancel();
        }
        fs::path temp = j.object;
        temp += ".tmp";
        std::error_code ec;
        fs::rename(temp, j.object, ec);
        if (ec) {
            Fail("Saving the compiled " + j.source.filename().string() + " failed.");
            return run.Cancel();
        }
        g_progress.bytes_done += j.bytes;
        g_progress.files_done++;
    }
    return true;
}

// ld.lld links the objects into the library; the runtime and its overrides are the executable's, found when it loads
bool Link(const Target& t, Processes& run) {
    fs::path work = WorkDir(t.image);
    fs::path temp = CodeLibrary();
    temp += ".tmp";
    std::vector<std::string> argv{(CompilerDir() / "ld.lld").string(), "-shared", "-soname", kLibrary, "-z", "now",
                                  "--hash-style=gnu", "-o", temp.string(), "x86_func_mapping.o"};
    for (uint32_t i = 0; i < PartitionCount(t.image); i++) argv.push_back("x86_recomp." + std::to_string(i) + ".o");
    if (run.Start(argv, work) <= 0) return Fail("ld.lld could not be started.");
    if (!run.WaitAll()) return Fail("Linking the game's code failed.");
    // the new library takes the old one's name at once; a running game keeps the one it loaded
    std::error_code ec;
    fs::rename(temp, CodeLibrary(), ec);
    if (ec) return Fail("Saving the game's code failed.");
    std::ofstream(StampFile(t.image)) << t.stamp << "\n";
    return true;
}

std::string Blocker(const std::vector<Target>& targets) {
    for (const char* tool : {"clang", "ld.lld", "xbe_recomp"}) {
        std::error_code ec;
        if (!fs::exists(CompilerDir() / tool, ec))
            return "The compiler folder is missing files. Extract the whole release again, then start the game.";
    }
    for (const Target& t : targets) {
        if (t.image.config.empty())
            return "The compiler folder is missing files. Extract the whole release again, then start the game.";
        std::error_code ec;
        fs::create_directories(WorkDir(t.image), ec);
        if (ec) return "The game's folder cannot be written to. Move it somewhere you can write to.";
    }
    struct statvfs vfs{};
    if (statvfs(CompilerDir().c_str(), &vfs) == 0 && uint64_t(vfs.f_bavail) * vfs.f_frsize < kDiskNeeded)
        return "Preparing the game needs 1 GB of free space on the drive it is on.";
    return {};
}

}  // namespace

GameCodeProgress& Progress() { return g_progress; }
const std::string& Failure() { return g_failure; }

bool NeedsBuild(const app::GameFiles& game) { return !StaleTargets(game).empty(); }

bool BuildGameCode(const app::GameFiles& game) {
    std::vector<Target> targets = StaleTargets(game);
    if (targets.empty()) return true;
    if (std::string b = Blocker(targets); !b.empty()) return Fail(b);
    LOGR("Game code: building %s (%s)", kLibrary, StandIn() ? "none built yet" : "built for another executable or game");
    g_progress.stage = GameCodeStage::Translating;
    Processes run;
    if (!Translate(targets, run)) return false;
    std::vector<Job> jobs;
    for (const Target& t : targets) AddJobs(t.image, jobs);
    if (!Compile(jobs, run)) return false;
    g_progress.stage = GameCodeStage::Linking;
    for (const Target& t : targets)
        if (!Link(t, run)) return false;
    g_progress.stage = GameCodeStage::Ready;
    LOGR("Game code: %s built", kLibrary);
    return true;
}

// the process again from the start, so the loader takes the library just built
[[noreturn]] void Restart() {
    logx::Flush();
    std::vector<std::string> args{"/proc/self/exe"};
    for (const std::string& a : app::Args()) args.push_back(a);
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execv("/proc/self/exe", argv.data());
    LOGE("Game code: the game could not start itself again (%s)", std::strerror(errno));
    logx::Flush();
    _exit(1);
}

}  // namespace linuxhost

namespace app {

bool PrepareGameCode(const GameFiles& game) {
#ifndef XBE_GAME_CODE_SO
    (void)game;
    return true;  // a development build links the game code in
#else
    if (linuxhost::NeedsBuild(game)) {
        bool built = Testing() ? linuxhost::BuildGameCode(game) : linuxhost::RunBuildWindow(game);
        if (!built) {
            if (Testing()) TestEnd("the game code could not be built");
            else if (!linuxhost::Failure().empty())
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, app::GameName().c_str(), linuxhost::Failure().c_str(), nullptr);
            return false;
        }
        linuxhost::Restart();
    }
    if (!dispatch::Load({})) {
        std::string text = "The game's code did not load. Delete resources/runtime/" + linuxhost::LibraryName() +
                           " and start the game again to build it anew.";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, app::GameName().c_str(), text.c_str(), nullptr);
        return false;
    }
    return true;
#endif
}

}  // namespace app
