// mechassault-recomp: the join code of the System Link game this PC hosts online (sdk/runtime/xdk/online.h), shown in
// the top right corner on the game's own screens (the lobby, where friends are waiting for it) and gone once the match
// is on. F1 > Network has it too, with a Copy button.
#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <string>

#include <imgui.h>

#include "common/release.h"
#include "kernel/kernel.h"
#include "xdk/online.h"

namespace mechassault {

// a match is on: the network session holds networked objects (each player's 'Mech; src/common/net_rate.cpp)
bool NetMatchOn() {
    const GameRelease& r = Current();
    const uint32_t session = kernel::R32(r.net_session);
    if (!session || kernel::R32(session) != r.net_session_vtable) return false;
    return kernel::R32(session + r.net_holders + 4) > kernel::R32(session + r.net_holders);
}

// GameInfo::ui: each frame inside the ImGui frame
void JoinCodePanel(double) {
    const std::string code = online::HostCode();
    if (code.empty() || kernel::R32(Current().in_play) != 0 || NetMatchOn()) return;
    ImGuiIO& io = ImGui::GetIO();
    ImFont* font = ImGui::GetFont();
    ImDrawList* d = ImGui::GetForegroundDrawList();
    const float em = ImGui::GetFontSize();
    const float label_size = em * 0.8f, code_size = em * 2.0f, tracking = code_size * 0.18f;
    const char* label = "JOIN CODE";
    const ImVec2 lt = font->CalcTextSizeA(label_size, FLT_MAX, 0, label);
    float code_w = 0;
    for (char c : code) {
        const char s[2] = {c, 0};
        code_w += font->CalcTextSizeA(code_size, FLT_MAX, 0, s).x + tracking;
    }
    code_w -= tracking;
    const float pad = em * 0.7f, w = std::max(lt.x, code_w) + pad * 2, h = lt.y + code_size + pad * 2.2f;
    const ImVec2 a(io.DisplaySize.x - w - io.DisplaySize.y * 0.04f, io.DisplaySize.y * 0.04f), b(a.x + w, a.y + h);
    // the menus' look: near black, warm greys, the reticle's red (app/overlay.cpp)
    d->AddRectFilled(a, b, IM_COL32(17, 14, 15, 200), em * 0.25f);
    d->AddRectFilled(a, ImVec2(a.x + em * 0.2f, b.y), IM_COL32(196, 40, 47, 255), em * 0.25f, ImDrawFlags_RoundCornersLeft);
    d->AddText(font, label_size, ImVec2(a.x + pad, a.y + pad), IM_COL32(142, 127, 123, 255), label);
    float x = a.x + pad;
    for (char c : code) {
        const char s[2] = {c, 0};
        d->AddText(font, code_size, ImVec2(x, a.y + pad + lt.y), IM_COL32(236, 230, 226, 255), s);
        x += font->CalcTextSizeA(code_size, FLT_MAX, 0, s).x + tracking;
    }
}

}  // namespace mechassault
