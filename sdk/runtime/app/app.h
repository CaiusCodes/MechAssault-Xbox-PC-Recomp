#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace input {
struct Pad;
}
namespace gameimport {
struct Profile;
}

// the host side: window, settings
namespace app {

enum class DisplayMode : uint32_t { Fullscreen, Borderless, Windowed };
inline constexpr uint32_t kFpsCapRefresh = 1;  // fps_cap: the monitor's refresh rate
// breakdown-recomp patch: aspect_ratio values
inline constexpr uint32_t kAspect43 = 0, kAspectWide = 1, kAspect169 = 2, kAspectFill = 3;
// mechassault-recomp patch: true widescreen in a fixed shape whatever the display's (bars on the other one)
inline constexpr uint32_t kAspectWide169 = 4, kAspectWide219 = 5;

struct Settings {
    DisplayMode display_mode = DisplayMode::Borderless;
    uint32_t width = 0, height = 0;  // 0 is the desktop mode
    uint32_t render_percent = 100;   // of the output height
    uint32_t fps_cap = 60;           // 0 unlimited, kFpsCapRefresh the monitor's refresh rate
    bool vsync = true;
    uint32_t aniso = 16;             // 0 as the game asks (mechassault-recomp patch: 16x by default, 2026-12-20)
    bool custom_textures = true;     // images in textures\replacement\ beside the exe replace the game's
    bool dump_textures = false;      // each texture once into textures\dumps\ beside the exe
    uint32_t texture_dump_format = 0;  // 0 PNG, 1 DDS
    std::string join_ip;                  // co-op: a host past the LAN the system link search also asks
    // breakdown-recomp patch: PC settings shared by every title
    uint32_t render_scale = 0;       // 0: render_percent of the output height; N: N times the title's own height
    uint32_t perf_overlay = 0;       // 0 off, 1 FPS counter, 2 FPS counter and frame timing diagnostics
    bool diagnostics_log = false;    // a frame timing summary in the log every 10 seconds
    uint32_t vblank_sync = 0;        // 0: the console's blank follows the display's where it can (vblank.cpp); 1: timer
    uint32_t anti_aliasing = 1;      // on the finished frame: 0 off, 1 FXAA, 2 SMAA (mechassault-recomp patch); render
                                     // scale above the display supersamples
    uint32_t refresh_hz = 0;         // Fullscreen mode's refresh rate, 0 the desktop's (60 or 120 Hz shows 60 fps evenly)
    // mechassault-recomp patch: 0 bilinear, 1 FSR 1 (EASU + RCAS) when the picture is shown larger than rendered;
    // sharpness 0 (off) .. 20 (strongest), in tenths of FSR's stops
    uint32_t upscaler = 1;
    uint32_t brightness = 100;  // mechassault-recomp patch: a gamma curve over the picture, percent (50..200)
    uint32_t fsr_sharpness = 18;
    uint32_t aspect_ratio = kAspectWide;  // the picture: kAspect43, kAspectWide (a wider view in the display's shape,
                                          // WideView), kAspect169 or kAspectFill (the 4:3 picture stretched; they
                                          // also tell the title it is on a widescreen TV)
    std::string monitor;  // mechassault-recomp patch: the display the game is shown on (its device name), empty: main
    bool hud_edges = true;  // mechassault-recomp patch: widescreen HUD pieces at the screen's sides (d3d12 HudShift)
    std::string lan_adapter;  // mechassault-recomp patch: System Link's adapter (its IPv4 address), empty: automatic
    uint32_t language = 1;    // mechassault-recomp patch: the console language the title is told (XC_LANGUAGE, 1 English)
    uint32_t sharpen = 0;       // mechassault-recomp patch: RCAS on the finished picture when not upscaling, 0 off .. 20
    uint32_t texture_detail = 0;  // mechassault-recomp patch: mip LOD bias toward sharper levels, tenths (0 .. 15)
    // mechassault-recomp patch: Online Play, System Link games over the internet (xdk/online.h), in the Multiplayer
    // menu; lobby_url replaces the built-in signalling server (online/signal: wss://..., or ws:// on this PC)
    bool online_games = true;
    std::string lobby_url;
    // mechassault-recomp patch (j, 2026-12-09): System Link datagrams from the internet reach the game (xdk/xnet.cpp
    // Allowed): off, only this PC's own networks, the join address and listed games do. Last, so a game DLL built
    // before it reads the fields above where they were
    bool internet_peers = false;
    // mechassault-recomp patch: the player read Direct Connection's warning and connects to Online Play's players
    // directly, their IP address shown to them (xdk/online.h; F1 > Game > Internet play). Last, as internet_peers
    bool online_direct = false;
    // mechassault-recomp patch: the imported downloadable content in use (app/dlc.cpp). Off, the game finds no packs
    // the next time it looks (kernel/files.cpp), so a host's games need none and anyone can join them. Last, as internet_peers
    bool use_dlc = true;
    // mechassault-recomp patch (from Breakdown, j 2026-12-17): F1 > Textures. The texture pack in use, a folder in
    // textures\replacement\ (empty: all of it), and the game's own textures AI upscaled: 0 off, 2 or 4 times. Last,
    // as internet_peers
    std::string texture_pack;
    uint32_t ai_textures = 0;
};
// mechassault-recomp patch: the displays to choose from (Settings::monitor), and the chosen one (an HMONITOR: the
// setting's display if it is connected, else the window's)
struct Monitor {
    std::string device;  // \\.\DISPLAYn
    uint32_t number, width, height;
    bool primary;
};
std::vector<Monitor> Monitors();
// mechassault-recomp patch: the PC's IPv4 network adapters that are up (app/network.cpp), for System Link
struct NetAdapter {
    std::string name, ip;
    uint32_t address, broadcast;  // network order; broadcast: the adapter's subnet broadcast address
    uint32_t mask = 0;            // mechassault-recomp patch: the subnet mask, network order
};
std::vector<NetAdapter> NetworkAdapters();
void* ChosenMonitor();
inline constexpr uint32_t kMaxRenderScale = 4;
// breakdown-recomp patch: the PC settings menu (overlay.cpp) is open: the title gets no pad input
bool MenuOpen();
// breakdown-recomp patch: the console's vertical blank on the display's own (vblank.cpp); false: use the timer
bool WaitDisplayVBlank();
double DisplayHz();   // measured, 0 before
int VBlankEvery();    // display blanks per console blank, 0 on the timer

Settings& Get();
void Load();
void Save();
void LogSettings();  // every setting, as the settings file has them
void LogSystem();    // the machine and the settings, at a run's start
// mechassault-recomp patch: --save-report (report.cpp): logs, crash dumps, settings and info.txt zipped onto the
// Desktop (MECHASSAULT_REPORT_DIR for tests); 0 when written
int ReportCommand();
// mechassault-recomp patch (from Breakdown): running under Wine (Proton on Linux and the Steam Deck)
bool OnWine();
void ApplyDisplay();  // any thread
// mechassault-recomp patch (j, 2026-12-24): Alt+Enter, a window to fullscreen and back (settings.cpp); window thread
void ToggleFullscreen();
struct Mode {
    uint32_t width, height;
};
Mode Desktop();
Mode Output();
float RenderScale(uint32_t guest_height);
// mechassault-recomp patch: the renderer found an integrated GPU (little dedicated memory): render scale Auto stays at
// or below 2x there (measured: an AMD Radeon iGPU held 60 fps at 2x with room to spare, 3x had stalls uncapped)
void SetLowEndGpu(bool low);
bool LowEndGpu();
// breakdown-recomp patch: the console reports a widescreen TV (aspect_ratio 16:9, or the display's shape when it is
// 3:2 or wider), else a 4:3 one
bool Widescreen();
// breakdown-recomp patch: the shape the frame is shown in, width over height; 0 fills the window
float PictureAspect();
// breakdown-recomp patch: true widescreen for a title that only draws 4:3 (aspect_ratio kAspectWide): how many times
// wider than 4:3 the display is, 1 when off. The title's camera is widened by that much (its hooks), the frame is
// shown in the display's shape and flat draws (HUD, menus) are squeezed back to 4:3 (gpu/widescreen.h).
float WideView();

std::filesystem::path ExeDir();
// mechassault-recomp patch: one package for two releases of the game, each run by its own program, built from its own
// config (the recompiled code's addresses are compiled into the program). The package's folder: ExeDir() for its main
// program; for another release's program, kept in resources\runtime\<release>, the folder three up, whose resources
// both share (Paths). GameInfo::release_exe names the program for a release.
std::filesystem::path PackageDir();
// the program of this package that runs the release xbe is, when that is not this one; empty for this one and outside
// a package
std::filesystem::path ReleaseExe(const std::vector<uint8_t>& xbe);
// runs that program in this one's place: this command line with extra (and --handed-over) added, this console's
// handles; waits for it and gives its exit code, or -1 when it could not start (said in a message box). On Linux the
// program replaces this process (exec, same process id), so it returns only when that failed (-1)
int HandOver(const std::filesystem::path& exe, const wchar_t* extra = L"");
bool HandedOver();  // started by HandOver
// mechassault-recomp patch: this program is the game restarting itself (kernel::Relaunch: --relaunched), Windows and Linux
bool Relaunched();
// breakdown-recomp patch: where things go. A release with a resources folder beside the exe keeps everything under
// it (portable layout); otherwise the development layout: settings, logs, hdd and the game DLL beside the exe and the
// game in an assets folder found upwards.
struct Folders {
    bool portable = false;
    std::filesystem::path game;      // resources\game (portable); empty: search for assets
    std::filesystem::path settings;  // folder of the settings file
    std::filesystem::path saves;     // the console hard disk (T:, U:, Z:)
    std::filesystem::path logs;
    std::filesystem::path runtime;   // the game DLL and the compiler folder
    std::filesystem::path textures;  // replacements and dumps
};
const Folders& Paths();
// mechassault-recomp patch: where the console hard disk (saved games, profiles, the game's cache) is kept: the folder
// the player chose in the setup (SetSavesDir), else Paths().saves. Read at each call, so a choice made in the setup
// counts for the game started right after it.
std::filesystem::path SavesDir();
// the player's choice; an empty path or the default goes back to Paths().saves
void SetSavesDir(const std::filesystem::path& dir);
// mechassault-recomp patch: the player's own downloadable content (app/dlc.cpp, core/dlc_import.h). ContentDir is
// T:\$C (E:\TDATA\<title ID>\$C) of the hard disk kept in saves, an instance's beside it with its number
std::filesystem::path ContentDir(const std::filesystem::path& saves);
struct DlcStatus {
    enum State { Idle, Choosing, Checking, Copying, Done, Failed } state = Idle;
    float fraction = 0;  // of Checking or Copying
    std::string line;    // UTF-8, for the player: what it is doing, what it did or what went wrong
};
// checks what source holds and copies the good packs into ContentDir(saves), on its own thread; an empty source asks
// for a folder first (Windows: a folder picker owned by the window owner, which may be null; elsewhere the dlc folder
// beside the executable). Nothing happens while one is running
void StartDlcImport(const std::filesystem::path& source, const std::filesystem::path& saves, void* owner);
DlcStatus DlcImportStatus();
bool DlcImportBusy();
void StopDlcImport();  // cancels a running one and waits a little for it
// what ContentDir(saves) holds, for the player ("2 packs: ..."), empty for none; read again after an import or when
// reread
std::string DlcInstalledLine(const std::filesystem::path& saves, bool reread = false);
// takes every imported pack out of ContentDir(saves), or none of them while the game has one of their files open;
// the outcome shows in DlcImportStatus. The source they came from is not touched, so Import brings them back
void RemoveDlc(const std::filesystem::path& saves);
struct GameFiles;
// first-run setup (setup.cpp), an installer window: imports the game into Paths().game, finds it (FindGame) into game
// unless have_game, builds the game code, applies the extras the player ticked; false when the player quit
bool RunSetup(const gameimport::Profile& profile, GameFiles& game, bool have_game);
// the game in assets (game_files.cpp): its folder and this executable's xbe, from the extracted files or a disc
// image (.iso), which it mounts as D:; false after telling the player what is missing
struct GameFiles {
    std::filesystem::path dir;
    std::vector<uint8_t> xbe;
};
bool FindGame(GameFiles& game);
std::string Sha1(const std::vector<uint8_t>& data);  // lower case hex
// the recompiled code, <exe>.dll, built from the game in assets when missing or out of date (game_code.cpp) and
// loaded; false after telling the player why the game cannot start, or when they chose not to start it yet
bool PrepareGameCode(const GameFiles& game);
// breakdown-recomp patch: the installer's build of the game code (game_code.cpp, shown by setup.cpp)
bool GameCodeStale(const GameFiles& game);  // a DLL to build or rebuild
// starts the build on its own thread; msg is posted to hwnd with wp 1 (built) or 0 (failed or cancelled). Returns
// what stops it from starting, for the player; empty when it started (or there was nothing to build)
std::wstring StartGameCodeBuild(const GameFiles& game, void* hwnd, uint32_t msg);
void CancelGameCodeBuild();
bool GameCodeBuildCancelled();
void JoinGameCodeBuild();
struct GameCodeStatus {
    std::wstring stage, time_left;
    float fraction = 0;
    bool ready = false;
};
GameCodeStatus GameCodeProgress();
std::wstring GameCodeFailure();  // what failed, with the end of logs\compile.log
// mechassault-recomp patch: the build on its own thread with no window (RecompLauncher's --prepare), report called about
// once a second; empty when built or nothing was stale, else why not (Windows: game_code.cpp)
std::wstring BuildGameCodeNoWindow(const GameFiles& game, const std::function<void(const GameCodeStatus&)>& report);
// mechassault-recomp patch: --prepare[ --package=<copy>] (app/prepare.cpp), RecompLauncher's setup step: the setup's
// import and game code build with no window, "progress <0..1> <text>" lines on stdout; the process exit code (0 ready,
// 3 no copy given and none imported, 4 the copy given is not one the game takes, 1 anything else)
int PrepareCommand();
uint64_t CompilerFolderBytes();
void DeleteCompilerFolder();
int Instance();  // --instance N on the command line, 0 without: a second copy on this PC for system link tests
void* Window();  // HWND
// boot splash: GameInfo::splash .bmp or .png beside the exe, up before the game window
bool OpenSplash();        // window thread, at launch; false without one, and the game window opens at once
void SplashFirstFrame();  // the game's first Swap: waits out the splash's minimum, then opens the game window
void CloseSplash();       // window thread
void OpenGameWindow(bool apply = true);  // any thread but the window thread's; returns once the window is up
// relaunched: the previous instance keeps its window up until this one has shown its first frames (handover.cpp)
bool StartHandover();   // window thread, at launch; true: the game window starts hidden
bool HandingOver();
void FinishHandover();  // any thread but the window thread's: opens the game window, lets the old instance go
// mechassault-recomp patch: the player sees one window through a relaunch (Windows; handover.cpp)
void* PreviousWindow();  // handed over: the old instance's game window (HWND) until the new one has opened, else null
void PassWindow();       // the old instance, before it starts the new one: names its window to it, no closing animation
void GiveForeground(unsigned long process);  // the old instance, the new one's window up: the focus, if this one has it
void NoWindowAnimations(void* hwnd);         // no opening, closing, minimizing or restoring animation

// held around ImGui: the window thread's messages and the renderer's frame
std::recursive_mutex& UiLock();

// what the game repo defines once
struct Option {  // a setting in the settings file, flag or value
    const char* key;
    bool* flag;
    uint32_t* value;
};
struct GameInfo {
    const wchar_t* title;        // window and splash
    const wchar_t* short_title;  // message boxes
    const wchar_t* name;         // window classes, crash dumps, handover event
    const char* log;             // log prefix
    const char* settings;        // settings file beside the exe
    const wchar_t* splash;       // .bmp or .png beside the exe
    const wchar_t* missing;      // message when neither the game files nor a disc image are found
    std::vector<std::pair<const char*, const char*>> images;  // xbe file name, executable name
    std::vector<Option> options;
    // the settings file's toml::table, for what options cannot hold
    void (*load)(const void* table);
    void (*save)(void* table);
    void (*init)();                // after the settings load, before the window and boot
    void (*loaded)();              // image in memory, before its entry runs
    void (*window)(void* hwnd);    // the game window is up, before boot
    // window thread, each message after ImGui's; true returns result instead of the host's handling
    bool (*message)(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
    void (*ui)(double fps);        // each frame inside the ImGui frame, UiLock held
    // breakdown-recomp patch: the game's own sections of the F1 settings menu (ImGui, inside its window); app::Save()
    // keeps what changed
    void (*menu)() = nullptr;
    void (*pad)(int port, input::Pad& pad);  // a polled pad before the game gets it
    void (*rumble)(int port, uint16_t& left, uint16_t& right);
    // breakdown-recomp patch: what the setup screen accepts (core/game_import.h); null: no setup screen
    const gameimport::Profile* profile = nullptr;
    // breakdown-recomp patch: the installer's optional extras beyond its own (fullscreen, shortcut, compiler), each a
    // settings flag ticked or not; and the controls summary on its last page
    struct Extra {
        const wchar_t* label;
        const wchar_t* detail;
        bool* flag;
    };
    std::vector<Extra> extras = {};
    // mechassault-recomp patch: the languages the title has, for the setup and Settings::language (XC_LANGUAGE values)
    struct Language {
        const wchar_t* name;
        uint32_t xc;
    };
    std::vector<Language> languages = {};
    const wchar_t* controls = nullptr;
    const wchar_t* platform_line = nullptr;  // under the installer's buttons, e.g. the title ID
    // mechassault-recomp patch: the build's version ("v0.5.1+3 (abc1234)", git describe; empty outside git), shown in
    // the F1 menu and first in the log; and the GitHub repository ("owner/name") whose releases update a portable
    // install (app/update.h), null for none
    const char* version = "";
    const char* update_repo = nullptr;
    // mechassault-recomp patch: what an F8 bug mark records about the game (bug_mark.cpp): lines of text
    std::vector<std::string> (*bug_state)() = nullptr;
    // mechassault-recomp patch: each file the title opens (its Xbox path, any thread), e.g. to name the part now loading
    // for pipeline recipes (gpu::SetPipelineStage)
    void (*file_opened)(const std::string& path) = nullptr;
    // mechassault-recomp patch (j, 2026-12-09): a datagram that came to one of the title's UDP ports (its own number,
    // host order), before the title sees it: false drops it (xdk/xnet.cpp). Null: the runtime's own checks only
    bool (*datagram_ok)(uint16_t port, const uint8_t* data, int size) = nullptr;
    // mechassault-recomp patch: Online Play (xdk/online.h). online_compat: which copies can play together (the title,
    // its release and content, e.g. "mechassault-rev1"), null where Online Play is not offered; games_port: the UDP
    // port (the title's own number) its System Link search and its games' announcements go to; make_search: a search
    // as the title's own copies send one, which a host's PC hands its own game for the announcement it lists;
    // answer_search: a listed announcement fitted to answer one search (the searcher's own id copied in, and host, the
    // stand-in it is listed under, network order, as its address), false when either is not the title's own shape;
    // online_build: raised by each release that fixes a hole in the title's network
    // handling, so the server can turn older builds away (its MIN_BUILD)
    const char* (*online_compat)() = nullptr;
    uint16_t games_port = 0;
    std::vector<uint8_t> (*make_search)() = nullptr;
    bool (*answer_search)(const uint8_t* search, int size, uint32_t host, std::vector<uint8_t>& announcement) = nullptr;
    int online_build = 0;
    // mechassault-recomp patch: a package with a program for each release (app.h, PackageDir): release_exe names the
    // one, relative to the package folder, that runs the release this xbe is; other_exes are the programs besides the
    // main one, which an update replaces as well (app/update.cpp)
    const wchar_t* (*release_exe)(const std::vector<uint8_t>& xbe) = nullptr;
    std::vector<std::wstring> other_exes;
    // mechassault-recomp patch (j, 2026-12-20): a word for the player on a release that plays but not in full (the
    // original 2002 one: no multiplayer), shown in the installer once the chosen copy checks out; null when none
    const wchar_t* (*release_note)(const std::string& xbe_code_sha1) = nullptr;
    // mechassault-recomp patch (j, 2026-12-24): a file of the title's (its Xbox path) that is not there for it right
    // now: opening it or asking for its attributes finds nothing (kernel/files.cpp), e.g. the intro movie that F1 >
    // Game > Skip intro leaves out. Null: every file is there
    bool (*file_hidden)(const std::string& path) = nullptr;
    // mechassault-recomp patch (Original switch, 2026-12-26): a setting of the runtime's F1 pages (its key in the
    // settings file) that the game holds at a fixed value right now: its row is greyed out (overlay.cpp Held). The
    // game's rows at the top of each page come through GameInfo::menu with MenuPage("Top <page>"). Null: none held
    bool (*held)(const char* key) = nullptr;
    // mechassault-recomp patch (7-page menu, j 2026-12-27): F1's Reset page on one of the pages (its name in
    // capitals, as on its tab): the game's own settings there back to their defaults, then saved. Null: none
    void (*reset)(const char* page) = nullptr;
    // mechassault-recomp patch (j, 2026-12-29): this copy's version on the LAN / Virtual LAN games list: each game this
    // PC announces carries it, and a game from another version (or from a copy too old to say) is listed as one to
    // update for, and can't be joined (xdk/lan_ping.h). Null: announcements go out and come in as the title made them
    const char* lan_version = nullptr;
};
extern const GameInfo kGame;

// mechassault-recomp patch: F8 bug marks (bug_mark.cpp): the mark (window thread), the picture of the next frame
// (render thread: true with the file when one is due, then SaveBugPicture with its BGRA rows), the note it was saved
void MarkBug();
bool BugShotDue(std::filesystem::path& file);
void SaveBugPicture(std::filesystem::path file, std::vector<uint8_t> bgra, uint32_t w, uint32_t h);
void DrawBugToast();

// sleeps out the rest of the frame for the fps cap
void Pace();
// mechassault-recomp patch (j, 2026-12-07): whether a present waits for the display: V-Sync on, unless the FPS limit is
// a number above the display's refresh rate (240 on a 100 Hz screen), which then wins and the picture may tear
bool SyncToDisplay();

// mechassault-recomp patch: the freeze report (freeze_watch.cpp)
void StartFreezeWatch();
void FreezeWatchWindowBusy(bool busy);
void FreezeWatchTestHang();

}  // namespace app
