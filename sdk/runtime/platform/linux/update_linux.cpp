// mechassault-recomp patch (native Linux build): updates from the game's GitHub releases, as app/update.cpp does on
// Windows. The latest release's asset <name>-linux.tar.gz (tools/make_linux_release.sh) is downloaded with curl into
// resources/runtime/update, unpacked with tar, and its program, libraries, readme, licences, compiler, pipeline recipes
// and icon copied over this portable install; resources/game, saves, settings and logs are never touched. The game
// code library is removed (the next start builds it for the new program, with the setup's progress window) and the new
// program starts in this one's place. curl and tar come with SteamOS and practically every Linux desktop; without them
// the menu offers the release page instead (CanInstall).
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "app/app.h"
#include "app/update.h"
#include "core/log.h"
#include "platform/linux/linux_host.h"

namespace fs = std::filesystem;

namespace app::update {
namespace {

std::mutex g_lock;
Status g_status;
std::string g_url;   // the newer release's <name>-linux.tar.gz
std::string g_page;  // its page (html_url)
uint64_t g_size = 0; // the asset's size from the API, for the progress bar
std::atomic<bool> g_busy{false};

std::string Name() { return GameName(); }
std::string Asset() { return Name() + "-linux.tar.gz"; }

void Set(State s, const std::string& error = {}) {
    std::lock_guard<std::mutex> l(g_lock);
    g_status.state = s;
    g_status.error = error;
}
void Progress(float p) {
    std::lock_guard<std::mutex> l(g_lock);
    g_status.progress = p;
}

// the releases API, or <LOG>_UPDATE_URL (tests: a local server's JSON)
std::string ApiUrl() {
    std::string var = kGame.log;
    for (char& c : var) c = char(std::toupper(static_cast<unsigned char>(c)));
    var += "_UPDATE_URL";
    if (const char* e = std::getenv(var.c_str()); e && *e) return e;
    if (!kGame.update_repo || !*kGame.update_repo) return {};
    return std::string("https://api.github.com/repos/") + kGame.update_repo + "/releases/latest";
}

// a program run without a shell, its output (stdout) collected; the exit code, or -1 when it could not start
int Run(const std::vector<std::string>& args, std::string* out = nullptr) {
    int fd[2];
    if (pipe(fd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fd[0]);
        close(fd[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(fd[1], 1);
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 2);
        close(fd[0]);
        close(fd[1]);
        std::vector<char*> argv;
        for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(fd[1]);
    char buf[65536];
    ssize_t n;
    while ((n = read(fd[0], buf, sizeof(buf))) > 0)
        if (out) out->append(buf, size_t(n));
    close(fd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool Have(const char* program) { return Run({"sh", "-c", std::string("command -v ") + program}) == 0; }

std::vector<std::string> Curl(const std::string& url) {
    // the User-Agent names the program only: nothing about the player or the PC
    return {"curl", "-sSL", "-f", "--max-time", "600", "--connect-timeout", "15", "-A", Name() + "-PC-updater",
            "-H", "Accept: application/vnd.github+json", url};
}

// the numbers of a version: "v0.5.1" and "v0.4+21 (abc1234)" give 0.5.1 and 0.4
std::vector<int> Numbers(const std::string& v) {
    std::vector<int> out;
    size_t i = v.find_first_of("0123456789");
    while (i != std::string::npos && i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) {
        out.push_back(std::atoi(v.c_str() + i));
        while (i < v.size() && std::isdigit(static_cast<unsigned char>(v[i]))) i++;
        if (i >= v.size() || v[i] != '.') break;
        i++;
    }
    while (!out.empty() && out.back() == 0) out.pop_back();
    return out;
}

// a JSON string value after "key": the first one at or after `from`
std::string JsonString(const std::string& json, const std::string& key, size_t from = 0, size_t* at = nullptr) {
    size_t k = json.find("\"" + key + "\"", from);
    if (k == std::string::npos) return {};
    size_t q = json.find('"', json.find(':', k) + 1);
    if (q == std::string::npos) return {};
    std::string out;
    for (size_t i = q + 1; i < json.size() && json[i] != '"'; i++) {
        if (json[i] == '\\' && i + 1 < json.size()) i++;
        out += json[i];
    }
    if (at) *at = q;
    return out;
}

State DoCheck(std::string& latest, std::string& error) {
    std::string url = ApiUrl();
    if (url.empty()) {
        error = "no release source";
        return State::Failed;
    }
    if (!Have("curl")) {
        error = "curl is not installed";
        return State::Failed;
    }
    std::string body;
    int code = Run(Curl(url), &body);
    if (code == 22 && body.empty()) return State::NoReleases;  // curl -f: an HTTP error (GitHub answers 404 without releases)
    if (code != 0) {
        error = "the release list could not be read (curl " + std::to_string(code) + ")";
        LOGW("update: %s: %s", url.c_str(), error.c_str());
        return State::Failed;
    }
    latest = JsonString(body, "tag_name");
    std::string tar, want = "/" + Asset();
    uint64_t size = 0;
    for (size_t at = 0;;) {
        size_t before = at;
        std::string u = JsonString(body, "browser_download_url", at, &at);
        if (u.empty()) break;
        if (u.size() >= want.size() && u.compare(u.size() - want.size(), want.size(), want) == 0) {
            tar = u;
            // the asset's "size" comes before its download address in GitHub's answer
            size_t s = body.rfind("\"size\"", at);
            if (s != std::string::npos && s >= before) size = std::strtoull(body.c_str() + body.find(':', s) + 1, nullptr, 10);
        }
        at++;
    }
    if (latest.empty()) {
        error = "no tag_name in the answer";
        return State::Failed;
    }
    LOGR("update: latest release %s (this build %s)%s", latest.c_str(), Version().c_str(),
         (tar.empty() ? ", without " + Asset() : std::string()).c_str());
    if (Numbers(latest) <= Numbers(Version())) return State::UpToDate;
    if (tar.empty()) {
        error = "release " + latest + " has no " + Asset();
        return State::Failed;
    }
    std::lock_guard<std::mutex> l(g_lock);
    g_url = tar;
    g_size = size;
    std::string page = JsonString(body, "html_url");
    g_page = page.rfind("https://github.com/", 0) == 0 && page.find("/releases/") != std::string::npos ? page : "";
    return State::Available;
}

fs::path UpdateDir() { return Paths().runtime / "update"; }

// downloads, unpacks and copies the release over this install; true when the new program is in place
bool DoInstall(std::string& error) {
    std::string url;
    uint64_t size;
    {
        std::lock_guard<std::mutex> l(g_lock);
        url = g_url;
        size = g_size;
    }
    if (!Have("tar")) {
        error = "tar is not installed";
        return false;
    }
    std::error_code ec;
    fs::path dir = UpdateDir(), file = dir / Asset(), out = dir / "unpacked";
    fs::remove_all(dir, ec);
    fs::create_directories(out, ec);
    // curl into the file; this thread follows its size for the progress bar
    std::atomic<bool> done{false};
    std::thread watch([&] {
        while (!done) {
            std::error_code e;
            uint64_t got = fs::exists(file, e) ? fs::file_size(file, e) : 0;
            if (size) Progress(0.8f * std::min(1.0f, float(got) / float(size)));
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    });
    std::vector<std::string> args = Curl(url);
    args.insert(args.end() - 1, {"-o", file.string()});
    int code = Run(args);
    done = true;
    watch.join();
    if (code != 0 || !fs::exists(file, ec)) {
        error = "download failed (curl " + std::to_string(code) + ")";
        return false;
    }
    LOGR("update: downloaded %llu bytes from %s", (unsigned long long)fs::file_size(file, ec), url.c_str());
    Progress(0.85f);
    code = Run({"tar", "-xzf", file.string(), "-C", out.string()});
    if (code != 0) {
        error = "unpacking failed (tar " + std::to_string(code) + ")";
        return false;
    }
    fs::path from = out / Name(), new_exe = from / Name();
    if (!fs::exists(new_exe, ec)) {
        error = "the package has no " + Name() + "/" + Name();
        return false;
    }
    Progress(0.9f);
    // mechassault-recomp patch: the package's main program, also when the 2002 release's program runs (PackageDir)
    fs::path root = PackageDir(), exe = root / Name();
    // the program: copied beside it, then renamed over it (the running one keeps its own copy until it ends)
    fs::path next = root / (Name() + ".new");
    fs::copy_file(new_exe, next, fs::copy_options::overwrite_existing, ec);
    if (!ec) fs::permissions(next, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                       fs::perms::others_read | fs::perms::others_exec, ec);
    if (!ec) fs::rename(next, exe, ec);
    if (ec) {
        fs::remove(next, ec);
        error = "the new program could not be put in place";
        return false;
    }
    // libraries, readme, licences, compiler, recipes, icon; never resources/game, saves, settings or logs. Each
    // library is renamed into place too (the running program has the old ones mapped)
    auto copy = [&](const fs::path& rel) {
        std::error_code e;
        if (!fs::exists(from / rel, e)) return;
        if (fs::is_directory(from / rel, e)) {
            for (const auto& entry : fs::recursive_directory_iterator(from / rel, e)) {
                fs::path to = root / rel / fs::relative(entry.path(), from / rel, e);
                if (entry.is_directory(e)) {
                    fs::create_directories(to, e);
                    continue;
                }
                fs::create_directories(to.parent_path(), e);
                fs::path tmp = to;
                tmp += ".new";
                fs::copy_file(entry.path(), tmp, fs::copy_options::overwrite_existing, e);
                fs::permissions(tmp, fs::status(entry.path(), e).permissions(), e);
                fs::rename(tmp, to, e);
                if (e) LOGW("update: %s not copied (%s)", (rel / fs::relative(entry.path(), from / rel)).string().c_str(),
                            e.message().c_str());
            }
        } else {
            fs::path tmp = root / rel;
            tmp += ".new";
            fs::copy_file(from / rel, tmp, fs::copy_options::overwrite_existing, e);
            fs::rename(tmp, root / rel, e);
        }
        if (e) LOGW("update: %s not copied (%s)", rel.string().c_str(), e.message().c_str());
    };
    copy("lib");
    copy("README.txt");
    copy("licenses");
    copy(fs::path("resources") / "runtime" / "compiler");
    copy(fs::path("resources") / "runtime" / "pipelines.txt");
    copy("recomplauncher.json");  // mechassault-recomp patch: RecompLauncher's description of the release, kept current
    std::string icon = Name();
    for (char& c : icon) c = char(std::tolower(static_cast<unsigned char>(c)));
    copy(fs::path("resources") / (icon + ".png"));
    // mechassault-recomp patch: the other releases' programs (GameInfo::other_exes), each with its folder (its
    // stand-in library in stub/), and their game code built again too
    for (const std::wstring& rel : kGame.other_exes) {
        const fs::path dir = fs::path(rel).parent_path();
        copy(dir);
        fs::remove(root / dir / ("lib" + Name() + "-code.so"), ec);
    }
    // the game code is built again for the new program at its first start (and the old objects with it)
    fs::remove(Paths().runtime / ("lib" + Name() + "-code.so"), ec);
    fs::remove_all(Paths().runtime / "compiler" / "work", ec);
    Progress(1);
    LOGR("update: installed %s over %s", url.c_str(), root.string().c_str());
    return true;
}

// the new program in this one's place (same process id: nothing to wait for)
[[noreturn]] void Restart() {
    Save();
    logx::Flush();
    std::string exe = (PackageDir() / Name()).string();  // mechassault-recomp patch: PackageDir
    std::vector<std::string> args{exe, "--updated"};
    for (const std::string& a : Args())
        if (a != "--updated" && a != "--handed-over" && a != "--carry-log") args.push_back(a);  // mechassault-recomp patch: the main program checks the release again
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execv(exe.c_str(), argv.data());
    LOGE("update: the new program did not start (%s)", std::strerror(errno));
    logx::Flush();
    _exit(1);
}

}  // namespace

const std::string& Version() {
    static const std::string v = kGame.version ? kGame.version : "";
    return v;
}

bool DevelopmentLayout() { return !Paths().portable; }

bool CanInstall() {
    static const bool tools = Have("curl") && Have("tar");
    return !DevelopmentLayout() && tools;
}

void OpenPage() {
    std::string page;
    {
        std::lock_guard<std::mutex> l(g_lock);
        page = g_page;
    }
    if (page.empty() && kGame.update_repo && *kGame.update_repo)
        page = std::string("https://github.com/") + kGame.update_repo + "/releases/latest";
    if (page.empty()) return;
    LOGR("update: opening %s", page.c_str());
    if (!SDL_OpenURL(page.c_str())) LOGR("update: no browser opened (%s)", SDL_GetError());
}

Status Current() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_status;
}

void Check() {
    if (ByLauncher()) {  // mechassault-recomp patch: RecompLauncher installs the releases
        LOGR("update: %s, no check", kByLauncherText);
        return;
    }
    if (g_busy.exchange(true)) return;
    Set(State::Checking);
    std::thread([] {
        std::string latest, error;
        State s = DoCheck(latest, error);
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_status.state = s;
            g_status.latest = latest;
            g_status.error = error;
        }
        g_busy = false;
    }).detach();
}

void Install() {
    if (ByLauncher()) return;  // mechassault-recomp patch: RecompLauncher installs the releases
    if (!CanInstall() || Current().state != State::Available || g_busy.exchange(true)) return;
    Set(State::Installing);
    Progress(0);
    std::thread([] {
        std::string error;
        if (!DoInstall(error)) {
            LOGW("update: %s", error.c_str());
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_status.state = State::Available;
                g_status.error = error;
            }
            g_busy = false;
            return;
        }
        Set(State::Installed);
        Restart();
    }).detach();
}

void Cleanup() {
    std::error_code ec;
    if (std::find(Args().begin(), Args().end(), std::string("--updated")) != Args().end())
        LOGR("update: started after an update");
    if (Paths().portable && fs::exists(UpdateDir(), ec)) {
        fs::remove_all(UpdateDir(), ec);
        LOGR("update: download folder removed");
    }
}

int CommandLine(bool install) {
    if (ByLauncher()) {  // mechassault-recomp patch: RecompLauncher installs the releases
        std::printf("%s: --check-updates and --install-update do nothing here.\n", kByLauncherText);
        std::fflush(stdout);
        LOGR("update: %s, refused", kByLauncherText);
        return 1;
    }
    std::string latest, error;
    State s = DoCheck(latest, error);
    const char* what = s == State::UpToDate ? "up to date" : s == State::NoReleases ? "no releases yet"
                       : s == State::Available ? "newer release available" : "could not check";
    LOGR("update: %s%s%s", what, latest.empty() ? "" : (" (" + latest + ")").c_str(),
         error.empty() ? "" : (": " + error).c_str());
    std::printf("%s%s\n", what, latest.empty() ? "" : (" (" + latest + ")").c_str());
    if (s == State::Failed) return 1;
    if (s != State::Available) return 0;
    if (!install) return 10;
    if (DevelopmentLayout()) {
        LOGR("update: a development build folder updates through git");
        return 1;
    }
    if (!DoInstall(error)) {
        LOGR("update: install failed: %s", error.c_str());
        std::printf("install failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("installed %s\n", latest.c_str());
    return 20;
}

}  // namespace app::update
