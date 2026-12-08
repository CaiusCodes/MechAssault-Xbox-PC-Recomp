#include "app/app.h"
#include "app/overlay.h"
#include "build_info.h"  // MECHASSAULT_DESCRIBE, written at every build (cmake/build_info.cmake)
#include "core/game_import.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"  // SetPipelineStage

#include <cctype>
#include <cstdlib>
#include <string>

#include <imgui.h>

namespace mechassault {
void KeyboardPad(int port, input::Pad& pad);
void LoadBindings(const void* table);
void SaveBindings(void* table);
void BindingsMenu();
void ScriptPad(int port, input::Pad& pad);
void MouseAimPad(int port, input::Pad& pad);
void MouseWindow(void* hwnd);
bool MouseMessage(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
void MouseMenu();
extern bool g_mouse_aim;
extern uint32_t g_mouse_sensitivity;
const gameimport::Profile& Profile();  // src/common/profile.cpp
extern bool g_mouse_invert_y;
extern bool g_stick_up_looks_up;  // src/common/mouse_aim.cpp
extern uint32_t g_fov_percent;  // src/game/widescreen.cpp
extern uint32_t g_draw_distance;
extern bool g_unlock_campaign;  // src/game/campaign.cpp
void UpdatePrompts();          // src/game/prompts.cpp
void RecordPad(const input::Pad& pad);  // src/common/bug_state.cpp
std::vector<std::string> BugState();
extern uint32_t g_net_updates;  // src/common/net_rate.cpp
void NetRate();
void JoinCodePanel(double fps);  // src/common/join_code.cpp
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
    app::Row("Downloadable content");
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
    app::Note(line.c_str());
}

// the F1 menu's game tabs: Controls, then Gameplay (field of view, language, the campaign unlock, downloadable content)
void GameMenu() {
    mechassault::MouseMenu();
    if (app::MenuPage("Graphics")) {
        app::Row("Draw distance");
        if (app::Slider("##draw", mechassault::g_draw_distance, 100, 300, "%d%%")) app::Save();
        app::Hint("How far the world is drawn, and the fog with it: 100% is the original. Farther costs a little "
                  "speed.");
    }
    if (app::MenuPage("Network")) {
        // each PC sends its own 'Mech at its own rate, so a PC left at the original plays with one at 20
        static const uint32_t kRates[] = {5, 10, 20, 30};
        static const char* kRateNames[] = {"5 a second (original)", "10 a second", "20 a second", "30 a second"};
        int rate = 2;
        for (int i = 0; i < 4; i++)
            if (kRates[i] == mechassault::g_net_updates) rate = i;
        app::Row("'Mech updates");
        if (app::Pick("##net_updates", rate, kRateNames, 4)) {
            mechassault::g_net_updates = kRates[rate];
            app::Save();
        }
        app::Hint("How often your 'Mech's movement and shots go to the other players in System Link and online games. "
                  "The original sends 5 a second, so they see you up to 200 ms late; 20 shows you about 150 ms sooner "
                  "and uses under 2 KB a second for each player. Each PC sets its own.");
    }
    if (!app::MenuPage("Game")) return;
    app::Row("Field of view");
    if (app::Slider("##fov", mechassault::g_fov_percent, 80, 130, "%d%%")) app::Save();
    app::Hint("Of the game's own view, for every camera including cutscenes; 100% is the original.");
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
    app::Row("Unlock whole campaign");
    if (app::Toggle("##unlock", mechassault::g_unlock_campaign)) app::Save();
    app::Hint("Every mission and movie in the campaign's Select Mission, from the next visit to it. It is saved in your "
              "profile as you play on.");
    DlcRow();
}

// keyboard and mouse buttons (rebindable), then a test script's presses when XBE_PAD_SCRIPT is set
void Pad(int port, input::Pad& pad) {
    if (port == 0) mechassault::UpdatePrompts();
    mechassault::ScriptPad(port, pad);  // a test script stands in for a controller
    // a controller's right stick up looks up through the game's own Invert Y Axis, Off for a new profile
    // (src/game/invert_y.cpp)
    mechassault::KeyboardPad(port, pad);
    mechassault::MouseAimPad(port, pad);
    if (port == 0) mechassault::RecordPad(pad);  // for F8 bug marks
    if (port == 0) mechassault::NetRate();  // 'Mech updates (F1 > Network), once a frame on the game's thread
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
                {"mouse_invert_y", &mechassault::g_mouse_invert_y, nullptr},
                // earlier builds' F1 option, kept until the game saves the profile (src/game/invert_y.cpp)
                {"stick_up_looks_up", &mechassault::g_stick_up_looks_up, nullptr},
                {"fov_percent", nullptr, &mechassault::g_fov_percent},  // field of view, 80-130
                {"draw_distance", nullptr, &mechassault::g_draw_distance},  // percent of the game's, 100-300
                {"unlock_campaign", &mechassault::g_unlock_campaign, nullptr},
                {"net_updates", nullptr, &mechassault::g_net_updates}},  // a second, 5-30 (src/common/net_rate.cpp)
    .load = mechassault::LoadBindings,  // [bindings]: keys and mouse buttons (src/common/keyboard_pad.cpp)
    .save = mechassault::SaveBindings,
    .init = nullptr,
    .loaded = nullptr,
    .window = mechassault::MouseWindow,  // raw mouse input (src/common/mouse_aim.cpp)
    .message = mechassault::MouseMessage,
    .ui = mechassault::JoinCodePanel,  // the online game's join code on the host's screen (src/common/join_code.cpp)
    .menu = GameMenu,
    .pad = Pad,  // keyboard and mouse buttons as pad 1, rebindable; XBE_PAD_SCRIPT for test runs
    .rumble = nullptr,
    .profile = &mechassault::Profile(),  // src/common/profile.cpp
    // the setup's extras (mouse aim is on by default and lives in F1 > Controls, j 2026-11-09)
    .extras = {{L"Unlock the whole campaign", L"Every mission and movie playable from the mission select at once.",
                &mechassault::g_unlock_campaign},
               {L"Online games", L"Host and join System Link games over the internet, in the game's own menu.",
                &app::Get().online_games}},
    .languages = {{L"English", 1}, {L"Français", 4}, {L"Deutsch", 3}},  // the disc's (En, Fr, De)
    .controls = L"Mouse aim · WASD move · Left click fire · Right click or Q cycle weapons · "
                L"1 2 3 energy, ballistic, missile · Space jump jets · Shift defense · Esc pause",
    .platform_line = L"Original Xbox · Title ID 4D530017",
    .version = MECHASSAULT_DESCRIBE,
    .update_repo = "CaiusCodes/MechAssault-Xbox-PC-Recomp",  // its releases carry MechAssault.zip (app/update.h)
    .bug_state = mechassault::BugState,  // F8 (src/common/bug_state.cpp)
    .file_opened = FileOpened,  // pipeline recipes per mission or map
};
