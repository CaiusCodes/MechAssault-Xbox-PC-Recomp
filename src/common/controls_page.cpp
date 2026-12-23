// The F1 menu's Controls and Camera pages: the mouse, a controller's sticks (with a picture of what they do), the keys
// (src/common/keyboard_pad.cpp), and the camera (src/game/camera_view.cpp). Each group has a button back to its defaults.
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <tuple>

#include "common/app_build.h"  // MECHASSAULT_APP
#include "core/input.h"

#ifdef MECHASSAULT_APP
#include <imgui.h>
#include <toml++/toml.hpp>
#include "app/app.h"
#include "app/overlay.h"
#endif

namespace mechassault {
void BindingsMenu();                    // keyboard_pad.cpp
void LoadBindings(const void* table);
extern bool g_mouse_aim, g_mouse_invert_y;  // mouse_aim.cpp
extern uint32_t g_mouse_sensitivity, g_mouse_sensitivity_y;
extern uint32_t g_left_deadzone, g_right_deadzone, g_stick_sensitivity_x, g_stick_sensitivity_y;  // stick_response.cpp
extern uint32_t g_stick_invert_y, g_stick_response;
void ShapeStick(uint32_t percent, float& x, float& y);
extern uint32_t g_button_prompts, g_controller_icons;  // keyboard_pad.cpp
extern uint32_t g_fov_percent;  // src/game/widescreen.cpp
extern uint32_t g_camera_distance, g_camera_height, g_camera_distance_2, g_camera_height_2, g_camera_shake;
extern bool g_first_person, g_shoulder_view;  // src/game/first_person.cpp
extern uint32_t g_view, g_view_2, g_first_person_sway;
extern uint32_t g_shoulder_left, g_shoulder_left_2;  // src/game/camera_view.cpp

namespace {

// the controllers' sticks as the game's polls last read them (lx, ly, rx, ry), and which was moved last
std::mutex g_lock;
struct Sticks {
    bool connected = false;
    float v[4] = {};
} g_sticks[4];
int g_shown = 0;

#ifdef MECHASSAULT_APP
constexpr float kPi = 3.14159265f;

// one stick: the ring of its travel, the dead zone inside it (the game's own is a cross, each axis by itself), a hollow
// dot where the stick is and a filled one where the game takes it to be
void DrawStick(ImDrawList* d, ImVec2 c, float r, const char* name, uint32_t zone, float x, float y, bool on) {
    const ImU32 ring = IM_COL32(255, 255, 255, on ? 90 : 40), dead = IM_COL32(196, 40, 47, on ? 70 : 35);
    const float z = r * float(std::min(zone, 40u)) / 100.0f;
    d->AddCircleFilled(c, r, IM_COL32(255, 255, 255, 12), 48);
    if (zone == 30) {
        const float edge = std::sqrt(std::max(r * r - z * z, 0.0f));
        d->AddRectFilled(ImVec2(c.x - z, c.y - edge), ImVec2(c.x + z, c.y + edge), dead);
        d->AddRectFilled(ImVec2(c.x - edge, c.y - z), ImVec2(c.x - z, c.y + z), dead);
        d->AddRectFilled(ImVec2(c.x + z, c.y - z), ImVec2(c.x + edge, c.y + z), dead);
    } else if (z > 0) {
        d->AddCircleFilled(c, z, dead, 40);
    }
    d->AddCircle(c, r, ring, 48, std::max(1.0f, r * 0.025f));
    d->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), IM_COL32(255, 255, 255, 22));
    d->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), IM_COL32(255, 255, 255, 22));
    float gx = x, gy = y;
    ShapeStick(zone, gx, gy);
    auto place = [&](float px, float py) {
        const float m = std::max(1.0f, std::sqrt(px * px + py * py));  // the corners of a square report stay on the ring
        return ImVec2(c.x + px / m * r, c.y - py / m * r);
    };
    if (on) {
        d->AddCircleFilled(place(gx, gy), r * 0.11f, IM_COL32(236, 74, 60, 255), 20);
        d->AddCircle(place(x, y), r * 0.11f, IM_COL32(236, 230, 226, 220), 20, std::max(1.0f, r * 0.03f));
    }
    const float em = ImGui::GetFontSize();
    char line[64];
    d->AddText(ImVec2(c.x + r + 0.8f * em, c.y - 1.55f * em), ImGui::GetColorU32(ImGuiCol_Text), name);
    std::snprintf(line, sizeof(line), "Stick %3.0f%%", std::min(1.0f, std::sqrt(x * x + y * y)) * 100.0f);
    d->AddText(ImVec2(c.x + r + 0.8f * em, c.y - 0.4f * em), ImGui::GetColorU32(ImGuiCol_TextDisabled), on ? line : "-");
    std::snprintf(line, sizeof(line), "Game %3.0f%%", std::min(1.0f, std::sqrt(gx * gx + gy * gy)) * 100.0f);
    d->AddText(ImVec2(c.x + r + 0.8f * em, c.y + 0.7f * em), ImGui::GetColorU32(ImGuiCol_TextDisabled), on ? line : "");
}

void SticksPicture() {
    Sticks s;
    int port;
    {
        std::lock_guard l(g_lock);
        port = g_shown;
        if (!g_sticks[port].connected)
            for (int i = 0; i < 4; i++)
                if (g_sticks[i].connected) port = i;
        s = g_sticks[port];
    }
    app::Rows(false);
    const float em = ImGui::GetFontSize(), r = 2.3f * em, w = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(std::max(w, 1.0f), 2 * r + 0.9f * em));
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float cy = p.y + r + 0.4f * em;
    DrawStick(d, ImVec2(p.x + r + 0.6f * em, cy), r, "Left stick", g_left_deadzone, s.v[0], s.v[1], s.connected);
    DrawStick(d, ImVec2(p.x + w * 0.5f + r + 0.6f * em, cy), r, "Right stick", g_right_deadzone, s.v[2], s.v[3], s.connected);
    char line[96];
    if (s.connected) std::snprintf(line, sizeof(line), "Controller %d now. Ring: the stick. Red dot: what the game gets.", port + 1);
    else std::snprintf(line, sizeof(line), "Connect a controller to see its sticks here.");
    app::Note(line);
}
#endif

}  // namespace

// each poll, before the keyboard's share: a controller's sticks (or a test script's)
void ControlsPad(int port, const input::Pad& pad) {
    if (port < 0 || port > 3) return;
    std::lock_guard l(g_lock);
    Sticks& s = g_sticks[port];
    s.connected = pad.connected;
    const int16_t raw[4] = {pad.lx, pad.ly, pad.rx, pad.ry};
    for (int i = 0; i < 4; i++) {
        s.v[i] = std::clamp(float(raw[i]) / 32767.0f, -1.0f, 1.0f);
        if (std::fabs(s.v[i]) > 0.5f) g_shown = port;
    }
}

// the settings file's own shapes: the bindings, and files from before a setting was split
void ControlsLoaded(const void* table) {
    LoadBindings(table);
#ifdef MECHASSAULT_APP
    const toml::table& t = *static_cast<const toml::table*>(table);
    // one sensitivity until the second had its own: up and down keep turning as they did
    if (!t.contains("mouse_sensitivity_y")) g_mouse_sensitivity_y = g_mouse_sensitivity;
    g_left_deadzone = std::min(g_left_deadzone, 40u);
    g_right_deadzone = std::min(g_right_deadzone, 40u);
    for (uint32_t* v : {&g_stick_sensitivity_x, &g_stick_sensitivity_y}) *v = std::clamp(*v, 25u, 300u);
    for (uint32_t* v : {&g_camera_distance, &g_camera_distance_2}) *v = std::clamp(*v, 50u, 200u);
    for (uint32_t* v : {&g_camera_height, &g_camera_height_2}) *v = std::clamp(*v, 50u, 150u);
    g_camera_shake = std::min(g_camera_shake, 100u);
    for (uint32_t* v : {&g_view, &g_view_2}) *v = std::min(*v, 2u);
    for (uint32_t* v : {&g_shoulder_left, &g_shoulder_left_2}) *v = std::min(*v, 1u);
    g_first_person_sway = std::min(g_first_person_sway, 100u);
    if (g_stick_invert_y > 2) g_stick_invert_y = 0;
    if (g_stick_response > 1) g_stick_response = 0;
#endif
}

void ControlsPage() {
#ifdef MECHASSAULT_APP
    bool changed = false;
    static const char* const kPrompts[] = {"Automatic", "Keyboard and mouse", "Controller"};
    int pick = int(std::min(g_button_prompts, 2u));
    app::Row("Button prompts");
    if (app::Pick("prompts", pick, kPrompts, 3)) g_button_prompts = uint32_t(pick), app::Save();
    app::Hint("Which buttons the game's menus and messages show. Automatic follows what you used last: the keyboard and "
              "mouse, or a controller.");
    static const char* const kIcons[] = {"Automatic", "Original Xbox", "Xbox", "PlayStation", "Nintendo", "Steam Deck"};
    pick = int(std::min(g_controller_icons, 5u));
    app::Row("Controller icons");
    if (app::Pick("icons", pick, kIcons, 6)) g_controller_icons = uint32_t(pick), app::Save();
    app::Hint("Automatic matches your controller. Original Xbox keeps the game's own icons, with Black and White (your "
              "right and left bumpers).");
    app::Heading("Mouse");
    app::Row("Mouse look");
    changed |= app::Toggle("##aim", g_mouse_aim);
    app::Hint("The mouse turns your 'Mech and looks up and down. The cursor is held while you play.");
    app::Row("Horizontal sensitivity");
    changed |= app::Slider("##sens", g_mouse_sensitivity, 10, 400, "%d%%");
    app::Hint("How far the mouse turns: 100% is 0.05 degrees a count.");
    app::Row("Vertical sensitivity");
    changed |= app::Slider("##sensy", g_mouse_sensitivity_y, 10, 400, "%d%%");
    app::Hint("How far the mouse looks up and down: 100% is 0.05 degrees a count.");
    app::Row("Invert Y");
    changed |= app::Toggle("##invert", g_mouse_invert_y);
    app::Hint("Mouse up looks down.");
    app::Row("Mouse defaults");
    if (app::Button("##mousereset", "Restore")) {
        g_mouse_aim = true;
        g_mouse_sensitivity = g_mouse_sensitivity_y = 100;
        g_mouse_invert_y = false;
        changed = true;
    }
    app::Hint("The mouse settings above back to their defaults. Your keys stay.");

    app::Heading("Controller");
    app::Row("Horizontal sensitivity");
    changed |= app::Slider("##padx", g_stick_sensitivity_x, 25, 300, "%d%%");
    app::Hint("How fast the right stick turns your 'Mech's torso. 100% is the original. Menus are not affected.");
    app::Row("Vertical sensitivity");
    changed |= app::Slider("##pady", g_stick_sensitivity_y, 25, 300, "%d%%");
    app::Hint("How fast the right stick looks up and down. 100% is the original.");
    app::Row("Invert Y");
    const char* kInvert[] = {"As in your profile", "Off", "On"};
    int invert = int(std::min(g_stick_invert_y, 2u));
    if (app::Pick("##padinvert", invert, kInvert, 3)) {
        g_stick_invert_y = uint32_t(invert);
        changed = true;
    }
    app::Hint("On: stick up looks down. As in your profile follows the game's own Invert Y Axis, in its Controller "
              "Options.");
    app::Row("Response");
    const char* kResponse[] = {"Original", "Linear"};
    int response = int(std::min(g_stick_response, 1u));
    if (app::Pick("##response", response, kResponse, 2)) {
        g_stick_response = uint32_t(response);
        changed = true;
    }
    app::Hint("Original turns slowly near the middle for fine aim and quickly at the edge. Linear turns in proportion "
              "to the stick all the way.");
    app::Row("Left stick dead zone");
    changed |= app::Slider("##leftzone", g_left_deadzone, 0, 40, g_left_deadzone == 30 ? "Original" : "%d%%");
    app::Hint("How far the left stick moves before your 'Mech does. 30% is the original. Lower reacts sooner; raise it "
              "if a worn stick walks by itself.");
    app::Row("Right stick dead zone");
    changed |= app::Slider("##rightzone", g_right_deadzone, 0, 40, g_right_deadzone == 30 ? "Original" : "%d%%");
    app::Hint("How far the right stick moves before the view does. 30% is the original. Lower gives finer aim; raise it "
              "if a worn stick turns by itself.");
    SticksPicture();
    app::Row("Controller defaults");
    if (app::Button("##padreset", "Restore")) {
        g_stick_sensitivity_x = g_stick_sensitivity_y = 100;
        g_stick_invert_y = g_stick_response = 0;
        g_left_deadzone = g_right_deadzone = 30;
        changed = true;
    }
    app::Hint("The controller settings above back to the original feel.");
    if (changed) app::Save();
    BindingsMenu();
#endif
}

void CameraPage() {
#ifdef MECHASSAULT_APP
    bool changed = false;
    app::Row("Field of view");
    changed |= app::Slider("##fov", g_fov_percent, 80, 130, "%d%%");
    app::Hint("Of the game's own view, for every camera including cutscenes; 100% is the original.");
    app::Row("Camera distance");
    changed |= app::Slider("##distance", g_camera_distance, 50, 200, "%d%%");
    app::Hint("How far behind your 'Mech the camera follows; 100% is the original. Aiming, walls and the field of view "
              "work as before. Cutscenes and menus keep theirs.");
    app::Row("Camera height");
    changed |= app::Slider("##height", g_camera_height, 50, 150, "%d%%");
    app::Hint("How high above your 'Mech the camera looks from; 100% is the original.");
    app::Row("Camera shake");
    uint32_t shake = (std::min(g_camera_shake, 100u) + 12) / 25;
    char percent[16];
    if (shake) std::snprintf(percent, sizeof(percent), "%u%%%%", shake * 25);
    else std::snprintf(percent, sizeof(percent), "Off");
    if (app::Slider("##shake", shake, 0, 4, percent)) {
        g_camera_shake = shake * 25;
        changed = true;
    }
    app::Hint("How much explosions, heavy footsteps, landings and falling buildings shake the view; 100% is the "
              "original. Your 'Mech's own walk and the vibration are not changed.");
    // turning a view on shows it, turning it off leaves it
    app::Heading("Views");
    auto offer = [&](const char* id, bool& offered, uint32_t view) {
        if (!app::Toggle(id, offered)) return;
        changed = true;
        if (offered) g_view = view;
        else
            for (uint32_t* v : {&g_view, &g_view_2})
                if (*v == view) *v = 0;
    };
    app::Row("Over the shoulder");
    offer("##shoulder", g_shoulder_view, 2);
    app::Hint("Adds a view from close behind your 'Mech, beside its head. In play, V or D-pad up on a controller goes "
              "through the views that are on; C, or D-pad left and right, picks the shoulder. Shots go where the "
              "crosshair is.");
    app::Row("First person");
    offer("##firstperson", g_first_person, 1);
    app::Hint("Adds the view from your 'Mech's cockpit window. In play, V or D-pad up on a controller goes through the "
              "views that are on. Shots go where the crosshair is.");
    // one player's view, of those on, and shoulder
    auto views = [&](const char* id, uint32_t& view, const char* side_id, uint32_t& left, bool second) {
        const char* names[3] = {"Original"};
        uint32_t of[3] = {0};
        int count = 1, pick = 0;
        for (const auto& [on, v, name] : {std::tuple{g_shoulder_view, 2u, "Over the shoulder"}, {g_first_person, 1u, "First person"}}) {
            if (!on) continue;
            if (view == v) pick = count;
            of[count] = v;
            names[count++] = name;
        }
        ImGui::BeginDisabled(count == 1);
        app::Row("View");
        if (app::Pick(id, pick, names, count)) view = of[pick], changed = true;
        app::Hint(second ? "Split screen: the second player's view. D-pad up on their controller changes it."
                         : "Your view now. V and D-pad up change this same choice, and it is kept for the next game.");
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!g_shoulder_view);
        static const char* const kSides[] = {"Right", "Left"};
        int side = int(std::min(left, 1u));
        app::Row("Shoulder");
        if (app::Pick(side_id, side, kSides, 2)) left = uint32_t(side), changed = true;
        app::Hint("The side the over-the-shoulder view looks from.");
        ImGui::EndDisabled();
    };
    views("view1", g_view, "side1", g_shoulder_left, false);
    ImGui::BeginDisabled(!g_first_person);
    app::Row("Walking sway");
    changed |= app::Slider("##sway", g_first_person_sway, 0, 100, "%d%%");
    app::Hint("How much the first-person view moves with your 'Mech's steps; 100% is the head's own movement, 0% holds it "
              "still.");
    ImGui::EndDisabled();
    app::Heading("Second player, split screen");
    app::Row("Camera distance");
    changed |= app::Slider("##distance2", g_camera_distance_2, 50, 200, "%d%%");
    app::Hint("The second player's camera distance.");
    app::Row("Camera height");
    changed |= app::Slider("##height2", g_camera_height_2, 50, 150, "%d%%");
    app::Hint("The second player's camera height.");
    views("view2", g_view_2, "side2", g_shoulder_left_2, true);
    app::Heading("");
    app::Row("Camera defaults");
    if (app::Button("##camreset", "Restore")) {
        g_fov_percent = g_camera_distance = g_camera_height = g_camera_distance_2 = g_camera_height_2 = 100;
        g_camera_shake = 100;
        g_first_person = g_shoulder_view = false;
        g_view = g_view_2 = g_shoulder_left = g_shoulder_left_2 = 0;
        g_first_person_sway = 50;
        changed = true;
    }
    app::Hint("Everything on this page back to the original.");
    if (changed) app::Save();
#endif
}

}  // namespace mechassault
