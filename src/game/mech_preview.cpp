// mechassault-recomp patch: Select 'Mech's movie panel shows the picked 'Mech in 3D when the disc has no profile
// movie for it (the Hackman, Owens, Kit Fox, Mad Dog, Bowman and Ymir; src/game/any_mech.cpp).
//
// The game has its own menu component for this, MAComponent3D ("3D Model Component", vtable 0x318250, unused by the
// menus and marked "Not yet fully functional"): a scene (0x4CE60) holding a .NODE model loaded through the resource
// manager (0x108420) and a camera (0x4CA40), drawn into the component's rectangle (0xB8320). The panel's draw (0xACBF0,
// the barrel sprite's) does the same here, with the models from the player's own GRI_Colosseum.mgf, which holds all 21
// 'Mechs in their multiplayer skins, walking (their own walk animation) on the spot. Nothing of the game's ships: if
// the archive or a model can't be had, the panel keeps the card drawn on the PC (src/game/mech_cards.cpp). Only the
// campaign's Select 'Mech has this panel (Menus\MechSelect); multiplayer staging shows the 'Mech's name only.
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include "core/log.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/d3d8.h"

namespace {

constexpr uint32_t kGame = 0xD4B80;          // the game singleton, no arguments
constexpr uint32_t kNew = 0x1E020;           // operator new(size), cdecl
constexpr uint32_t kDelete = 0x1E060;        // operator delete(p), cdecl
constexpr uint32_t kRenderer = 0xCE460;      // game: the renderer
constexpr uint32_t kColosseum = 0x3084B4;    // "d:\GRI_Colosseum.mgf"
constexpr uint32_t kLoadNode = 0x108420;     // resources (game + 0x64): (name) -> node
constexpr uint32_t kSceneCtor = 0x4CE60;     // scene (0x3C bytes): (renderer)
constexpr uint32_t kSceneDtor = 0x4D1E0;
constexpr uint32_t kSceneOk = 0x4D460;
constexpr uint32_t kSceneAdd = 0x4CA70;      // (node, 1, 1)
constexpr uint32_t kSceneCamera = 0x4CA40;   // (&camera)
constexpr uint32_t kSceneRender = 0x4CC40;
constexpr uint32_t kProfile = 0xBEA00;       // barrel: the picked item's profile number
constexpr uint32_t kAnimNode = 0x30C028;     // vtable of an ANIMNODE (a .node file with a skeleton and animations)

uint32_t F(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

float F32(uint32_t va) {
    const uint32_t u = kernel::R32(va);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

constexpr float kNearPlane = 1.0f;  // metres: the preview camera's near clip (issue #14)

uint32_t Call(X86Context& ctx, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    const uint32_t ecx = ctx.ecx;
    ctx.ecx = self;
    const uint32_t r = kernel::CallGuest(ctx, fn, args);
    ctx.ecx = ecx;
    return r;
}

uint32_t VCall(X86Context& ctx, uint32_t self, uint32_t offset, std::initializer_list<uint32_t> args) {
    return Call(ctx, self, kernel::R32(kernel::R32(self) + offset), args);
}

// the six 'Mechs: the model (multiplayer skin 1) and how tall it stands, for the camera's framing (metres, by eye)
struct Mech {
    int profile;
    const char* node;
    float height;
};
constexpr Mech kMechs[] = {
    {1, "\\Models\\Mechs\\Light\\Hackman\\hackman_low_MP01.node", 10.0f},
    {2, "\\Models\\Mechs\\Light\\Owens\\owens_low_MP01.node", 9.0f},
    {3, "\\Models\\Mechs\\Light\\KitFox\\kitfox_low_MP01.node", 9.5f},
    {7, "\\Models\\Mechs\\Medium\\MadDog\\maddog_low_MP01.node", 10.0f},
    {11, "\\Models\\Mechs\\Heavy\\Bowman\\bowman_low_MP01.node", 12.5f},
    {20, "\\Models\\Mechs\\Assault\\Ymir\\ymir_low_MP01.node", 17.0f},
};

const Mech* Find(int profile) {
    for (const Mech& m : kMechs)
        if (m.profile == profile) return &m;
    return nullptr;
}

const char* Node(int profile) {
    const Mech* m = Find(profile);
    return m ? m->node : nullptr;
}

std::string Text(uint32_t va) {
    std::string s;
    if (!va || !mem::IsCommitted(va)) return s;
    for (uint32_t i = 0; i < 260; i++) {
        const char c = char(kernel::G<uint8_t>(va + i));
        if (!c) break;
        s += c;
    }
    return s;
}

struct Preview {
    bool mounted = false, failed = false, caching = false;
    std::chrono::steady_clock::time_point cache_start;
    int profile = 0;
    uint32_t scene = 0, node = 0, camera = 0;
    uint32_t names[21] = {};  // guest copies of the node names (the resource manager may keep them)
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};
Preview g;

void Release(X86Context& ctx) {
    if (g.node) VCall(ctx, g.node, 0x10, {});
    if (g.camera) VCall(ctx, g.camera, 0x10, {});
    if (g.scene) {
        Call(ctx, g.scene, kSceneDtor, {});
        kernel::CallGuest(ctx, kDelete, {g.scene});
    }
    g.scene = g.node = g.camera = 0;
    g.profile = 0;
}

bool Build(X86Context& ctx, int profile, uint32_t rect) {
    using clock = std::chrono::steady_clock;
    const char* name = Node(profile);
    if (!name) return false;
    if (!g.mounted) {
        // the archive is copied to the Z: cache (expanded) in the background the first time; until then, the card
        const uint32_t game = kernel::CallGuest(ctx, kGame, {});
        const uint32_t cache = kernel::R32(game + 0x20), files = kernel::R32(game + 0x24);
        if (!cache || !files) return false;
        if (!g.caching) {
            Call(ctx, cache, 0x22FC0, {kColosseum, 0, 0});
            g.caching = true;
            g.cache_start = clock::now();
        }
        if (!(Call(ctx, cache, 0x22BA0, {kColosseum}) & 0xFF)) return false;
        const uint32_t cached = Call(ctx, cache, 0x22B10, {kColosseum});
        Call(ctx, files, 0x22300, {cached});
        g.mounted = true;
        LOGR("mechassault: 3D 'Mech preview: mounted GRI_Colosseum (%s) %.0f ms after asking", Text(cached).c_str(),
             std::chrono::duration<double, std::milli>(clock::now() - g.cache_start).count());
    }
    const uint32_t game = kernel::CallGuest(ctx, kGame, {});
    uint32_t& str = g.names[profile];
    if (!str) {
        const size_t n = std::strlen(name) + 1;
        str = kernel::CallGuest(ctx, kNew, {uint32_t(n)});
        if (!str) return false;
        for (size_t i = 0; i < n; i++) kernel::G<uint8_t>(str + uint32_t(i)) = uint8_t(name[i]);
    }
    const uint32_t node = Call(ctx, game + 0x64, kLoadNode, {str});
    if (!node) {
        LOGR("mechassault: 3D 'Mech preview: no %s in GRI_Colosseum, the card stays", name);
        return false;
    }
    const uint32_t mem = kernel::CallGuest(ctx, kNew, {0x3C});
    const uint32_t renderer = Call(ctx, game, kRenderer, {});
    const uint32_t scene = Call(ctx, mem, kSceneCtor, {renderer});
    g.scene = scene;
    g.node = node;
    g.profile = profile;
    if (!(Call(ctx, scene, kSceneOk, {}) & 0xFF)) return false;  // Release takes what was made
    Call(ctx, scene, 0x4CB60, {0});
    Call(ctx, scene, 0x4CAF0, {0});
    // scratch on the guest stack
    const uint32_t esp = ctx.esp;
    ctx.esp = (ctx.esp - 0x100) & ~0xFu;
    const uint32_t v = ctx.esp, out = ctx.esp + 0x40;
    auto vec = [&](float x, float y, float z) {
        kernel::W32(v, F(x));
        kernel::W32(v + 4, F(y));
        kernel::W32(v + 8, F(z));
        return v;
    };
    VCall(ctx, node, 0x30, {vec(0, 0, 0)});
    Call(ctx, scene, kSceneAdd, {node, 1, 1});
    // the model's own animations (ANIMNODE +0x160, vtable 0x30BFD8): +0x04 finds one by name ("walk" in every
    // 'Mech's .node), +0x0C plays it (number, 1, 1) as the game does
    if (kernel::R32(node) == kAnimNode) {
        static uint32_t walk = 0;
        if (!walk && (walk = kernel::CallGuest(ctx, kNew, {8})) != 0) std::memcpy(kernel::HostPtr(walk), "walk", 5);
        const uint32_t anim = node + 0x160;
        const uint32_t n = walk ? VCall(ctx, anim, 0x04, {walk}) : 0;
        if (n) VCall(ctx, anim, 0x0C, {n, F(1.0f), F(1.0f)});  // it loops (loop_count -1), in place
    }
    kernel::W32(out, 0);
    Call(ctx, scene, kSceneCamera, {out});
    const uint32_t cam = kernel::R32(out);
    g.camera = cam;
    if (cam) {
        Call(ctx, cam, 0x57C20, {rect});
        // 0x57C10 hands near, far, field of view and "orthographic" to the camera's lens (cam +0x168, vtable 0x30A240,
        // setter 0x3A680), which keeps them at +0x80, +0x84 and +0x88 and rebuilds its projection (0x3A400; see
        // src/game/widescreen.cpp). The near plane was 0 here (issue #14): D3DX's perspective then gives every point the
        // same depth (z / w = 1), so which of the model's faces showed was left to rounding and draw order, and some
        // GPUs (a GTX 1080 Ti) showed the 'Mech inside out. 1 m is the lens's own default; the camera stays 14 m away.
        Call(ctx, cam, 0x57C10, {F(kNearPlane), F(200.0f), F(64.0f), 0});
        static bool logged = false;
        if (const uint32_t lens = kernel::R32(cam + 0x168); lens && !logged) {
            logged = true;
            LOGR("mechassault: 3D 'Mech preview: camera near %.2f far %.0f field of view %.0f", F32(lens + 0x80),
                 F32(lens + 0x84), F32(lens + 0x88));
        }
        VCall(ctx, cam, 0x30, {vec(0, 4, -14)});
        Call(ctx, cam, 0x57D10, {vec(0, 4, 0)});
        Call(ctx, cam, 0x4D580, {1, 1});
        kernel::G<uint8_t>(cam + 0x16C) = 1;
        Call(ctx, scene, kSceneAdd, {cam, 1, 1});
    }
    ctx.esp = esp;
    return cam != 0;
}

}  // namespace

namespace mechassault {
bool PreviewOn() { return !g.failed; }
}  // namespace mechassault

// the panel's draw (0xACBF0, esi the panel; +0x58 its rectangle, +0x98 its sprite file, +0xC4 the barrel), after its
// picture drew: the 'Mech in 3D over it
void MechAssaultPreviewDraw(X86Context& ctx, uint8_t*) {
    const uint32_t panel = ctx.esi, barrel = kernel::R32(panel + 0xC4);
    if (!barrel || g.failed) return;
    const uint32_t file = kernel::R32(panel + 0x98);
    if (!file || !mem::IsCommitted(file)) return;
    std::string path;
    for (uint32_t i = 0; i < 260; i++) {
        const char c = char(kernel::G<uint8_t>(file + i));
        if (!c) break;
        path += char(std::tolower(static_cast<unsigned char>(c)));
    }
    if (path.find("mech_profile") == std::string::npos) return;
    const int profile = int(Call(ctx, barrel, kProfile, {}));
    const Mech* mech = Find(profile);
    if (!mech) {
        if (g.scene) Release(ctx);  // a 'Mech with its movie: the last model goes
        return;
    }
    if (g.profile != profile) {
        Release(ctx);
        if (!g.mounted && !Build(ctx, profile, panel + 0x58)) return;  // still caching
        if (g.profile != profile && !Build(ctx, profile, panel + 0x58)) {
            Release(ctx);
            g.failed = true;
            return;
        }
    }
    // the camera circles the 'Mech, once in 20 seconds; the lights go round with it (a key light from its upper left,
    // a cool rim light from behind on the right), so the side shown is always lit
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g.start).count();
    const float a = float(t * 2.0 * 3.14159265358979 / 20.0);
    const float look_y = mech->height * 0.47f, eye_y = mech->height * 0.62f, dist = mech->height * 1.75f;
    const float cx = dist * std::sin(a), cz = -dist * std::cos(a);
    const float fx = -std::sin(a), fz = std::cos(a);  // the way the camera looks, flat
    const float rx = std::cos(a), rz = std::sin(a);   // its right
    const uint32_t esp = ctx.esp;
    ctx.esp = (ctx.esp - 0x100) & ~0xFu;
    const uint32_t v = ctx.esp;
    Call(ctx, g.camera, 0x57C20, {panel + 0x58});
    kernel::W32(v, F(cx));
    kernel::W32(v + 4, F(eye_y));
    kernel::W32(v + 8, F(cz));
    VCall(ctx, g.camera, 0x30, {v});
    kernel::W32(v, F(0));
    kernel::W32(v + 4, F(look_y));
    kernel::W32(v + 8, F(0));
    Call(ctx, g.camera, 0x57D10, {v});
    ctx.esp = esp;
    auto norm = [](float x, float y, float z, float (&o)[3]) {
        const float l = std::sqrt(x * x + y * y + z * z);
        o[0] = x / l, o[1] = y / l, o[2] = z / l;
    };
    d3d::PanelLight lights[2] = {{{1.0f, 0.96f, 0.88f}, {}}, {{0.30f, 0.38f, 0.50f}, {}}};
    norm(fx * 0.8f + rx * 0.6f, -0.7f, fz * 0.8f + rz * 0.6f, lights[0].direction);
    norm(-fx * 0.9f - rx * 0.5f, -0.2f, -fz * 0.9f - rz * 0.5f, lights[1].direction);
    const uint32_t renderer = Call(ctx, kernel::CallGuest(ctx, kGame, {}), kRenderer, {});
    const uint32_t menus_view = kernel::R32(renderer + 0x70);  // the renderer's view: the camera's takes its place
    d3d::BeginPanelScene(lights, 2, 0xFF303034);
    VCall(ctx, renderer, 0x54, {2, 0, F(1.0f), 0});  // clear the depth buffer
    Call(ctx, g.scene, 0x4CAA0, {0});
    Call(ctx, g.scene, kSceneRender, {});
    d3d::EndPanelScene();
    if (menus_view) VCall(ctx, renderer, 0x90, {menus_view});  // the menus' view again (its viewport)
}

// the panel goes away (0xACBC0, ecx the panel)
void MechAssaultPreviewEnd(X86Context& ctx, uint8_t*) {
    Release(ctx);
}
