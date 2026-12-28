// F1 > Display > Original mode (2026-12-26): one switch that puts every enhancement of the port back to how the game
// shipped on the Xbox, and gives the player's own settings back exactly when it is turned off.
//
// Turning it on keeps the current value of each setting below in the settings file's [saved_before_original] table
// and sets the Xbox's own value; while it is on those settings are held there (their F1 rows greyed out, with a line
// at the page's top saying why; anything else that would change one, such as a Reset button, the V key's next view
// or a hand edit of the file, is put back at once). Turning it off sets each one back to the kept value and drops
// the table. The switch and the table are in settings.toml, so the mode lasts through restarts and through the
// restart at a mission's end.
//
// What is held, and what the Xbox's value is (docs/ORIGINAL_MODE.md has the whole table, with what is left alone and
// why): the picture's shape (4:3), the frame rate (30 fps, the console's), the HUD style, anisotropic filtering, the
// texture detail bias, AI upscaled textures and texture packs, draw distance, terrain filtering, shadow edges and length, the
// field of view, camera height, distance and shake, the view (behind the 'Mech, for both players), the controller's
// dead zones, sensitivity and response curve, the controller icons (the Original Xbox's), the intro movie and any
// 'Mech in missions (Rev 1 only: the 2002 release has no such option, so it is not touched there). Display, sound,
// language, keys, the mouse, network settings, cheats and bug fixes stay as the player has them.
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "common/app_build.h"
#include "common/release.h"

#ifdef MECHASSAULT_APP
#include <imgui.h>
#include <toml++/toml.hpp>
#include "app/app.h"
#include "app/overlay.h"
#include "core/log.h"
#include "gpu/shaders.h"  // g_smooth_magnified, g_soft_shadows
#endif

namespace mechassault {
bool g_original = false;  // settings.toml original: F1 > Display > Original mode
bool OriginalOn() { return g_original; }

#ifdef MECHASSAULT_APP
extern uint32_t g_hud_style, g_draw_distance, g_fov_percent;
extern uint32_t g_camera_distance, g_camera_height, g_camera_distance_2, g_camera_height_2, g_camera_shake;
extern uint32_t g_view, g_view_2;
extern uint32_t g_left_deadzone, g_right_deadzone, g_stick_sensitivity_x, g_stick_sensitivity_y, g_stick_response;
extern uint32_t g_controller_icons;
extern bool g_skip_intro, g_any_mech;

namespace {

// a held setting: its key in the settings file, where it lives (a flag or a number) and the Xbox's value
struct Item {
    const char* key;
    bool* flag;
    uint32_t* value;
    uint32_t stock;
    bool rev1_only;  // an option the 2002 release does not have: left alone there
};

const std::vector<Item>& Items() {
    static const std::vector<Item> items = [] {
        app::Settings& s = app::Get();
        return std::vector<Item>{
            // F1 > Display
            {"aspect_ratio", nullptr, &s.aspect_ratio, app::kAspect43, false},
            {"fps_cap", nullptr, &s.fps_cap, 30, false},  // the console's 30 fps
            {"hud_style", nullptr, &g_hud_style, 0, false},
            // F1 > Graphics
            {"anisotropic_filtering", nullptr, &s.aniso, 0, false},  // as the game asks
            {"texture_detail", nullptr, &s.texture_detail, 0, false},
            {"draw_distance", nullptr, &g_draw_distance, 100, false},
            {"smooth_terrain", &gpu::g_smooth_magnified, nullptr, 0, false},
            {"soft_shadows", &gpu::g_soft_shadows, nullptr, 0, false},
            {"shadow_reach", &gpu::g_shadow_reach, nullptr, 0, false},
            // F1 > Textures
            {"ai_textures", nullptr, &s.ai_textures, 0, false},
            {"custom_textures", &s.custom_textures, nullptr, 0, false},  // no texture pack
            // F1 > Controls
            {"controller_icons", nullptr, &g_controller_icons, 1, false},  // the Original Xbox's
            {"left_stick_deadzone", nullptr, &g_left_deadzone, 30, false},
            {"right_stick_deadzone", nullptr, &g_right_deadzone, 30, false},
            {"stick_sensitivity_x", nullptr, &g_stick_sensitivity_x, 100, false},
            {"stick_sensitivity_y", nullptr, &g_stick_sensitivity_y, 100, false},
            {"stick_response", nullptr, &g_stick_response, 0, false},
            // F1 > Camera
            {"fov_percent", nullptr, &g_fov_percent, 100, false},
            {"camera_height", nullptr, &g_camera_height, 100, false},
            {"camera_distance", nullptr, &g_camera_distance, 100, false},
            {"camera_height_2", nullptr, &g_camera_height_2, 100, false},
            {"camera_distance_2", nullptr, &g_camera_distance_2, 100, false},
            {"camera_shake", nullptr, &g_camera_shake, 100, false},
            {"view", nullptr, &g_view, 0, false},
            {"view_2", nullptr, &g_view_2, 0, false},
            // F1 > Game, Cheats
            {"skip_intro", &g_skip_intro, nullptr, 0, false},  // read as the game starts
            {"any_mech", &g_any_mech, nullptr, 0, true},
        };
    }();
    return items;
}

std::map<std::string, int64_t> g_saved;  // [saved_before_original]: the player's own values while the mode is on
// g_saved is changed on the menu thread (the switch, Hold) and read by app::Save() on the game thread too
std::recursive_mutex g_saved_lock;

bool Applies(const Item& it) { return !it.rev1_only || Rev1(); }
int64_t Read(const Item& it) { return it.flag ? int64_t(*it.flag) : int64_t(*it.value); }
void Write(const Item& it, int64_t v) {
    if (it.flag) *it.flag = v != 0;
    else *it.value = uint32_t(v);
}

// while on: each setting at the Xbox's value, the player's own kept first (one not kept yet, as after an update that
// holds a new setting, is kept now). True when one was changed
bool Hold() {
    std::lock_guard<std::recursive_mutex> lock(g_saved_lock);
    bool changed = false;
    for (const Item& it : Items()) {
        if (!Applies(it)) continue;
        if (!g_saved.count(it.key)) g_saved[it.key] = Read(it);
        if (Read(it) != int64_t(it.stock)) {
            Write(it, it.stock);
            changed = true;
        }
    }
    return changed;
}

const char* Text(const char* en, const char* de, const char* fr) {
    const uint32_t lang = app::Get().language;
    return lang == 3 ? de : lang == 4 ? fr : en;
}

}  // namespace

bool OriginalHeld(const char* key) {
    if (!g_original) return false;
    for (const Item& it : Items())
        if (Applies(it) && std::strcmp(it.key, key) == 0) return true;
    return false;
}

void SetOriginal(bool on) {
    if (on == g_original) return;
    {
    std::lock_guard<std::recursive_mutex> lock(g_saved_lock);
    if (on) {
        g_saved.clear();
        g_original = true;
        Hold();
        LOGR("original mode: on, %zu settings kept and set as on the Xbox", g_saved.size());
    } else {
        for (const Item& it : Items()) {
            auto found = g_saved.find(it.key);
            if (found != g_saved.end()) Write(it, found->second);
        }
        LOGR("original mode: off, %zu settings back as they were", g_saved.size());
        g_saved.clear();
        g_original = false;
    }
    }
    app::Save();
}

// the settings file was read (after the options and the controls' own reading): the kept values, and the Xbox's
// values held again in case the file was edited by hand
void OriginalLoaded(const void* table) {
    const toml::table& t = *static_cast<const toml::table*>(table);
    std::lock_guard<std::recursive_mutex> lock(g_saved_lock);
    g_saved.clear();
    if (const toml::table* kept = t["saved_before_original"].as_table())
        for (const auto& [key, node] : *kept) {
            if (const auto* b = node.as_boolean()) g_saved[std::string(key.str())] = b->get() ? 1 : 0;
            else if (const auto* i = node.as_integer()) g_saved[std::string(key.str())] = i->get();
        }
    if (g_original) Hold();
    else g_saved.clear();
}

void OriginalSave(void* table) {
    std::lock_guard<std::recursive_mutex> lock(g_saved_lock);
    if (!g_original || g_saved.empty()) return;
    toml::table kept;
    for (const auto& [key, v] : g_saved) {
        bool flag = false;
        for (const Item& it : Items())
            if (key == it.key) flag = it.flag != nullptr;
        if (flag) kept.insert_or_assign(key, v != 0);
        else kept.insert_or_assign(key, v);
    }
    static_cast<toml::table*>(table)->insert_or_assign("saved_before_original", std::move(kept));
}

// each frame (GameInfo::ui): a held setting something else changed goes back to the Xbox's value
void OriginalFrame(double) {
    if (g_original && Hold()) app::Save();
}

// the rows at the top of the F1 pages (MenuPage("Top <page>")): the switch on Display; on each page with held rows,
// while on, a line saying why they are greyed out
void OriginalMenu() {
    const char* note = Text("Original mode is on: greyed settings are as on the Xbox",
                            "Originalmodus ist an: ausgegraute Einstellungen sind wie auf der Xbox",
                            "Mode original activé : réglages grisés comme sur la Xbox");
    if (app::MenuPage("Top Display")) {
        app::Row(Text("Original mode", "Originalmodus", "Mode original"));
        bool on = g_original;
        if (app::Toggle("##original", on)) SetOriginal(on);
        app::Hint(Text("The game as it came on the Xbox: a 4:3 picture at 30 fps, the original HUD, camera, controller "
                       "feel, textures and graphics, and the intro movie (from the next start). Turn it off to get "
                       "your own settings back exactly. Display, sound, language, keys, mouse and network stay as "
                       "you set them; bug fixes stay on.",
                       "Das Spiel wie auf der Xbox: 4:3-Bild mit 30 fps, originales HUD, Kamera, Controller-Gefühl, "
                       "Texturen und Grafik sowie das Intro-Video (ab dem nächsten Start). Beim Ausschalten kommen "
                       "Ihre eigenen Einstellungen genau zurück. Anzeige, Ton, Sprache, Tasten, Maus und Netzwerk "
                       "bleiben, wie Sie sie eingestellt haben; Fehlerbehebungen bleiben aktiv.",
                       "Le jeu tel qu'il était sur Xbox : image 4:3 à 30 i/s, HUD, caméra, sensations de la manette, "
                       "textures et graphismes d'origine, et la vidéo d'intro (au prochain démarrage). Désactivé, vos "
                       "propres réglages reviennent exactement. Affichage, son, langue, touches, souris et réseau "
                       "restent comme vous les avez réglés ; les corrections de bugs restent actives."));
        if (g_original) app::Note(note);
        return;
    }
    if (!g_original) return;
    const bool cheats = Rev1() && app::MenuPage("Top Cheats");  // any 'Mech in missions, Rev 1 only
    if (app::MenuPage("Top Graphics") || app::MenuPage("Top Textures") || app::MenuPage("Top Controls") ||
        app::MenuPage("Top Camera") || app::MenuPage("Top Game") || cheats)
        app::Note(note);
}
#endif

}  // namespace mechassault
