// mechassault-recomp patch: the player's downloadable content (app.h, ContentDir and the Dlc functions): an import on
// its own thread for the setup and the F1 menu, the checking and copying done by core/dlc_import
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "app/app.h"
#include "core/dlc_import.h"
#include "core/log.h"

namespace app {

namespace fs = std::filesystem;

namespace {

uint32_t TitleId() { return kGame.profile ? kGame.profile->title_id : 0; }

// never destroyed: a running import's thread may still use it while the process ends
struct Job {
    std::mutex lock;
    DlcStatus status;
    gameimport::Progress progress;
    bool running = false;
    int generation = 0;  // counts finished imports, so the installed list is read again
};
Job& J() {
    static Job* j = new Job;
    return *j;
}

void Set(DlcStatus::State state, const std::string& line) {
    std::lock_guard<std::mutex> l(J().lock);
    J().status.state = state;
    J().status.line = line;
}

#ifdef _WIN32
// a folder picker on this thread, owned by owner (may be null); empty when the player cancels
fs::path PickFolder(void* owner) {
    fs::path out;
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* d = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
        DWORD opts = 0;
        d->GetOptions(&opts);
        d->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        d->SetTitle(L"Choose the folder with your downloaded content (TDATA\\4D530017, $C or one pack)");
        std::error_code ec;
        fs::path dlc = PackageDir() / "dlc";  // mechassault-recomp patch: PackageDir
        IShellItem* start = nullptr;
        if (fs::is_directory(dlc, ec) &&
            SUCCEEDED(SHCreateItemFromParsingName(dlc.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
            d->SetFolder(start);
            start->Release();
        }
        if (SUCCEEDED(d->Show(static_cast<HWND>(owner)))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(d->GetResult(&item))) {
                PWSTR p = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                    out = p;
                    CoTaskMemFree(p);
                }
                item->Release();
            }
        }
        d->Release();
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return out;
}
#endif

void Run(fs::path source, fs::path content, void* owner) {
    Job& j = J();
    (void)owner;
    // XBE_DLC_SOURCE (tests): the folder the F1 menu's import takes, in place of asking
    if (const char* test = std::getenv("XBE_DLC_SOURCE"); source.empty() && test && *test)
        source = fs::path(std::u8string(test, test + std::char_traits<char>::length(test)));
    if (source.empty()) {
#ifdef _WIN32
        Set(DlcStatus::Choosing, "Choose the folder with your downloaded content");
        source = PickFolder(owner);
        if (source.empty()) {
            LOGR("DLC import: no folder chosen");
            Set(DlcStatus::Idle, "");
            std::lock_guard<std::mutex> l(j.lock);
            j.running = false;
            return;
        }
#else
        // no folder picker here (Steam Deck's Game Mode): the dlc folder beside the executable
        source = PackageDir() / "dlc";  // mechassault-recomp patch: PackageDir
        std::error_code ec;
        if (!fs::is_directory(source, ec) || fs::is_empty(source, ec)) {
            fs::create_directories(source, ec);
            Set(DlcStatus::Failed, "Put your downloaded content in " + gameimport::Utf8(source) + ", then import again.");
            std::lock_guard<std::mutex> l(j.lock);
            j.running = false;
            return;
        }
#endif
    }
    LOGR("DLC import: checking %s for title %08X", gameimport::Utf8(source).c_str(), TitleId());
    Set(DlcStatus::Checking, "Checking " + gameimport::Utf8(source.filename()) + "...");
    dlcimport::Found found = dlcimport::Find(source, TitleId(), &j.progress);
    std::vector<dlcimport::Package> good, bad;
    for (const dlcimport::Package& p : found.packages) {
        LOGR("DLC import: %s '%s', %u files, %llu bytes: %s", p.folder.c_str(), p.name.c_str(), p.files,
             (unsigned long long)p.bytes, p.ok ? "ok" : p.problem.c_str());
        (p.ok ? good : bad).push_back(p);
    }
    LOGR("DLC import: %zu good, %zu damaged, %u of other games, %u title updates, %u second region copies left out%s",
         good.size(), bad.size(), found.other_titles, found.updates, found.copies,
         found.truncated ? ", search stopped at its limit" : "");
    std::string line;
    bool ok = false;
    if (j.progress.cancel) {
        line = "Stopped.";
    } else if (good.empty()) {
        if (!bad.empty())
            line = "Nothing imported: " + bad[0].name + ": " + bad[0].problem + ".";
        else if (found.other_titles)
            line = "That folder only holds downloaded content for other games.";
        else
            line = "No downloaded content found there. Choose your Xbox's E:\\TDATA\\4D530017 or $C folder, or one "
                   "pack's folder (it holds ContentMeta.xbx).";
    } else {
        Set(DlcStatus::Copying, "Copying " + dlcimport::Summary(good) + "...");
        std::string error;
        if (!dlcimport::Import(good, content, TitleId(), j.progress, error)) {
            line = "The import failed: " + error + ".";
            LOGE("DLC import: into %s failed: %s", gameimport::Utf8(content).c_str(), error.c_str());
        } else {
            ok = true;
            line = "Imported " + dlcimport::Summary(good) + ".";
            if (!bad.empty())
                line += " Left out, damaged: " + bad[0].name + (bad.size() > 1 ? " and " + std::to_string(bad.size() - 1) + " more" : "") + ".";
            LOGR("DLC import: into %s", gameimport::Utf8(content).c_str());
        }
    }
    std::lock_guard<std::mutex> l(j.lock);
    j.status.state = ok ? DlcStatus::Done : DlcStatus::Failed;
    j.status.line = line;
    j.running = false;
    j.generation++;
}

}  // namespace

fs::path ContentDir(const fs::path& saves) {
    fs::path hdd = saves;
    if (Instance() > 1) hdd += std::to_string(Instance());  // as main.cpp boots it
    char title[9];
    std::snprintf(title, sizeof(title), "%08x", TitleId());
    return hdd / "E" / "TDATA" / title / "$C";
}

void StartDlcImport(const fs::path& source, const fs::path& saves, void* owner) {
    Job& j = J();
    {
        std::lock_guard<std::mutex> l(j.lock);
        if (j.running || !TitleId()) return;
        j.running = true;
        j.status = {};
        j.status.state = DlcStatus::Checking;
        j.progress.cancel = false;
        j.progress.done = 0;
        j.progress.total = 0;
    }
    std::thread(Run, source, ContentDir(saves), owner).detach();
}

DlcStatus DlcImportStatus() {
    Job& j = J();
    std::lock_guard<std::mutex> l(j.lock);
    DlcStatus s = j.status;
    if (s.state == DlcStatus::Checking || s.state == DlcStatus::Copying) {
        uint64_t total = j.progress.total;
        s.fraction = total ? float(double(j.progress.done) / double(total)) : 0.0f;
    }
    return s;
}

bool DlcImportBusy() {
    std::lock_guard<std::mutex> l(J().lock);
    return J().running;
}

void StopDlcImport() {
    J().progress.cancel = true;
    for (int i = 0; i < 500 && DlcImportBusy(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

std::string DlcInstalledLine(const fs::path& saves, bool reread) {
    static std::mutex lock;
    static std::string line;
    static fs::path read_for;
    static int read_at = -1;
    int gen;
    {
        std::lock_guard<std::mutex> l(J().lock);
        gen = J().generation;
    }
    std::lock_guard<std::mutex> l(lock);
    fs::path dir = ContentDir(saves);
    if (reread || gen != read_at || dir != read_for) {
        std::vector<dlcimport::Package> in = dlcimport::Installed(dir, TitleId());
        line = in.empty() ? std::string() : dlcimport::Summary(in);
        size_t unsigned_ = 0;
        for (const auto& p : in) unsigned_ += !p.ok;
        if (unsigned_) line += " (" + std::to_string(unsigned_) + " to import again)";
        read_at = gen;
        read_for = dir;
    }
    return line;
}

// the folder is renamed out of the game's way first: Windows refuses that while a file in it is open (the game reads
// a pack's map as a match loads), so a pack is never left half deleted; then what was renamed is deleted
void RemoveDlc(const fs::path& saves) {
    Job& j = J();
    {
        std::lock_guard<std::mutex> l(j.lock);
        if (j.running) return;
        j.running = true;
    }
    const fs::path dir = ContentDir(saves);
    const size_t n = dlcimport::Installed(dir, TitleId()).size();
    std::error_code ec;
    bool ok = true;
    std::string line;
    if (fs::exists(dir, ec)) {
        fs::path gone = dir.parent_path() / "removing downloaded content";
        fs::remove_all(gone, ec);  // one an earlier removal could not finish
        fs::rename(dir, gone, ec);
        if (ec) {
            ok = false;
            line = "Not removed: the game is using them. Leave the match, then remove them.";
            LOGW("DLC remove: cannot move %s aside: %s", gameimport::Utf8(dir).c_str(), ec.message().c_str());
        } else {
            fs::remove_all(gone, ec);
            if (ec) LOGW("DLC remove: %s is left: %s", gameimport::Utf8(gone).c_str(), ec.message().c_str());
            LOGR("DLC remove: %zu packs from %s", n, gameimport::Utf8(dir).c_str());
        }
    }
    if (ok)
        line = "Removed " + std::to_string(n) + (n == 1 ? " pack" : " packs") +
               ". Import brings them back. Multiplayer leaves them out from the next time you open it.";
    std::lock_guard<std::mutex> l(j.lock);
    j.status = {};
    j.status.state = ok ? DlcStatus::Done : DlcStatus::Failed;
    j.status.line = line;
    j.running = false;
    j.generation++;
}

}  // namespace app
