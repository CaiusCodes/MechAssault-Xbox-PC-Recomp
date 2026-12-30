#include "app/app.h"
#include "app/overlay.h"
#include "build_info.h"  // MECHASSAULT_DESCRIBE, written at every build (cmake/build_info.cmake)
#include "common/release.h"
#include "core/game_import.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"  // SetPipelineStage
#include "gpu/shaders.h"  // g_smooth_magnified: Terrain filtering
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/online.h"  // kServer, Online Play's switch

#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

#include <imgui.h>

namespace mechassault {
void KeyboardPad(int port, input::Pad& pad);
void LoadBindings(const void* table);
void SaveBindings(void* table);
void BindingsMenu();
void ScriptPad(int port, input::Pad& pad);
void GrinderBot(input::Pad& pad);  // XBE_TEST_BOT, src/game/grinder_net.cpp
void MouseAimPad(int port, input::Pad& pad);
void MouseWindow(void* hwnd);
bool MouseMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
void ControlsPage();  // src/common/controls_page.cpp
void CameraPage();
void ResetControlsPage();
void ResetCameraPage();
void ControlsPad(int port, const input::Pad& pad);
void ControlsLoaded(const void* table);
extern bool g_mouse_aim;
extern uint32_t g_mouse_sensitivity, g_mouse_sensitivity_y;
extern uint32_t g_left_deadzone, g_right_deadzone, g_stick_sensitivity_x, g_stick_sensitivity_y;  // src/game/stick_response.cpp
extern uint32_t g_stick_invert_y, g_stick_response;
extern uint32_t g_button_prompts, g_controller_icons;  // src/common/keyboard_pad.cpp
extern uint32_t g_camera_distance, g_camera_height, g_camera_distance_2, g_camera_height_2, g_camera_shake;  // src/game/camera_view.cpp
extern uint32_t g_view, g_view_2, g_first_person_sway;  // src/game/first_person.cpp
extern uint32_t g_shoulder_left, g_shoulder_left_2, g_shoulder_distance, g_shoulder_distance_2;  // src/game/camera_view.cpp
const gameimport::Profile& Profile();  // src/common/profile.cpp
const wchar_t* ReleaseProgram(const std::vector<uint8_t>& xbe);
const wchar_t* ReleaseNote(const std::string& xbe_code_sha1);
extern bool g_mouse_invert_y;
extern bool g_stick_up_looks_up;  // src/common/mouse_aim.cpp
extern uint32_t g_fov_percent;  // src/game/widescreen.cpp
bool DatagramOk(uint16_t port, const uint8_t* data, int size);  // src/common/datagram_check.cpp
const char* OnlineCompat();  // src/common/online_games.cpp
std::vector<uint8_t> MakeSearch();
bool AnswerSearch(const uint8_t* search, int size, uint32_t host, std::vector<uint8_t>& announcement);
extern bool g_remember_mech, g_remember_hosting;  // src/game/remember.cpp
void ForgetRemembered(bool mechs);
extern uint32_t g_draw_distance;
extern uint32_t g_hud_style;  // src/game/hud_remaster.cpp
extern bool g_unlock_campaign;  // src/game/campaign.cpp
extern bool g_any_mech;         // src/game/any_mech.cpp
extern bool g_infinite_health, g_infinite_ammo, g_upgraded_weapons, g_instant_charge, g_no_cooldown;  // src/game/cheats.cpp
bool CheatsOff();  // a multiplayer game is being played: no cheat acts (src/game/cheats.cpp)
void UpdatePrompts();          // src/game/prompts.cpp
void RecordPad(const input::Pad& pad);  // src/common/bug_state.cpp
std::vector<std::string> BugState();
void NetRate();  // src/common/net_rate.cpp
void LanGuestPoll();  // src/game/online_menu.cpp
bool g_skip_intro = false;  // settings.toml skip_intro: F1 > Game > Skip intro (FileHidden below)
// F1 > Game > Original mode (src/game/original.cpp)
extern bool g_original;
bool OriginalHeld(const char* key);
void OriginalLoaded(const void* table);
void OriginalSave(void* table);
void OriginalFrame(double fps);
void OriginalMenu();
}

namespace {

// the player's own downloadable content, imported into the save location's hard disk (app/dlc.cpp): the Xbox Live
// packs can't ship with the port, so each player brings their own, as with the game itself (GitHub issue #8)
void DlcRow() {
    const bool busy = app::DlcImportBusy();
    const app::DlcStatus st = app::DlcImportStatus();
    std::string label = "Import...";
    if (busy && st.state == app::DlcStatus::Choosing) label = "Choosing...";
    else if (busy) label = (st.state == app::DlcStatus::Copying ? "Copying " : "Checking ") +
                           std::to_string(int(st.fraction * 100.0f)) + "%";
    // one row that opens Import, Use and Remove (7-page menu, j 2026-12-27); open while an import runs
    static bool open = false;
    if (ImGui::IsWindowAppearing()) open = false;
    app::Row("Downloaded content");
    if (app::Button("##dlcopen", open || busy ? "Hide" : "Show", !busy)) open = !open;
    app::Hint("Packs you downloaded on an Xbox: maps, 'Mechs and game types for Multiplayer. Import them, choose whether "
              "your games use them, or remove them.");
    if (!open && !busy) return;
    app::Row("    Import packs");
    if (app::Button("##dlc", label.c_str(), !busy)) app::StartDlcImport({}, app::SavesDir(), app::Window());
#ifdef _WIN32
    app::Hint("Packs you downloaded on an Xbox: maps, 'Mechs and game types. Choose the folder that holds them, from "
              "the Xbox's hard disk (E:\\TDATA\\4D530017) or a backup. Each pack is checked, then copied into your "
              "saves. Multiplayer lists them from the next time you open it.");
#else
    app::Hint("Packs you downloaded on an Xbox: maps, 'Mechs and game types. Put them in the dlc folder beside "
              "MechAssault (the Xbox's E:\\TDATA\\4D530017 folder, or its packs), then choose Import. Multiplayer lists "
              "them from the next time you open it.");
#endif
    // what it is doing or did, else what is there
    std::string line = st.state != app::DlcStatus::Idle ? st.line
                                                        : app::DlcInstalledLine(app::SavesDir(), ImGui::IsWindowAppearing());
    if (line.empty()) line = "None imported yet";
    app::Note(("    " + line).c_str());

    // a host's game asks each joiner for the packs of its map and of every 'Mech it offers, so a player without them
    // can join only a host with none in use (j 2026-12-11: the host turns them off, or the player without them hosts)
    app::Row("    Use downloaded content");
    if (app::Toggle("##usedlc", app::Get().use_dlc)) app::Save();
    app::Hint("Off: Multiplayer leaves your packs out from the next time you open it, so players without them can join "
              "your games. They stay imported; turn this back on to use them.");

    // two presses: the first asks, the second removes; the question goes with the menu, or after a few seconds
    using Clock = std::chrono::steady_clock;
    static Clock::time_point asked{};
    const Clock::time_point now = Clock::now();
    if (ImGui::IsWindowAppearing() || now - asked > std::chrono::seconds(6)) asked = {};
    const bool asking = asked != Clock::time_point{};
    const bool any = !app::DlcInstalledLine(app::SavesDir()).empty();
    app::Row("    Remove packs");
    if (app::Button("##dlcremove", asking ? "Press again to remove" : "Remove...", any && !busy)) {
        if (asking) {
            asked = {};
            app::RemoveDlc(app::SavesDir());
        } else {
            asked = now;
        }
    }
    app::Hint("Deletes the imported packs from your saves. The folder you imported them from is not touched, so Import "
              "brings them back.");
}

// The box a player gets on choosing a game that uses downloaded content they don't have also says what to do about
// it (j 2026-12-11). Rev 1 builds it at 0x92920: string 0x20000 (read at 0x84DB6 from a table of three, English,
// German and French: GameRelease::missing_content), a line break, then the missing packs' numbers. Before the game
// starts, the table is pointed at the port's own words, in system memory.
void Loaded() {
    const uint32_t table = mechassault::Current().missing_content;
    if (!table) return;
    static const char16_t* const kText[3] = {
        u"You don't have all the downloaded content this game uses. Host the game yourself, or ask the host to turn off "
        u"downloaded content in the F1 menu. Packages needed:",
        u"Ihnen fehlen Download-Inhalte, die dieses Spiel verwendet. Hosten Sie das Spiel selbst oder bitten Sie den "
        u"Host, Download-Inhalte im F1-Menü auszuschalten. Benötigte Pakete:",
        u"Il vous manque du contenu téléchargé utilisé par ce jeu. Hébergez vous-même la partie ou demandez à l'hôte de "
        u"désactiver le contenu téléchargé dans le menu F1. Paquets requis:",
    };
    for (uint32_t i = 0; i < 3; i++) {
        const std::u16string s = kText[i];
        const uint32_t va = mem::AllocSystem(uint32_t(s.size() + 1) * 2);
        if (!va) return;
        for (size_t c = 0; c <= s.size(); c++) kernel::W16(va + uint32_t(c) * 2, c < s.size() ? uint16_t(s[c]) : 0);
        kernel::W32(table + i * 4, va);
    }
}

void GamePage();
void CheatsPage();
void ResetPage(const char* page);

// F1 > Camera & HUD's first rows: the HUD's look (src/game/hud_remaster.cpp; j 2026-12-22) and, in widescreen, where its
// pieces sit (the runtime's hud_edges, gpu/widescreen.h)
void HudRows() {
    app::Heading("HUD");
    ImGui::BeginDisabled(mechassault::OriginalHeld("hud_style"));
    app::Row("HUD style");
    int style = mechassault::g_hud_style == 1 ? 1 : 0;
    const char* kStyles[] = {"Original", "Remastered"};
    if (app::Pick("##hud_style", style, kStyles, 2)) {
        mechassault::g_hud_style = uint32_t(style);
        app::Save();
    }
    app::Hint("Remastered draws the weapon gauge, the radar and the crosshairs anew, sharp at any resolution and in "
              "the same places. You can switch at any time.");
    ImGui::EndDisabled();
    app::Settings& s = app::Get();
    if (s.aspect_ratio == app::kAspectWide || s.aspect_ratio == app::kAspectWide169 ||
        s.aspect_ratio == app::kAspectWide219) {
        app::Row("HUD at the edges");
        if (app::Toggle("##hud_edges", s.hud_edges)) app::Save();
        app::Hint("The radar and weapon gauges move out to the screen's edges. Off keeps them around the middle, as on a "
                  "4:3 TV.");
    }
}

// the F1 menu's game pages (6-page menu, j 2026-12-27): Game (language, skip intro, downloaded content), the end of
// Graphics (terrain, draw distance, shadows), Camera & HUD, Controls (src/common/controls_page.cpp), Extras
// (the campaign unlock, any 'Mech, health, ammo, weapons, cooldown; the texture packs after them are the runtime's)
void GameMenu() {
    mechassault::OriginalMenu();  // Original mode: its switch atop Game, a line atop the pages it holds rows on
    if (app::MenuPage("Game")) GamePage();
    if (app::MenuPage("Graphics")) {
        ImGui::BeginDisabled(mechassault::OriginalHeld("draw_distance"));  // Original mode holds these three
        // graphics investigation 2026-12-20: the terrain's and buildings' stretched maps (gpu/shaders.cpp kSmoothHlsl)
        app::Row("Terrain filtering");
        int smooth = gpu::g_smooth_magnified ? 1 : 0;
        const char* kSmooth[] = {"Original", "Smooth"};
        if (app::Pick("##terrain_filter", smooth, kSmooth, 2)) {
            gpu::g_smooth_magnified = smooth == 1;
            app::Save();
        }
        app::Hint("Smooth draws the ground's colours, its grass to rock blends and the baked light on the ground and "
                  "buildings without the blocky creases of the original filtering, up close. Same colours; only how you "
                  "see it.");
        app::Heading("World");
        app::Row("Draw distance");
        if (app::Slider("##draw", mechassault::g_draw_distance, 100, 300, "%d%%")) app::Save();
        app::Hint("How far the world is drawn, and the fog with it: 100% is the original. Farther costs a little "
                  "speed.");
        // j 2026-12-20: the 'Mechs' stencil shadows with a soft edge (gpu/d3d12.cpp SoftShadowDraw)
        app::Row("Shadow edges");
        int soft = gpu::g_soft_shadows ? 1 : 0;
        const char* kSoft[] = {"Original", "Soft"};
        if (app::Pick("##shadow_edges", soft, kSoft, 2)) {
            gpu::g_soft_shadows = soft == 1;
            app::Save();
        }
        app::Hint("Soft gives the shadows of 'Mechs and vehicles a soft edge instead of a hard, jagged one. Same shape "
                  "and darkness.");
        // issue #21: shadows reach the ground below the level's height 0 too (xdk/d3d8.cpp ShadowReach)
        app::Row("Shadow length");
        int reach = gpu::g_shadow_reach ? 1 : 0;
        const char* kReach[] = {"Original", "To the ground"};
        if (app::Pick("##shadow_reach", reach, kReach, 2)) {
            gpu::g_shadow_reach = reach == 1;
            app::Save();
        }
        app::Hint("The original stretches shadows only so far down, so on low ground such as Mission 1's valley road "
                  "and the city a 'Mech's shadow is short or missing. To the ground gives it its shadow there too.");
        ImGui::EndDisabled();
    }
    if (app::MenuPage("Camera & HUD")) {
        HudRows();
        mechassault::CameraPage();
    }
    if (app::MenuPage("Controls")) mechassault::ControlsPage();
    if (app::MenuPage("Extras")) CheatsPage();
}

// F1's Reset page (GameInfo::reset): the game's settings on that page back to their defaults
void ResetPage(const char* page) {
    const std::string p = page;
    if (p == "GRAPHICS") {
        mechassault::g_draw_distance = 100;
        gpu::g_smooth_magnified = true;
        gpu::g_soft_shadows = true;
        gpu::g_shadow_reach = true;
    } else if (p == "CAMERA & HUD") {
        mechassault::g_hud_style = 0;
        mechassault::ResetCameraPage();
    } else if (p == "CONTROLS") {
        mechassault::ResetControlsPage();  // the set it shows
    } else if (p == "EXTRAS") {
        mechassault::g_unlock_campaign = mechassault::g_any_mech = false;
        mechassault::g_infinite_health = mechassault::g_infinite_ammo = mechassault::g_upgraded_weapons = false;
        mechassault::g_instant_charge = mechassault::g_no_cooldown = false;
    }
    app::Save();
}

void GamePage() {
    // the console language the game is told; it reads it as it starts
    static const std::pair<const char*, uint32_t> kLanguages[] = {{"English", 1}, {"Franç" "ais", 4}, {"Deutsch", 3}};
    int lang = 0;
    for (int i = 0; i < 3; i++)
        if (kLanguages[i].second == app::Get().language) lang = i;
    const char* names[] = {kLanguages[0].first, kLanguages[1].first, kLanguages[2].first};
    app::Row("Language");
    if (app::Pick("##language", lang, names, 3)) {
        app::Get().language = kLanguages[lang].second;
        app::Save();
    }
    app::Hint("Text and speech, from the next time the game starts.");
    app::Row("Skip intro");
    ImGui::BeginDisabled(mechassault::OriginalHeld("skip_intro"));
    if (app::Toggle("##skipintro", mechassault::g_skip_intro)) app::Save();
    ImGui::EndDisabled();
    app::Hint("The game starts at the title screen, without the intro movie and its sound. From the next time the "
              "game starts.");
    // Remember 'Mech and skin, Remember hosting settings and Forget left the menu (7-page menu, j 2026-12-27): the game
    // always remembers (remember_mech and remember_hosting stay in settings.toml)
    app::Heading("Multiplayer");
    if (mechassault::Rev1()) DlcRow();  // the original 2002 release has no downloadable content (issue #11)
}

// j 2026-12-11: the campaign unlock and any 'Mech on a page of their own; j 2026-12-12: five more, and no cheat in a
// multiplayer game: the page greys out while one is played (the five never act in one, src/game/cheats.cpp; the
// unlock and any 'Mech only touch the campaign's menus)
void CheatsPage() {
    const bool off = mechassault::CheatsOff();
    if (off) {
        app::Heading("Cheats are off in multiplayer games");
        ImGui::BeginDisabled();
    }
    app::Heading("Unlocks");
    app::Row("Unlock whole campaign");
    if (app::Toggle("##unlock", mechassault::g_unlock_campaign)) app::Save();
    app::Hint("Every mission and movie in the campaign's Select Mission, from the next visit to it. It is saved in your "
              "profile as you play on.");
    app::Row("Any 'Mech in missions");
    const bool rev1 = mechassault::Rev1();  // src/game/any_mech.cpp: Rev 1 only
    const bool held = !rev1 || mechassault::OriginalHeld("any_mech");  // and while Original mode holds it
    if (held) ImGui::BeginDisabled();
    if (app::Toggle("##anymech", mechassault::g_any_mech)) app::Save();
    if (held) ImGui::EndDisabled();
    app::Hint(rev1 ? "Select 'Mech before a mission offers every 'Mech, after the mission's own, from the next time it "
                     "opens. One from outside the mission wears its multiplayer colours and loads a little longer."
                   : "Needs MechAssault Rev 1 (the 2003 reissue): your copy is the original 2002 release.");
    app::Heading("In missions only");
    app::Row("Infinite health");
    if (app::Toggle("##health", mechassault::g_infinite_health)) app::Save();
    app::Hint("Your 'Mech takes no damage. Campaign missions only, never in multiplayer.");
    app::Row("Infinite ammo");
    if (app::Toggle("##ammo", mechassault::g_infinite_ammo)) app::Save();
    app::Hint("Your weapons never run out. Campaign missions only, never in multiplayer.");
    app::Row("Upgraded weapons");
    if (app::Toggle("##upgrade", mechassault::g_upgraded_weapons)) app::Save();
    app::Hint("Your weapons go straight to their top level, as if you had picked up every upgrade. Turning it off keeps "
              "them until your next 'Mech. Campaign missions only, never in multiplayer.");
    app::Row("Instant weapon charge");
    if (app::Toggle("##charge", mechassault::g_instant_charge)) app::Save();
    app::Hint("A weapon you hold fire to charge is fully charged at once. Campaign missions only, never in "
              "multiplayer.");
    app::Row("No weapon cooldown");
    if (app::Toggle("##cooldown", mechassault::g_no_cooldown)) app::Save();
    app::Hint("Your weapons fire again at once, with no wait between shots, and never overheat. Campaign missions only, "
              "never in multiplayer.");
    if (off) ImGui::EndDisabled();
}

// keyboard and mouse buttons (rebindable), then a test script's presses when XBE_PAD_SCRIPT is set
void Pad(int port, input::Pad& pad) {
    if (port == 0) mechassault::UpdatePrompts();
    mechassault::ScriptPad(port, pad);  // a test script stands in for a controller
    if (port == 0) mechassault::GrinderBot(pad);  // XBE_TEST_BOT: a test bot plays (src/game/grinder_net.cpp)
    // a controller's right stick up looks up through the game's own Invert Y Axis, Off for a new profile
    // (src/game/invert_y.cpp)
    mechassault::ControlsPad(port, pad);  // the sticks as F1 > Controls draws them
    mechassault::KeyboardPad(port, pad);
    mechassault::MouseAimPad(port, pad);
    if (port == 0) mechassault::RecordPad(pad);  // for F8 bug marks
    if (port == 0) mechassault::NetRate();  // 20 'Mech updates a second, once a frame on the game's thread
    if (port == 0) mechassault::LanGuestPoll();  // a LAN player's lobby while the host changes its settings
}

// pipeline recipes (gpu::SetPipelineStage): the part of the game now loading names the stage, so its recorded shaders
// and pipelines are built on worker threads while it loads (stutter under Proton, the Steam Deck). MechAssault keeps
// each level's data in a file on the utility drive, z:\<8 hex digits>.cache (copied there from the level's .mgf on
// the disc; Control.cache indexes them), and opens it as the level loads: its name is the stage.
void FileOpened(const std::string& path) {
    if (std::getenv("XBE_OPENLOG")) LOGR("file opened: %s", path.c_str());
    size_t slash = path.find_last_of("\\/");
    std::string base = path.substr(slash == std::string::npos ? 0 : slash + 1);
    for (char& c : base) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (base.size() != 14 || base.compare(8, 6, ".cache") != 0) return;  // control.cache, other files
    base.resize(8);
    if (base.find_first_not_of("0123456789abcdef") != std::string::npos) return;
    gpu::SetPipelineStage("z" + base);
}

// F1 > Game > Skip intro (j, 2026-12-24): the intro movie, which only the title screen's first stage (the "Title/Legal
// Screen", vtable Rev 1 0x313630) plays as the game starts, is not on the disc for the game. That stage then finds no
// movie and moves straight on to the title screen, as on the console without the file: the movie is never opened, so
// none of its picture or sound plays, not even a first frame. Both discs (Movie\NTSC or Movie\PAL\MAIntro.bik,
// the only place either uses it), Windows and Linux; a mission end's restart goes back to the menus without it anyway
bool FileHidden(const std::string& path) {
    if (!mechassault::g_skip_intro) return false;
    std::string p = path;
    for (char& c : p) c = c == '/' ? '\\' : char(std::tolower(static_cast<unsigned char>(c)));
    auto ends = [&p](const char* tail) {
        const size_t n = std::strlen(tail);
        return p.size() >= n && p.compare(p.size() - n, n, tail) == 0;
    };
    if (!ends("\\movie\\ntsc\\maintro.bik") && !ends("\\movie\\pal\\maintro.bik")) return false;
    static bool logged = false;
    if (!logged) LOGR("skip intro: the intro movie is left out");
    logged = true;
    return true;
}

}  // namespace

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"MechAssault",
    .short_title = L"MechAssault",
    .name = L"MechAssault",
    .log = "mechassault",
    .settings = "settings.toml",
    .splash = L"splash",
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xbe with its files beside it.",
    .images = {{"default.xbe", "MechAssault"}},
    .options = {{"mouse_aim", &mechassault::g_mouse_aim, nullptr},  // game settings kept in the settings file
                {"mouse_sensitivity", nullptr, &mechassault::g_mouse_sensitivity},  // percent, 100 = 0.05 degrees a count
                {"mouse_sensitivity_y", nullptr, &mechassault::g_mouse_sensitivity_y},
                {"mouse_invert_y", &mechassault::g_mouse_invert_y, nullptr},
                // a controller's sticks (src/game/stick_response.cpp): percent; 30 and 100 are the game's own
                {"left_stick_deadzone", nullptr, &mechassault::g_left_deadzone},
                {"right_stick_deadzone", nullptr, &mechassault::g_right_deadzone},
                {"stick_sensitivity_x", nullptr, &mechassault::g_stick_sensitivity_x},
                {"stick_sensitivity_y", nullptr, &mechassault::g_stick_sensitivity_y},
                {"stick_invert_y", nullptr, &mechassault::g_stick_invert_y},  // 0 the profile's, 1 off, 2 on
                {"stick_response", nullptr, &mechassault::g_stick_response},  // 0 the game's curve, 1 linear
                // the button prompts (src/game/prompts.cpp): 0 automatic; which device, and which controller's icons
                {"button_prompts", nullptr, &mechassault::g_button_prompts},
                {"controller_icons", nullptr, &mechassault::g_controller_icons},
                // F1 > Camera (src/game/camera_view.cpp), percent of the game's own; _2 the second split screen player's
                {"camera_distance", nullptr, &mechassault::g_camera_distance},
                {"camera_height", nullptr, &mechassault::g_camera_height},
                {"camera_distance_2", nullptr, &mechassault::g_camera_distance_2},
                {"camera_height_2", nullptr, &mechassault::g_camera_height_2},
                {"camera_shake", nullptr, &mechassault::g_camera_shake},
                // each player's view (src/game/first_person.cpp): 0 the original, 1 first person, 2 over the shoulder;
                // and that one's side and distance
                {"view", nullptr, &mechassault::g_view},
                {"view_2", nullptr, &mechassault::g_view_2},
                {"shoulder_left", nullptr, &mechassault::g_shoulder_left},
                {"shoulder_left_2", nullptr, &mechassault::g_shoulder_left_2},
                {"shoulder_distance", nullptr, &mechassault::g_shoulder_distance},
                {"shoulder_distance_2", nullptr, &mechassault::g_shoulder_distance_2},
                {"first_person_sway", nullptr, &mechassault::g_first_person_sway},
                // earlier builds' F1 option, kept until the game saves the profile (src/game/invert_y.cpp)
                {"stick_up_looks_up", &mechassault::g_stick_up_looks_up, nullptr},
                {"fov_percent", nullptr, &mechassault::g_fov_percent},  // field of view, 80-130
                {"draw_distance", nullptr, &mechassault::g_draw_distance},  // percent of the game's, 100-300
                {"smooth_terrain", &gpu::g_smooth_magnified, nullptr},  // F1 > Graphics > Terrain filtering
                {"soft_shadows", &gpu::g_soft_shadows, nullptr},        // F1 > Graphics > Shadow edges
                {"shadow_reach", &gpu::g_shadow_reach, nullptr},        // F1 > Graphics > Shadow length
                // F1 > Game (src/game/remember.cpp); the choices themselves are in remembered.toml
                {"remember_mech", &mechassault::g_remember_mech, nullptr},
                {"remember_hosting", &mechassault::g_remember_hosting, nullptr},
                {"skip_intro", &mechassault::g_skip_intro, nullptr},  // F1 > Game > Skip intro, off by default

                {"hud_style", nullptr, &mechassault::g_hud_style},  // F1 > Display: 0 original, 1 Remastered
                {"unlock_campaign", &mechassault::g_unlock_campaign, nullptr},
                {"any_mech", &mechassault::g_any_mech, nullptr},  // every 'Mech in Select 'Mech (src/game/any_mech.cpp)
                // F1 > Cheats for player 1's 'Mech (src/game/cheats.cpp)
                {"infinite_health", &mechassault::g_infinite_health, nullptr},
                {"infinite_ammo", &mechassault::g_infinite_ammo, nullptr},
                {"upgraded_weapons", &mechassault::g_upgraded_weapons, nullptr},
                {"instant_charge", &mechassault::g_instant_charge, nullptr},
                {"no_cooldown", &mechassault::g_no_cooldown, nullptr},
                {"original", &mechassault::g_original, nullptr}},  // F1 > Game > Original mode (src/game/original.cpp)
    // [bindings]: keys and mouse buttons (src/common/keyboard_pad.cpp), settings of older files
    // (src/common/controls_page.cpp); then Original mode's [saved_before_original] (src/game/original.cpp)
    .load = [](const void* table) {
        mechassault::ControlsLoaded(table);
        mechassault::OriginalLoaded(table);
    },
    .save = [](void* table) {
        mechassault::SaveBindings(table);
        mechassault::OriginalSave(table);
    },
    .init = nullptr,
    .loaded = Loaded,  // the missing downloaded content box's text
    .window = mechassault::MouseWindow,  // raw mouse input (src/common/mouse_aim.cpp)
    .message = mechassault::MouseMessage,
    .ui = mechassault::OriginalFrame,  // Original mode keeps what it holds (src/game/original.cpp)
    .menu = GameMenu,
    .pad = Pad,  // keyboard and mouse buttons as pad 1, rebindable; XBE_PAD_SCRIPT for test runs
    .rumble = nullptr,
    .profile = &mechassault::Profile(),  // src/common/profile.cpp
    // the setup's extras (mouse aim is on by default and lives in F1 > Controls, j 2026-11-09)
    // Online games only while Online Play is on (online::kServer, its switch)
    .extras = [] {
        std::vector<app::GameInfo::Extra> e = {
            {L"Unlock the whole campaign", L"Every mission and movie playable from the mission select at once.",
             &mechassault::g_unlock_campaign},
            {L"Any 'Mech in missions", L"Pick any 'Mech before a campaign mission, not only the mission's own.",
             &mechassault::g_any_mech}};
        if (online::kServer[0])
            e.push_back({L"Online games", L"Online Play in the game's Multiplayer menu: host and join games over the "
                         L"internet.", &app::Get().online_games});
        return e;
    }(),
    .languages = {{L"English", 1}, {L"Français", 4}, {L"Deutsch", 3}},  // the disc's (En, Fr, De)
    .controls = L"Mouse aim · WASD move · Left click fire · Right click or Q cycle weapons · "
                L"1 2 3 energy, ballistic, missile · Space jump jets · Shift defense · Esc pause",
    .platform_line = L"Original Xbox · Title ID 4D530017",
    .version = MECHASSAULT_DESCRIBE,
    .update_repo = "CaiusCodes/MechAssault-Xbox-PC-Recomp",  // its releases carry MechAssault.zip (app/update.h)
    .bug_state = mechassault::BugState,  // F8 (src/common/bug_state.cpp)
    .file_opened = FileOpened,  // pipeline recipes per mission or map
    .datagram_ok = mechassault::DatagramOk,  // System Link datagrams in the game's own shape only
    // Online Play: System Link's games list on port 1001 (src/common/online_games.cpp)
    .online_compat = mechassault::OnlineCompat,
    .games_port = 1001,
    .make_search = mechassault::MakeSearch,
    .answer_search = mechassault::AnswerSearch,
    .online_build = 1,  // raise with each release that fixes a network hole (online/signal MIN_BUILD)
    // the original 2002 release's own program in the package (issue #11; src/common/profile.cpp)
    .release_exe = mechassault::ReleaseProgram,
#ifdef _WIN32
    .other_exes = {L"resources\\runtime\\2002\\MechAssault.exe"},
#else
    .other_exes = {L"resources/runtime/2002/MechAssault"},  // with its stand-in library in stub/ (make_linux_release.sh)
#endif
    .release_note = mechassault::ReleaseNote,  // the installer warns that the 2002 release has no multiplayer
    .file_hidden = FileHidden,  // F1 > Game > Skip intro: the intro movie
    .held = mechassault::OriginalHeld,  // Original mode greys out the runtime's rows it holds
    .reset = ResetPage,                 // F1's Reset page on the game's pages
    // (j 2026-12-29) LAN / Virtual LAN games list: only copies of the same version play together (git describe as
    // the corner shows it: a release's tag, or a test build's commit)
    .lan_version = sizeof(MECHASSAULT_DESCRIBE) > 1 ? MECHASSAULT_DESCRIBE : "v" MECHASSAULT_VERSION,
};
