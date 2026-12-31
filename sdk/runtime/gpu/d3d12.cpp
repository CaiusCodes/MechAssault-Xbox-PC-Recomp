// The title's Direct3D 8 calls drawn with Direct3D 12
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>  // breakdown-recomp patch: shaders compiled ahead
#include <cmath>
#include <cstdio>
#include <cstdlib>  // breakdown-recomp patch: getenv
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>  // breakdown-recomp patch: XBE_SHADER_SOURCES
#include <mutex>
#include <optional>
#include <thread>  // breakdown-recomp patch: shaders compiled ahead
#include <unordered_map>
#include <unordered_set>

#include <imgui.h>
#include <backends/imgui_impl_dx12.h>
#ifdef _WIN32
#include <backends/imgui_impl_win32.h>
#else
// breakdown-recomp patch (native Linux build): the SDL3 window, vkd3d-proton's own swap chain on a Vulkan surface of it
#include <SDL3/SDL_vulkan.h>
#include <backends/imgui_impl_sdl3.h>
#endif

#include "app/overlay.h"  // breakdown-recomp patch
#include "app/app.h"
#include "core/diag.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/ext.h"
#include "gpu/shaders.h"
#include "gpu/texture.h"
#include "gpu/texturedumper.h"
#include "gpu/prompts.h"  // mechassault-recomp patch
#include "gpu/smaa_hlsl.h"  // mechassault-recomp patch: SMAA (sdk/third_party/smaa)
#include "gpu/vertex.h"
#include "kernel/memory.h"
#include "../../third_party/smaa/AreaTex.h"
#include "../../third_party/smaa/SearchTex.h"
#include "gpu/widescreen.h"  // breakdown-recomp patch
#include "kernel/kernel.h"

using Microsoft::WRL::ComPtr;

#ifndef _WIN32
// breakdown-recomp patch (native Linux build): no DXGI on Linux. vkd3d-proton makes its swap chain itself
// (IDXGIVkSwapChain, from the command queue's IDXGIVkSwapChainFactory) on a Vulkan surface this factory makes of the
// SDL window, on the Vulkan instance vkd3d-proton made. LinuxSwapChain gives it the IDXGISwapChain3 calls the backend
// makes.
namespace {
class SdlSurfaceFactory final : public IDXGIVkSurfaceFactory {
public:
    explicit SdlSurfaceFactory(SDL_Window* w) : w_(w) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (IsEqualGUID(iid, __uuidof(IUnknown)) || IsEqualGUID(iid, __uuidof(IDXGIVkSurfaceFactory))) {
            AddRef();
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs_;
        if (!n) delete this;
        return n;
    }
    VkResult STDMETHODCALLTYPE CreateSurface(VkInstance instance, VkPhysicalDevice, VkSurfaceKHR* surface) override {
        if (SDL_Vulkan_CreateSurface(w_, instance, nullptr, surface)) return VK_SUCCESS;
        LOGE("d3d12: no Vulkan surface for the window: %s", SDL_GetError());
        return VK_ERROR_INITIALIZATION_FAILED;
    }

private:
    SDL_Window* w_;
    std::atomic<ULONG> refs_{1};
};

class LinuxSwapChain {
public:
    bool Create(ID3D12CommandQueue* queue, SDL_Window* window, UINT w, UINT h, UINT count) {
        ComPtr<IDXGIVkSwapChainFactory> factory;
        if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&factory)))) {
            LOGE("d3d12: vkd3d-proton's queue has no swap chain factory");
            return false;
        }
        surfaces_.Attach(new SdlSurfaceFactory(window));
        desc_ = {};
        desc_.Width = w;
        desc_.Height = h;
        desc_.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc_.SampleDesc.Count = 1;
        desc_.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc_.BufferCount = count;
        desc_.Scaling = DXGI_SCALING_STRETCH;
        desc_.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc_.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        HRESULT hr = factory->CreateSwapChain(surfaces_.Get(), &desc_, &chain_);
        if (FAILED(hr)) LOGE("d3d12: vkd3d-proton made no swap chain (%08X)", unsigned(hr));
        return SUCCEEDED(hr);
    }
    HRESULT GetBuffer(UINT i, REFIID iid, void** out) { return chain_->GetImage(i, iid, out); }
    UINT GetCurrentBackBufferIndex() { return chain_->GetImageIndex(); }
    HRESULT Present(UINT sync, UINT flags) { return chain_->Present(sync, flags, nullptr); }
    HRESULT ResizeBuffers(UINT count, UINT w, UINT h, DXGI_FORMAT format, UINT flags) {
        desc_.BufferCount = count;
        desc_.Width = w;
        desc_.Height = h;
        desc_.Format = format;
        desc_.Flags = flags;
        return chain_->ChangeProperties(&desc_, nullptr, nullptr);
    }

private:
    ComPtr<IDXGIVkSurfaceFactory> surfaces_;
    ComPtr<IDXGIVkSwapChain> chain_;
    DXGI_SWAP_CHAIN_DESC1 desc_{};
};

// the game window's drawable size in pixels
void WindowPixels(uint32_t& w, uint32_t& h) {
    int pw = 0, ph = 0;
    if (SDL_Window* win = static_cast<SDL_Window*>(app::Window())) SDL_GetWindowSizeInPixels(win, &pw, &ph);
    w = uint32_t(std::max(pw, 1));
    h = uint32_t(std::max(ph, 1));
}
}  // namespace
#endif

namespace gpu {
// mechassault-recomp patch: the last presented frame's prompt rectangles (gpu/prompts.h)
std::mutex g_prompts_lock;
PromptFrame g_prompts;
PromptFrame Prompts() {
    std::lock_guard l(g_prompts_lock);
    return g_prompts;
}
}  // namespace gpu

namespace gpu {

namespace {

constexpr int kFrames = 3;
constexpr uint64_t kStaleFrames = 8;  // frames a target may go unused and still be read back
constexpr uint64_t kUploadSize = 64ull << 20;
// a draw starting with less than this left in the frame's ring waits for the GPU and starts the ring over
constexpr uint64_t kUploadReserve = 8ull << 20;
constexpr uint32_t kSrvCount = 3 * 32768;
constexpr uint32_t kSamplerCount = 2048;
constexpr uint32_t kRtvCount = 1024;
constexpr uint32_t kDsvCount = 256;
constexpr DXGI_FORMAT kBgra = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr uint32_t kQueries = 8192;  // occlusion queries in flight, several frames of counted draws
constexpr uint32_t kNoQuery = ~0u;

// perf diagnostic: where a frame's time goes, logged once a second with diag::Perf
using PerfClock = std::chrono::steady_clock;
double PerfMs(PerfClock::time_point t) {
    return std::chrono::duration<double, std::milli>(PerfClock::now() - t).count();
}
struct Perf {
    // milliseconds
    double draw = 0;
    double assemble = 0;
    double bind = 0;
    double sig = 0;
    double texup = 0;
    double compile = 0;
    double pso = 0;  // breakdown-recomp patch: CreateGraphicsPipelineState (vkd3d-proton builds a Vulkan pipeline there)
    double clear = 0;
    double copy = 0;
    double present = 0;
    double wait = 0;
    double swap = 0;
    double sync = 0;
    // counts and bytes
    uint64_t draws = 0;
    uint64_t verts = 0;
    uint64_t upload = 0;
    uint64_t overflow = 0;
    uint64_t sigs = 0;
    uint64_t sig_bytes = 0;
    uint64_t texups = 0;
    uint64_t texup_bytes = 0;
    uint64_t newtex = 0;
    uint64_t targets = 0;
    uint64_t rtups = 0;
    uint64_t shrinks = 0;
    uint64_t syncs = 0;
    uint64_t psos = 0;
    uint64_t shaders = 0;
    uint64_t shaders_cached = 0;  // breakdown-recomp patch: loaded from the disk cache
    uint64_t raw = 0;
    uint64_t lates = 0;
    // mechassault-recomp patch (overnight audit, from Breakdown's perf pass): the GPU's own time, from time stamps
    // around each command list
    double gpu = 0;           // ms, frames whose time stamps were read
    uint64_t gpu_frames = 0;  // those frames
    double gpu_max = 0;       // the longest of them
    uint64_t barriers = 0;    // resource transitions recorded
    uint64_t rt_binds = 0;    // render target changes (BindTargets that set new ones)
    // the GPU's start of a command list after its ExecuteCommandLists: how long a list waited in the queue (behind
    // the last present, another process, a power state change); Windows only
    double queued = 0, queued_max = 0;
    uint64_t queued_n = 0;
};
Perf g_perf;
struct PerfScope {
    double& acc;
    bool on = diag::Perf();
    PerfClock::time_point t = on ? PerfClock::now() : PerfClock::time_point{};
    ~PerfScope() {
        if (on) acc += PerfMs(t);
    }
};

std::mutex g_capture_to_lock;
std::filesystem::path g_capture_to;  // CaptureFrameTo's folder, empty when none is due

// F3 captures only with diag::CaptureDir set; an F8 bug mark's capture always
bool CaptureOn() {
    {
        std::lock_guard l(g_capture_to_lock);
        if (!g_capture_to.empty()) return true;
    }
    if (diag::CaptureDir().empty()) LOG_FIRST(1, "capture: set XBE_CAPTURE_DIR");
    return !diag::CaptureDir().empty();
}

// mechassault-recomp patch (j, 2026-12-30): what the frames drew, for a fault no one can reproduce (fire and explosions
// gone for a LAN host with 7 bots): blended draws by kind and draws the renderer could not make, summed for the log
// every 30 seconds, so the log shows when effects stopped being drawn and whether the game or the renderer stopped
struct FxCounts {
    uint64_t frames = 0, draws = 0, added = 0, blended = 0, dropped = 0;
    uint64_t dropped_by[6] = {};  // assemble, targets, textures, shaders, pipeline, extension targets
    uint32_t added_max = 0, added_frame = 0;
};
FxCounts g_fx;
const char* const kDropNames[6] = {"geometry", "targets", "textures", "shaders", "pipeline", "targets after extension"};

const char* kBlitHlsl = R"(
cbuffer B : register(b1) { float4 uvrect; float4 opts; };
Texture2D img : register(t0);
Texture2D lut : register(t1);
SamplerState ls : register(s0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uvrect.xy + t * uvrect.zw;
    return o;
}
float4 psmain(O i) : SV_Target {
    float4 c = 0;
    int n = max((int)opts.z, 1);
    float2 px = fwidth(i.uv);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) c += img.SampleLevel(ls, i.uv + px * ((float2(x, y) + 0.5) / n - 0.5), 0);
    c /= n * n;
    c.rgb *= opts.w;
    if (opts.x > 0) c.rgb = float3(lut.Sample(ps, float2(c.r, 0.5)).r, lut.Sample(ps, float2(c.g, 0.5)).g, lut.Sample(ps, float2(c.b, 0.5)).b);
    return float4(c.rgb, opts.y > 0 ? c.a : 1);
}
)";

// breakdown-recomp patch: post-process anti-aliasing on the finished frame, at the render scale, before it is scaled
// to the window: FXAA's method (Lottes): a luma contrast test, the edge's direction, a search along it for its ends,
// and a blend across it by where the pixel sits on the edge, plus a little sub-pixel smoothing
const char* kFxaaHlsl = R"(
cbuffer B : register(b1) { float4 p0; float4 p1; };
Texture2D img : register(t0);
SamplerState ls : register(s0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = t;
    return o;
}
float L(float2 uv) { return dot(img.SampleLevel(ls, uv, 0).rgb, float3(0.299, 0.587, 0.114)); }
float4 psmain(O i) : SV_Target {
    float2 r = p0.xy, uv = i.uv;
    float4 cm = img.SampleLevel(ls, uv, 0);
    float m = dot(cm.rgb, float3(0.299, 0.587, 0.114));
    float n = L(uv + float2(0, -r.y)), s = L(uv + float2(0, r.y));
    float w = L(uv + float2(-r.x, 0)), e = L(uv + float2(r.x, 0));
    float hi = max(m, max(max(n, s), max(w, e))), lo = min(m, min(min(n, s), min(w, e)));
    float range = hi - lo;
    if (range < max(0.0312, hi * 0.125)) return cm;
    float nw = L(uv - r), se = L(uv + r), ne = L(uv + float2(r.x, -r.y)), sw = L(uv + float2(-r.x, r.y));
    float eh = abs(nw + sw - 2 * w) + 2 * abs(n + s - 2 * m) + abs(ne + se - 2 * e);
    float ev = abs(nw + ne - 2 * n) + 2 * abs(w + e - 2 * m) + abs(sw + se - 2 * s);
    bool horz = eh >= ev;
    float l1 = horz ? n : w, l2 = horz ? s : e;
    float g1 = l1 - m, g2 = l2 - m;
    bool first = abs(g1) >= abs(g2);
    float grad = 0.25 * max(abs(g1), abs(g2));
    float stp = horz ? r.y : r.x;
    float avg = 0.5 * ((first ? l1 : l2) + m);
    if (first) stp = -stp;
    float2 cur = uv;
    if (horz) cur.y += stp * 0.5; else cur.x += stp * 0.5;
    float2 off = horz ? float2(r.x, 0) : float2(0, r.y);
    float2 u1 = cur - off, u2 = cur + off;
    float e1 = L(u1) - avg, e2 = L(u2) - avg;
    bool d1 = abs(e1) >= grad, d2 = abs(e2) >= grad;
    static const float kSteps[10] = {1, 1, 1, 1, 1.5, 2, 2, 2, 4, 8};
    [loop] for (int k = 0; k < 10 && !(d1 && d2); k++) {
        if (!d1) { u1 -= off * kSteps[k]; e1 = L(u1) - avg; d1 = abs(e1) >= grad; }
        if (!d2) { u2 += off * kSteps[k]; e2 = L(u2) - avg; d2 = abs(e2) >= grad; }
    }
    float a = horz ? uv.x - u1.x : uv.y - u1.y;
    float b = horz ? u2.x - uv.x : u2.y - uv.y;
    bool nearer1 = a < b;
    float edge = 0.5 - min(a, b) / (a + b);
    bool ok = ((nearer1 ? e1 : e2) < 0) != (m < avg);
    float blend = ok ? edge : 0;
    float mean = (2 * (n + s + w + e) + nw + ne + sw + se) / 12;
    float sub = saturate(abs(mean - m) / range);
    sub = (-2 * sub + 3) * sub * sub;
    blend = max(blend, sub * sub * 0.75);
    if (horz) uv.y += blend * stp; else uv.x += blend * stp;
    return float4(img.SampleLevel(ls, uv, 0).rgb, cm.a);
}
)";

// mechassault-recomp patch: FSR 1 upscaling when the frame is smaller than the picture on screen. This is an own
// HLSL implementation of AMD FidelityFX Super Resolution 1's published algorithm, not AMD's ffx_fsr1.h: EASU, the
// edge-adaptive upscale (12 taps around the output pixel; the luma gradients of the four nearest texels give an edge
// direction and how strongly it is an edge; a Lanczos-like kernel, approximated by polynomials, is stretched along
// the edge and narrowed across it; the result is clamped to the four nearest texels against ringing), then RCAS, the
// robust contrast-adaptive sharpening (a cross of five texels; the sharpening lobe is limited so no channel leaves
// the neighbours' range, and lowered on noise). p0: input width, height, output width, height.
const char* kEasuHlsl = R"(
cbuffer B : register(b1) { float4 p0; float4 p1; };
Texture2D img : register(t0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = t;
    return o;
}
float3 T(int2 p) { return img.Load(int3(clamp(p, int2(0, 0), int2(p0.xy) - 1), 0)).rgb; }
float Luma(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }
void Set(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {
    float dc = lD - lC, cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = lenX > 0 ? 1 / lenX : 0;
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = saturate(abs(dirX) * lenX);
    len += lenX * lenX * w;
    float ec = lE - lC, ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = lenY > 0 ? 1 / lenY : 0;
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = saturate(abs(dirY) * lenY);
    len += lenY * lenY * w;
}
void Tap(inout float3 ac, inout float aw, float2 off, float2 dir, float2 len2, float lob, float clp, float3 c) {
    float2 v = float2(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x) * len2;
    float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wB = 0.4 * d2 - 1, wA = lob * d2 - 1;
    wB *= wB;
    wA *= wA;
    wB = 1.5625 * wB - 0.5625;
    float w = wB * wA;
    ac += c * w;
    aw += w;
}
float4 psmain(O i) : SV_Target {
    float2 pp = i.p.xy * (p0.xy / p0.zw) - 0.5;
    float2 fp = floor(pp);
    pp -= fp;
    int2 f0 = int2(fp);
    float3 b = T(f0 + int2(0, -1)), c = T(f0 + int2(1, -1));
    float3 e = T(f0 + int2(-1, 0)), f = T(f0), g = T(f0 + int2(1, 0)), h = T(f0 + int2(2, 0));
    float3 ii = T(f0 + int2(-1, 1)), j = T(f0 + int2(0, 1)), k = T(f0 + int2(1, 1)), l = T(f0 + int2(2, 1));
    float3 n = T(f0 + int2(0, 2)), o = T(f0 + int2(1, 2));
    float bL = Luma(b), cL = Luma(c), eL = Luma(e), fL = Luma(f), gL = Luma(g), hL = Luma(h);
    float iL = Luma(ii), jL = Luma(j), kL = Luma(k), lL = Luma(l), nL = Luma(n), oL = Luma(o);
    float2 dir = 0;
    float len = 0;
    Set(dir, len, (1 - pp.x) * (1 - pp.y), bL, eL, fL, gL, jL);
    Set(dir, len, pp.x * (1 - pp.y), cL, fL, gL, hL, kL);
    Set(dir, len, (1 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    Set(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);
    float dirR = dir.x * dir.x + dir.y * dir.y;
    bool zro = dirR < 1.0 / 32768.0;
    dirR = zro ? 1 : rsqrt(dirR);
    dir.x = zro ? 1 : dir.x;
    dir *= dirR;
    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    float2 len2 = float2(1 + (stretch - 1) * len, 1 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1 / lob;
    float3 ac = 0;
    float aw = 0;
    Tap(ac, aw, float2(0, -1) - pp, dir, len2, lob, clp, b);
    Tap(ac, aw, float2(1, -1) - pp, dir, len2, lob, clp, c);
    Tap(ac, aw, float2(-1, 1) - pp, dir, len2, lob, clp, ii);
    Tap(ac, aw, float2(0, 1) - pp, dir, len2, lob, clp, j);
    Tap(ac, aw, float2(0, 0) - pp, dir, len2, lob, clp, f);
    Tap(ac, aw, float2(-1, 0) - pp, dir, len2, lob, clp, e);
    Tap(ac, aw, float2(1, 1) - pp, dir, len2, lob, clp, k);
    Tap(ac, aw, float2(2, 1) - pp, dir, len2, lob, clp, l);
    Tap(ac, aw, float2(2, 0) - pp, dir, len2, lob, clp, h);
    Tap(ac, aw, float2(1, 0) - pp, dir, len2, lob, clp, g);
    Tap(ac, aw, float2(1, 2) - pp, dir, len2, lob, clp, o);
    Tap(ac, aw, float2(0, 2) - pp, dir, len2, lob, clp, n);
    float3 mn = min(min(f, g), min(j, k)), mx = max(max(f, g), max(j, k));
    return float4(clamp(ac / aw, mn, mx), 1);
}
)";

// p0.x: the sharpening amount, 2^-stops (1 the most); p0.yz the size
const char* kRcasHlsl = R"(
cbuffer B : register(b1) { float4 p0; float4 p1; };
Texture2D img : register(t0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = t;
    return o;
}
float3 T(int2 p) { return img.Load(int3(clamp(p, int2(0, 0), int2(p0.yz) - 1), 0)).rgb; }
float4 psmain(O i) : SV_Target {
    int2 q = int2(i.p.xy);
    float3 b = T(q + int2(0, -1)), d = T(q + int2(-1, 0)), e = T(q), f = T(q + int2(1, 0)), h = T(q + int2(0, 1));
    float3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));
    float3 hitMin = min(mn4, e) / (4 * mx4 + 1e-5);
    float3 hitMax = (1 - max(mx4, e)) / (4 * mn4 - 4 - 1e-5);
    float3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0)) * p0.x;
    float bL = b.b * 0.5 + (b.r * 0.5 + b.g), dL = d.b * 0.5 + (d.r * 0.5 + d.g), eL = e.b * 0.5 + (e.r * 0.5 + e.g);
    float fL = f.b * 0.5 + (f.r * 0.5 + f.g), hL = h.b * 0.5 + (h.r * 0.5 + h.g);
    float nz = 0.25 * (bL + dL + fL + hL) - eL;
    float range = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);
    nz = saturate(abs(nz) / max(range, 1e-5));
    lobe *= -0.5 * nz + 1;
    return float4((lobe * (b + d + h + f) + e) / (4 * lobe + 1), 1);
}
)";

// Depth is reversed in a 32 bit float buffer: 1 at the near clip, 0 at the far one, where a float keeps its finest
// steps; a 24 bit buffer storing z / w lost the steps that told distant surfaces apart
constexpr DXGI_FORMAT kDepthTypeless = DXGI_FORMAT_R32G8X24_TYPELESS;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
constexpr DXGI_FORMAT kDepthRead = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
constexpr float kDepthFar = 0;

const char* kDepthHlsl = R"(
Texture2D<float> img : register(t0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float psmain(O i) : SV_Depth { return img.SampleLevel(ps, i.uv, 0); }
)";

const char* kClearHlsl = R"(
cbuffer B : register(b1) { float4 colour; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 psmain() : SV_Target { return colour; }
)";

float Bits(uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

void Color(uint32_t argb, float* o) {
    o[0] = ((argb >> 16) & 255) / 255.0f;
    o[1] = ((argb >> 8) & 255) / 255.0f;
    o[2] = (argb & 255) / 255.0f;
    o[3] = (argb >> 24) / 255.0f;
}

// D3DBLEND, the console uses GL values
constexpr uint32_t kBlendDestColor = 0x306;  // D3DBLEND_DESTCOLOR

D3D12_BLEND Blend(uint32_t v, bool alpha) {
    switch (v) {
        case 0: return D3D12_BLEND_ZERO;
        case 1: return D3D12_BLEND_ONE;
        case 0x300: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
        case 0x301: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
        case 0x302: return D3D12_BLEND_SRC_ALPHA;
        case 0x303: return D3D12_BLEND_INV_SRC_ALPHA;
        case 0x304: return D3D12_BLEND_DEST_ALPHA;
        case 0x305: return D3D12_BLEND_INV_DEST_ALPHA;
        case kBlendDestColor: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
        case 0x307: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
        case 0x308: return D3D12_BLEND_SRC_ALPHA_SAT;
        case 0x8001: case 0x8003: return D3D12_BLEND_BLEND_FACTOR;
        case 0x8002: case 0x8004: return D3D12_BLEND_INV_BLEND_FACTOR;
        default: return D3D12_BLEND_ONE;
    }
}

// D3DBLENDOP, GL values
D3D12_BLEND_OP BlendOp(uint32_t v) {
    switch (v) {
        case 0x800A: return D3D12_BLEND_OP_SUBTRACT;
        case 0x800B: return D3D12_BLEND_OP_REV_SUBTRACT;
        case 0x8007: return D3D12_BLEND_OP_MIN;
        case 0x8008: return D3D12_BLEND_OP_MAX;
        default: return D3D12_BLEND_OP_ADD;
    }
}

// D3DCMP_NEVER 0x200 to D3DCMP_ALWAYS 0x207, D3D12's order from 1
D3D12_COMPARISON_FUNC Cmp(uint32_t v) {
    uint32_t n = v >= 0x200 && v <= 0x207 ? v - 0x200 : 7;
    return D3D12_COMPARISON_FUNC(n + 1);
}

// D3DSTENCILOP, GL values
D3D12_STENCIL_OP StencilOp(uint32_t v) {
    switch (v) {
        case 0: return D3D12_STENCIL_OP_ZERO;
        case 0x1E01: return D3D12_STENCIL_OP_REPLACE;
        case 0x1E02: return D3D12_STENCIL_OP_INCR_SAT;
        case 0x1E03: return D3D12_STENCIL_OP_DECR_SAT;
        case 0x150A: return D3D12_STENCIL_OP_INVERT;
        case 0x8507: return D3D12_STENCIL_OP_INCR;
        case 0x8508: return D3D12_STENCIL_OP_DECR;
        default: return D3D12_STENCIL_OP_KEEP;
    }
}

// D3DTADDRESS: 1 wrap, 2 mirror, 3 clamp, 4 border, 5 clamp to edge
D3D12_TEXTURE_ADDRESS_MODE Address(uint32_t v) {
    switch (v) {
        case 2: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
        case 3: case 5: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        case 4: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        default: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    }
}

DXGI_FORMAT HostFormat(Host h) {
    switch (h) {
        case Host::BC1: return DXGI_FORMAT_BC1_UNORM;
        case Host::BC2: return DXGI_FORMAT_BC2_UNORM;
        case Host::BC3: return DXGI_FORMAT_BC3_UNORM;
        case Host::R32F: return DXGI_FORMAT_R32_FLOAT;
        default: return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

constexpr uint32_t kFmtD16 = 0x2C;     // D3DFMT_D16
constexpr uint32_t kFmtLinD16 = 0x30;  // D3DFMT_LIN_D16

// TexInfo::shadow of a depth texture
uint8_t ShadowDepthKind(uint32_t format) { return format == kFmtD16 || format == kFmtLinD16 ? 2 : 1; }

// bytes per row of a 32 bit surface in guest memory, rounded to 64
uint32_t GuestPitch(uint32_t width) { return (width * 4 + 63) & ~63u; }

// rows of a texture upload start D3D12_TEXTURE_DATA_PITCH_ALIGNMENT apart
uint32_t UploadPitch(uint32_t row_bytes) { return (row_bytes + 255) & ~255u; }

D3D12_RESOURCE_DESC BufferDesc(uint64_t bytes) {
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = bytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return bd;
}

// one level, one sample: callers set Flags where they differ
D3D12_RESOURCE_DESC Texture2DDesc(DXGI_FORMAT fmt, uint64_t w, uint32_t h) {
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = w;
    td.Height = h;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    return td;
}

// MemSig hashes a surface up to kSigWholeMax bytes whole, a bigger one as evenly spaced samples
constexpr uint32_t kSigWholeMax = 65536;
constexpr uint32_t kSigSamples = 64;
constexpr uint32_t kSigSampleBytes = 64;

uint64_t MemSig(uint32_t data, uint32_t total) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(data));
    uint64_t sig = Hash(&total, sizeof(total));
    g_perf.sigs++;
    g_perf.sig_bytes += total <= kSigWholeMax ? total : kSigSamples * kSigSampleBytes;
    if (total <= kSigWholeMax) return Hash(p, total, sig);
    for (uint32_t i = 0; i < kSigSamples; i++) {
        const uint8_t* sample = p + uint64_t(total - kSigSampleBytes) * i / (kSigSamples - 1);
        sig = Hash(sample, kSigSampleBytes, sig);
    }
    return sig;
}

// MemSig samples a big surface and misses small writes (XFONT text): after a Sync every byte is compared
bool Changed(const Target& t) {
    if (t.drawn || t.read.empty()) return false;
    uint32_t row = t.gw * 4;
    uint32_t pitch = GuestPitch(t.gw);
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++) {
        if (std::memcmp(p + size_t(y) * pitch, &t.read[size_t(y) * row], row)) return true;
    }
    return false;
}

// a lock alone proves nothing, reads lock too: only changed bytes mean the CPU wrote it
bool LatchCpuWrite(Target& t) {
    uint64_t e = DirtyEpoch(t.data);
    if (e <= t.epoch) return false;
    t.epoch = e;
    uint64_t sig = MemSig(t.data, t.bytes);
    if (sig == t.sig && !Changed(t)) return false;
    t.sig = sig;
    return true;
}

struct Tex {
    ComPtr<ID3D12Resource> res;
    TextureDesc d;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    uint32_t levels = 1;
    uint64_t sig = 0;
    uint64_t frame = 0;
    uint64_t palette = 0;  // hash of the colours a P8 texture was decoded with
    uint8_t flags = 0;  // Extension::Decoded's
    const Tex* swap = nullptr;  // the texture pack's image drawn in its place
    uint64_t pack_key = 0;      // its pack image is still loading
    uint32_t pack_gen = 0;      // texturedumper::Generation the key was taken at, 0 after new bytes
    uint64_t swap_key = 0;      // mechassault-recomp patch: the key swap was made for
};

struct PsoKey {
    uint64_t vs;
    uint64_t ps;
    uint32_t regs;
    uint32_t topo;
    uint32_t has_rt;
    uint32_t has_ds;
    uint32_t elements[16];  // per register: DXGI format, buffer << 8, offset << 16
    uint32_t blend;
    uint32_t src;
    uint32_t dst;
    uint32_t op;
    uint32_t wmask;
    uint32_t zen;
    uint32_t zwrite;
    uint32_t zfunc;
    uint32_t sten;
    uint32_t sfunc;
    uint32_t smask;
    uint32_t swmask;
    uint32_t sfail;
    uint32_t szfail;
    uint32_t spass;
    uint32_t cull;
    uint32_t ccw;
    uint32_t fill;
    int32_t zbias;
    float zslope;
    uint32_t rtfmt;
    uint32_t sprite;  // DrawShaders::sprite
};

// mechassault-recomp patch: the bias of a pass laid over a surface (KeyDepthStencil), the slope per console pixel
constexpr int32_t kOverlayBias = 64;
constexpr float kOverlaySlope = 2.0f;  // the title's vertex programs, 0 for the fixed function pipeline

// Blit's settings past the source and its rectangle
struct BlitOptions {
    bool gamma = false;       // through the gamma lookup
    bool alpha = false;       // the source's alpha, else 1
    uint32_t taps = 1;        // n x n box filter per pixel
    float mul = 1;            // colour scale
    DXGI_FORMAT rtv = kBgra;  // the target's format
    bool over = false;        // premultiplied over the target, which keeps its alpha
};

// Shrink's settings past the source and the size
struct ShrinkOptions {
    uint32_t taps = 1;
    // into: a copy from an earlier call to draw over again, in state into_state
    ID3D12Resource* into = nullptr;
    D3D12_RESOURCE_STATES into_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    float mul = 1;
};

// a draw's four texture stages: BindStageTexturesAndTargets fills them, the constants, views and samplers read them
struct DrawTextures {
    TexInfo info[4];
    D3D12_SHADER_RESOURCE_VIEW_DESC sv[4];
    ID3D12Resource* res[4];
    bool rt[4] = {};            // stage samples a render target
    float k[4] = {1, 1, 1, 1};  // Extension::Sample's k
    float wide[4] = {};         // host texels per console texel of a target read into a smaller one, 0 otherwise
};

// what the last draw set on the command list, so the next one sets only what differs; anything else that sets them
// clears it
struct DrawBinds {
    ID3D12PipelineState* pso = nullptr;
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool rasterizer = false;  // viewport and scissor hold
    D3D12_VIEWPORT viewport{};
    D3D12_RECT scissor{};
    bool output = false;  // blend and stencil hold
    float blend[4] = {};
    uint32_t stencil = 0;
    D3D12_GPU_VIRTUAL_ADDRESS vsc = 0;  // root constant buffers
    D3D12_GPU_VIRTUAL_ADDRESS dc = 0;
    uint32_t views = UINT32_MAX;  // root descriptor table slots
    uint32_t samplers = UINT32_MAX;
};

// the last targets EnsureTarget and FindTarget marked used, so target_used_ is written once a frame each
struct UsedTarget {
    uint32_t data = 0;
    uint64_t frame = UINT64_MAX;
};

// a draw's shaders: what they are made from, their cache keys, the hashes Compile returned and the compiled blobs
struct DrawShaders {
    bool prog = false;  // a vertex program, else the fixed function pipeline
    bool quad = false;
    bool fixed_transform = false;  // fixed function on untransformed vertices: the shader reads matrices and lights
    bool sprite = false;           // a program's points drawn as point sprites (SpriteHlsl)
    FixedKey fk;
    uint64_t vkey = 0;
    uint64_t vh = 0;
    uint64_t pkey = 0;
    uint64_t ph = 0;
    uint32_t sampled = 0xF;  // breakdown-recomp patch: SampledStages of the pixel shader
    ID3DBlob* vs_code = nullptr;
    ID3DBlob* ps_code = nullptr;
};

// the render target's console size in pixels, or the depth buffer's without one
struct GuestExtent {
    uint32_t w;
    uint32_t h;
};

class D3D12Backend final : public Backend, public Context {
public:
    bool Init(uint32_t width, uint32_t height) override;
    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil) override;
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override;
    void Shapes(const State& s, const ShapeVertex* v, uint32_t count, const ShapeBox& box) override;  // mechassault-recomp patch
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points) override;
    void Present(const Surface& front) override;
    void WaitGpuFrame(uint64_t n) override;
    void Sync(uint32_t data, uint32_t size) override;
    void SyncLate(uint32_t data) override;
    bool DeliverLate(uint32_t data) override;
    void RecordLate(uint32_t data) override;
    void Flush() override;
    void SetGamma(const uint8_t* ramp) override;
    void ClearReport() override { counted_.clear(); }
    // done once the list being recorded, the next fence value, has run
    void GetReport(uint32_t report) override { reports_.push_back({report, counted_, fence_value_ + 1}); }

    ID3D12Device* Device() override { return dev_.Get(); }
    ID3D12GraphicsCommandList* List() override { return cl_.Get(); }
    void Release(ComPtr<ID3D12Resource> r) override { CurrentFrame().garbage.push_back(std::move(r)); }
    D3D12_CPU_DESCRIPTOR_HANDLE View(const Target& t) override { return Cpu(rtv_heap_.Get(), t.view, rtv_inc_); }
    void Unbind() override { bound_rt_ = bound_ds_ = nullptr; }
    void Capture(Target& t, const char* tag, float mul) override;
    float Scale() const override { return scale_; }
    void GuestSize(uint32_t& w, uint32_t& h) const override {
        w = guest_w_;
        h = guest_h_;
    }
    uint64_t Presents() const override { return presents_; }

private:
    struct Frame {
        ComPtr<ID3D12CommandAllocator> alloc;
        ComPtr<ID3D12Resource> upload;
        uint8_t* map = nullptr;
        uint64_t used = 0;
        uint64_t fence = 0;
        std::vector<ComPtr<ID3D12Resource>> garbage;
        uint32_t srv = 0;
        uint32_t ts_used = 0;  // mechassault-recomp patch (overnight audit): time stamps written in this frame's slot range
        uint64_t ts_qpc[64] = {};  // by time stamp pair: the CPU time (QPC) its list went to the queue, 0 none
    };
    struct Alloc {
        ID3D12Resource* res;
        uint64_t off;
        uint8_t* cpu;
        D3D12_GPU_VIRTUAL_ADDRESS gpu;
    };

    Alloc Upload(uint64_t size, uint64_t align = 256);
    Frame& CurrentFrame() { return frames_[frame_ % kFrames]; }
    uint32_t AllocSrvSlots(uint32_t n);
    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(ID3D12DescriptorHeap* h, uint32_t i, uint32_t inc) {
        auto c = h->GetCPUDescriptorHandleForHeapStart();
        c.ptr += size_t(i) * inc;
        return c;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(ID3D12DescriptorHeap* h, uint32_t i, uint32_t inc) {
        auto g = h->GetGPUDescriptorHandleForHeapStart();
        g.ptr += uint64_t(i) * inc;
        return g;
    }
    void Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES want) override;
    void Begin();
    void Submit(bool wait);
    void WaitFence(uint64_t value);
    void SetFullViewport(uint32_t w, uint32_t h);
    void SetBlitTarget(D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint32_t w, uint32_t h);
    void Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], bool gamma, bool alpha, uint32_t taps = 1,
              float mul = 1, DXGI_FORMAT rtv = kBgra) override {
        Blit(src, fmt, uvrect, BlitOptions{.gamma = gamma, .alpha = alpha, .taps = taps, .mul = mul, .rtv = rtv});
    }
    void Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], const BlitOptions& o);
    uint32_t EnsureBlitSamplers();
    void DrawFullScreen(ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS cb, uint32_t srv_slot,
                        std::optional<uint32_t> sampler_slot = {});
    ID3D12Resource* Feedback(Target& t) override;
    // mechassault-recomp patch (soft shadows, j 2026-12-20): the shadow quad's copies of depth and stencil
    bool SoftShadowDraw(const State& s, const Assembled& a, DrawTextures& stages);
    Microsoft::WRL::ComPtr<ID3D12Resource> soft_z_, soft_st_;
    D3D12_RESOURCE_STATES soft_z_state_ = D3D12_RESOURCE_STATE_COPY_DEST, soft_st_state_ = D3D12_RESOURCE_STATE_COPY_DEST;
    uint32_t soft_w_ = 0, soft_h_ = 0;
    bool soft_draw_ = false;
    float soft_c_[2][4] = {};
    void Resolve(Target& t) {
        if (t.range != 1 && ext_) ext_->Resolve(*this, t);
    }
    // Pass, then its step
    void Pass(const char* hlsl, const char* entry, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE rh, uint32_t w,
              uint32_t h, ID3D12Resource* const src[3], const DXGI_FORMAT fmt[3], const float p[8],
              float blend) override;
    ID3D12PipelineState* EnsurePassPipeline(const char* hlsl, const char* entry, DXGI_FORMAT rtv, float blend);
    // Draw, in call order, each callee right after its caller
    bool DepthCopy(const State& s);
    ID3D12PipelineState* EnsureDepthCopyPipeline();
    void DrawDepthCopy(Target& src, Target& dst, ID3D12PipelineState* pso);
    bool AssembleDraw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices,
                      Assembled& a);
    bool BindTargets(const State& s);
    void EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh);
    bool BindStageTexturesAndTargets(const State& s, DrawTextures& stages);
    ID3D12Resource* BindTexture(const State& s, int stage, DrawTextures& stages);
    ID3D12Resource* BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t, bool box,
                                      DrawTextures& stages);
    ID3D12Resource* BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                     DrawTextures& stages);
    // breakdown-recomp patch: a texture laid inside a colour target at an offset (Breakdown reads its back buffer
    // 16 lines down as a 640x448 texture): the target and the texel offset, null when none holds it
    Target* ContainingTarget(const TextureDesc& d, const FormatInfo& fi, uint32_t& x0, uint32_t& y0);
    Target* SubCopy(Target& parent, const TextureDesc& d, uint32_t x0, uint32_t y0);
    bool CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key);
    void UploadTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint8_t* p, const uint32_t* colours,
                       bool same);
    void UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px, uint32_t pitch);
    void LatchPackKey(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint32_t* colours);
    void LatchPackImage(Tex& tx);
    void CreatePackTexture(Tex& r, const texturedumper::Image& img);
    void ReleasePackTextures();
    void EnsurePixelShader(const PixelKey& pk, DrawShaders& sh);
    void BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k);
    void KeyDepthStencil(const State& s, const Assembled& a, PsoKey& k);
    ID3D12PipelineState* EnsurePipeline(const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps);
    void FillPipelineDesc(const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps, D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) const;
    void ExpandPoints(D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, bool sprite);
    float TargetScale() const;  // host pixels per console pixel of the bound target
    float RenderTargetShift(const State& s, const DrawShaders& sh) const;
    void FillDepthConstants(const State& s, const DrawShaders& sh, const PsoKey& k, DrawConstants& c) const;
    uint8_t* UploadVertexConstants(const State& s);
    void UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                         GuestExtent size, DrawConstants& c);
    void FillTextureConstants(const State& s, const DrawShaders& sh, const DrawTextures& stages, DrawConstants& c);
    float HudShift(const State& s, GuestExtent size, float factor);
    float ShapeShift(const ShapeBox& box, float w, float factor);  // mechassault-recomp patch
    // mechassault-recomp patch: a texture's picture signature (size, format, top level's bytes), cached by header
    uint64_t HudSignature(uint32_t header);
    bool HudSignatureKnown(uint32_t header) { return wide::KnownHud(HudSignature(header)); }
    std::unordered_map<uint32_t, std::pair<uint32_t, uint64_t>> hud_sigs_;  // header: (data, signature)
    void RecordPrompt(GuestExtent size, const DrawConstants& c);
    void FillTexelConstants(int i, const TextureDesc& d, const DrawTextures& stages, DrawConstants& c);
    void CaptureDraw(const State& s, uint32_t prim, uint32_t count, const PsoKey& k, const DrawConstants& c,
                     const DrawTextures& stages);
    void CaptureTextures(const State& s, const DrawTextures& stages);
    void EndDrawCapture(const State& s, const Assembled& a, uint32_t count, const DrawConstants& c);
    void CaptureInputs(const State& s, const Assembled& a, const DrawConstants& c);
    void CaptureShaders(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk);
    void CaptureShader(const char* kind, uint64_t key, const std::string& src);
    void SetTextureViewsAndSamplers(const State& s, const Assembled& a, DrawTextures& stages);
    uint32_t EnsureViewSet(const DrawTextures& stages);
    uint32_t EnsureStageSamplers(const State& s, const DrawTextures& stages, bool clamp);
    void SetViewportScissor(const State& s, uint32_t gw);
    void SetBlendFactorStencilRef(const State& s);
    void UpdateTargetUsed(uint32_t data);
    void DrawGeometry(const Assembled& a);
    void UploadVertexBuffers(const Assembled& a);
    // visibility tests
    bool EnsureQueries();
    uint32_t BeginCountedDraw(const State& s);
    void EndCountedDraw(uint32_t query);
    float SamplesPerPixel() const;
    void DeliverReports();
    // shaders by source hash: Compile returns the bytecode and sets hash
    ID3DBlob* Compile(const std::string& src, const char* entry, const char* profile, uint64_t& hash);
    // Blit's pipeline
    ID3D12PipelineState* EnsureBlitPipeline(DXGI_FORMAT rtv, bool over = false);
    ID3D12PipelineState* EnsureShapesPipeline(DXGI_FORMAT rtv);  // mechassault-recomp patch
    D3D12_GRAPHICS_PIPELINE_STATE_DESC FullScreenPipelineDesc(ID3DBlob* vs, ID3DBlob* ps, DXGI_FORMAT rtv) const;
    // Init, in order, each callee right after its caller
    bool CreateDevice();
    bool CreateSwapChain(HWND hwnd);
    void CreateHeaps();
    uint32_t CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE t, uint32_t n, bool visible, ComPtr<ID3D12DescriptorHeap>& out);
    void CreateBackBufferViews();
    bool CreateRootSignature();
    void CreateFrames();
    void CreateGammaLut();
    void LoadSettings();
    // Present, in call order, each callee right after its caller; DrawFrame runs the two after it
    void FinishCapture(const Surface& front);
    void StartCapture();
    void ResizeSwap();
    void UploadGammaRamp();
    void DrawFrame(Target* t, uint32_t bi);
    void BlitFrame(ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t h);
    // breakdown-recomp patch: the anti-aliased copy of the frame, null when off or unavailable
    ID3D12Resource* AntiAlias(Target& t);
    bool EnsureAaTarget(uint32_t w, uint32_t h);
    ID3D12Resource* Smaa(Target& t);
    bool EnsureSmaaResources(uint32_t w, uint32_t h);
    // mechassault-recomp patch: the frame upscaled with FSR 1 to the picture's size on screen, null when off or not
    // upscaling
    ID3D12Resource* Upscale(ID3D12Resource* frame, DXGI_FORMAT fmt);
    ID3D12Resource* Sharpen(ID3D12Resource* frame, DXGI_FORMAT fmt);
    bool EnsureFsrTargets(uint32_t w, uint32_t h);
    void PictureSize(float& vw, float& vh);
    void RenderUi();
    void ReleaseOldTextures();
    void ResetFrame();
    void CountFps();
    void ApplySettings();
    ComPtr<ID3D12Resource> Shrink(ID3D12Resource* src, D3D12_RESOURCE_STATES& st, DXGI_FORMAT fmt, uint32_t w,
                                  uint32_t h, const ShrinkOptions& o = {});
    bool ReadBack(ID3D12Resource* res, uint32_t w, uint32_t h, std::vector<uint8_t>& out);
    void CapStep(const Surface& rt);
    // a resource CapSave shrinks to w x h and writes, in state *state, colour times mul
    struct CapImage {
        ID3D12Resource* res;
        D3D12_RESOURCE_STATES* state;
        DXGI_FORMAT fmt;
        uint32_t w;
        uint32_t h;
        float mul = 1;
    };
    void CapSave(const CapImage& img, const char* name);
    void CapSave(Target& t, const char* name);
    // a surface's place in targets_: its key, console size and entry, end when it has none
    struct TargetSlot {
        uint32_t data;
        uint64_t key;
        uint32_t gw;
        uint32_t gh;
        std::unordered_map<uint64_t, Target>::iterator it;
        bool sized;  // the entry is there at the surface's size
    };
    Target* FindTarget(const Surface& s, bool depth);
    Target* EnsureTarget(const Surface& s, bool depth);
    // EnsureTarget's steps, in call order
    TargetSlot FindTargetSlot(const Surface& s, bool depth, uint64_t alt);
    uint64_t SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const;
    bool TargetStale(uint32_t data) const;
    void ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it);
    bool CreateTargetResource(Target& t, const Surface& s);
    bool CreateTargetView(Target& t);
    // UploadTarget, then its step
    void UploadTarget(Target& t, const Surface& s);
    ComPtr<ID3D12Resource> CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w, uint32_t h);
    // Clear's arguments past the state
    struct ClearArgs {
        uint32_t count;
        const uint8_t* rects;
        uint32_t flags;
        uint32_t color;
        float z;
        uint32_t stencil;
    };
    void ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<D3D12_RECT>& rs);
    void ClearChannels(Target& t, const float col[4], uint8_t mask, const std::vector<D3D12_RECT>& rs);
    ID3D12PipelineState* EnsureClearPipeline(DXGI_FORMAT rtv, uint8_t mask);
    // Copy's guest lists: count src_rects, dst_points 0 or one per rect
    struct CopyList {
        uint32_t count;
        uint32_t src_rects;
        uint32_t dst_points;
    };
    void CopyByDraw(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state, Target& dst_t,
                    const CopyList& l);
    void CopyByRegion(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state, Target& dst_t,
                      const CopyList& l);
    // the target as a guest sized BGRA copy source, and the shrunk copy that holds it when it is not one already
    struct CopySource {
        ID3D12Resource* res;
        ComPtr<ID3D12Resource> down;
    };
    CopySource PrepareCopySource(Target& t, const ShrinkOptions& o);
    // RecordLate's steps, under late_lock_
    struct Late;
    void ResetLate(Late& l, const Target& t);
    ID3D12Resource* PrepareLateSource(Target& t, Late& l);
    void RecordLateCopy(Late& l, uint32_t slot, ID3D12Resource* src);

#ifdef _WIN32
    ComPtr<IDXGIFactory4> factory_;
#endif
    ComPtr<ID3D12Device> dev_;
    ComPtr<ID3D12CommandQueue> queue_;
#ifdef _WIN32
    ComPtr<IDXGISwapChain3> swap_;
#else
    std::unique_ptr<LinuxSwapChain> swap_;  // breakdown-recomp patch (native Linux build)
#endif
    ComPtr<ID3D12Resource> bb_[kFrames];
    ComPtr<ID3D12Fence> fence_;
    HANDLE event_ = nullptr;
    uint64_t fence_value_ = 0;
    Frame frames_[kFrames];
    uint64_t frame_ = 0;
    // texture view sets made since the descriptor ring last started over, by a hash of their resources and views, to
    // their first slot; resources freed in that time go to the frame's garbage, so no other one takes their address
    std::unordered_map<uint64_t, uint32_t> view_sets_;
    uint64_t view_sets_frame_ = UINT64_MAX;
    // the constants last uploaded in this command list, reused while a draw's are the same; 0 after a submit
    decltype(State::vsc) last_vsc_{};
    D3D12_GPU_VIRTUAL_ADDRESS last_vsc_gpu_ = 0;
    DrawConstants last_dc_{};
    D3D12_GPU_VIRTUAL_ADDRESS last_dc_gpu_ = 0;
    ComPtr<ID3D12GraphicsCommandList> cl_;
    ComPtr<ID3D12DescriptorHeap> srv_heap_;
    ComPtr<ID3D12DescriptorHeap> smp_heap_;
    ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    ComPtr<ID3D12DescriptorHeap> dsv_heap_;
    ComPtr<ID3D12DescriptorHeap> ui_heap_;
    uint32_t srv_inc_ = 0;
    uint32_t smp_inc_ = 0;
    uint32_t rtv_inc_ = 0;
    uint32_t dsv_inc_ = 0;
    std::vector<uint32_t> free_rtv_;
    std::vector<uint32_t> free_dsv_;
    ComPtr<ID3D12RootSignature> root_;
    std::unordered_map<uint64_t, ComPtr<ID3DBlob>> blobs_;
    std::unordered_map<uint64_t, uint64_t> shader_src_;  // vertex and pixel program keys to source hash
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> psos_;
    std::unordered_map<uint64_t, uint32_t> samplers_;
    uint32_t smp_used_ = 0;
    std::unordered_map<uint64_t, Target> targets_;
    std::unordered_map<uint64_t, Target> subs_;  // breakdown-recomp patch: SubCopy's copies, by texture
    // breakdown-recomp patch: targets set aside when a surface of another size took their address, by
    // (address, depth, size); Breakdown alternates two sizes at its glow and blur addresses every frame
    std::unordered_map<uint64_t, Target> aside_;
    static uint64_t AsideKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) {
        return uint64_t(data) << 1 | (depth ? 1 : 0) | uint64_t(gw & 0x3FFF) << 33 | uint64_t(gh & 0x3FFF) << 47;
    }
    std::unordered_map<uint32_t, uint64_t> target_used_;  // target address to the frame it was last used
    std::array<UsedTarget, 4> recent_used_{};
    uint32_t recent_used_next_ = 0;
    DrawBinds binds_;
    std::unordered_map<uint64_t, Tex> textures_;  // by data address, a P8 texture's with its palette's above
    std::unordered_map<uint64_t, Tex> pack_textures_;  // texture pack images by key, kept for the run
    size_t pack_upload_ = 0;  // mechassault-recomp patch: pack and AI image bytes uploaded this frame
    std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> blit_psos_;
    Extension* ext_ = nullptr;
    // one frame capture: every draw in a text file, each target as the frame leaves it, the textures it read
    FILE* cap_ = nullptr;
    std::filesystem::path cap_dir_;
    uint32_t cap_i_ = 0;
    uint32_t cap_rt_ = 0;
    std::unordered_set<uint32_t> cap_seen_;
    std::unordered_set<uint64_t> cap_sh_;
    struct CapTex {
        ComPtr<ID3D12Resource> res;
        DXGI_FORMAT fmt;
        uint32_t data;
        uint32_t w;
        uint32_t h;
    };
    std::vector<CapTex> cap_tex_;
    ComPtr<ID3D12Resource> lut_;
    D3D12_RESOURCE_STATES lut_state_ = D3D12_RESOURCE_STATE_COPY_DEST;
    ComPtr<ID3D12Resource> aa_;  // breakdown-recomp patch: the anti-aliased frame
    D3D12_RESOURCE_STATES aa_state_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    uint32_t aa_w_ = 0, aa_h_ = 0, aa_rtv_ = UINT32_MAX;
    // mechassault-recomp patch: SMAA's edges and blend weights at the frame's size, and its two lookup tables
    ComPtr<ID3D12Resource> smaa_[2];
    D3D12_RESOURCE_STATES smaa_state_[2] = {D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    uint32_t smaa_w_ = 0, smaa_h_ = 0, smaa_rtv_[2] = {UINT32_MAX, UINT32_MAX};
    Tex smaa_area_, smaa_search_;
    // mechassault-recomp patch: FSR 1's two passes at the picture's size on screen (EASU's result, then RCAS's)
    ComPtr<ID3D12Resource> fsr_[2];
    D3D12_RESOURCE_STATES fsr_state_[2] = {D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    uint32_t fsr_w_ = 0, fsr_h_ = 0, fsr_rtv_[2] = {UINT32_MAX, UINT32_MAX};
    uint8_t ramp_[768] = {};
    bool ramp_dirty_ = false;
    bool ramp_set_ = false;               // mechassault-recomp patch: the title has set a ramp (else identity)
    uint32_t brightness_applied_ = 100;   // mechassault-recomp patch: app::Settings::brightness in the ramp
    // mechassault-recomp patch: HUD at the screen's edges in widescreen (HudShift): last frame's and this frame's
    // draws per texture of flat draws, and 3D draws into a 4:3 target; whether text has been drawn this frame
    std::unordered_map<uint32_t, uint32_t> hud_tex_last_, hud_tex_now_;
    std::unordered_map<uint32_t, uint8_t> hud_sides_last_, hud_sides_now_;  // 1 left half, 2 right (issue #10)
    uint32_t hud_3d_now_ = 0, hud_moved_ = 0;
    bool hud_text_ = false;
    std::vector<std::array<float, 4>> hud_digits_;  // where the ammo count's glyphs were last drawn, no popup up
    uint32_t hud_play_misses_ = 0;  // frames in a row that did not show play (issue #10)
    // mechassault-recomp patch: a splitscreen game: a known piece took a player's half this frame; the game counts as
    // one until 30 frames in a row had none (a frame with no HUD, a respawn)
    bool hud_split_now_ = false, hud_split_game_ = false;
    uint32_t hud_split_misses_ = 0;
    bool hud_play_ = false;  // in play: a frame drew 150+ 3D draws, and every frame since moved HUD pieces
    std::unordered_set<uint32_t> hud_sticky_;  // textures moved in play: they keep moving under a popup's text
    // the HUD pieces moved this frame and the last: x0 y0 x1 y1 in target pixels, and the shift (text beside one
    // moves with it: the ammo count by the weapon gauge)
    // mechassault-recomp patch: and a sixth, 1 for a splitscreen player's known piece, 2 for another piece in a
    // player's half (text by either takes its shift)
    std::vector<std::array<float, 6>> hud_rects_now_, hud_rects_last_;
    bool hud_box_now_ = false, hud_box_last_ = false;
    bool hud_title_now_ = false;  // mechassault-recomp patch: the title screen's logo was drawn (wide::g_title_shown)  // mechassault-recomp patch: a popup's box is up (HudShift)
    // a texture becomes a HUD piece (hud_sticky_) only from a frame with no text, in play: a popup's frame pieces and
    // prompts come with text, so they keep the 4:3 layout
    std::vector<uint32_t> hud_learn_now_;
    bool hud_text_last_ = true;
    uint64_t bound0_key_ = 0;                  // the provided image stage 0 draws, if any (RecordPrompt)
    bool bound0_bar_ = false;                  // stage 0 is MechAssault's menu highlight bar (RecordPrompt)
    std::vector<PromptRect> prompts_now_;      // this frame's prompt images, fractions of a 4:3 target
    bool gamma_ = false;
    Target* bound_rt_ = nullptr;
    Target* bound_ds_ = nullptr;
    Target* draw_rt_ = nullptr;  // the draw's targets, the bound ones go when a texture's copy is drawn
    Target* draw_ds_ = nullptr;
    uint32_t guest_w_ = 640;
    uint32_t guest_h_ = 480;
    uint32_t bb_w_ = 0;
    uint32_t bb_h_ = 0;
    float scale_ = 1.0f;
    // surfaces locked without a wait: copies in flight, the newest finished one goes to guest memory
    struct Late {
        ComPtr<ID3D12Resource> rb[kFrames];
        ComPtr<ID3D12Resource> down;
        D3D12_RESOURCE_STATES down_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
        uint64_t fence[kFrames] = {};
        uint64_t frame[kFrames] = {};
        uint64_t delivered = 0;
        uint32_t gw = 0;
        uint32_t gh = 0;
        uint32_t row_pitch = 0;
        uint32_t next = 0;
    };
    std::unordered_map<uint32_t, Late> late_;
    std::mutex late_lock_;                      // DeliverLate runs on the title's thread
    std::atomic<uint64_t> presents_seen_{0};    // presents_ for DeliverLate
    std::atomic<uint64_t> present_fence_[kFrames + 1] = {};  // by presents_, for WaitGpuFrame
    Assembled asm_;  // kept between draws for its buffers
    // visibility tests: an occlusion query per counted draw, summed into report memory once the GPU is done
    struct Query {
        uint32_t index;
        float samples_per_pixel;  // host samples one console pixel covers
    };
    struct Report {
        uint32_t va;
        std::vector<Query> queries;
        uint64_t fence;
    };
    ComPtr<ID3D12QueryHeap> query_heap_;
    ComPtr<ID3D12Resource> query_rb_;
    const uint64_t* query_counts_ = nullptr;
    // mechassault-recomp patch (overnight audit, from Breakdown's perf pass): GPU time stamps with XBE_PERF, a range of
    // kTimeStamps per frame slot; a command list gets one at its start (Begin) and one at its end (Submit), read once
    // the frame's fence has passed
    static constexpr uint32_t kTimeStamps = 128;
    ComPtr<ID3D12QueryHeap> ts_heap_;
    ComPtr<ID3D12Resource> ts_rb_;
    const uint64_t* ts_ = nullptr;
    double ts_ms_ = 0;      // milliseconds a tick
    bool ts_open_ = false;  // the open command list has its start time stamp
    bool ts_failed_ = false;
    void TimeStamp(bool start);
    void ReadTimeStamps(Frame& f);
    int ts_pair_ = -1;                       // the pair the list just closed has, for its submit time
    uint64_t ts_cal_gpu_ = 0, ts_cal_cpu_ = 0;  // GetClockCalibration, refreshed each perf second
    double ts_freq_ = 0, qpc_freq_ = 0;
    uint32_t ts_cal_n_ = 0;
    void Calibrate();
    // mechassault-recomp patch (overnight audit): XBE_GPU_CAPTURE=seconds times one frame on the GPU at that time,
    // a time stamp after every draw, copy and clear; the log gets the costliest items and the time by kind
    struct GpuMarkLabel {
        const char* what;
        uint32_t n, bytes, w, h, draw;
    };
    static constexpr uint32_t kGpuMarks = 16384;
    ComPtr<ID3D12QueryHeap> gm_heap_;
    ComPtr<ID3D12Resource> gm_rb_;
    const uint64_t* gm_ = nullptr;
    double gm_ms_ = 0;
    std::vector<GpuMarkLabel> gm_labels_;
    int gm_state_ = 0;  // 0 waiting, 1 marking this frame, 2 waiting for its fence, 3 done
    double gm_at_ = -1;
    uint32_t gm_resolved_ = 0;
    uint64_t gm_fence_ = 0;
    uint32_t gm_draw_ = 0;
    std::chrono::steady_clock::time_point gm_t0_ = std::chrono::steady_clock::now();
    void GpuMark(const char* what, uint32_t n = 0, uint32_t bytes = 0, const Target* t = nullptr);
    void GpuMarkFrame();
    void GpuMarkResolve();
    uint32_t query_next_ = 0;
    std::vector<Query> counted_;  // since the last ClearReport
    std::deque<Report> reports_;
    bool tearing_ = false;
    uint64_t presents_ = 0;
    double fps_ = 0;
    std::chrono::steady_clock::time_point fps_t_ = std::chrono::steady_clock::now();
    uint64_t fps_n_ = 0;
};

namespace pipes {
void Bind(ID3D12Device* dev, ID3D12RootSignature* root);  // breakdown-recomp patch: pipeline recipes
bool ProgramSeen(uint64_t hash);
void SetScale(float scale);  // mechassault-recomp patch
}

bool D3D12Backend::Init(uint32_t width, uint32_t height) {
    g_reversed_depth = true;
    guest_w_ = width;
    guest_h_ = height;
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!CreateDevice()) return false;
    if (!CreateSwapChain(hwnd)) return false;
    CreateHeaps();
    CreateBackBufferViews();
    if (!CreateRootSignature()) return false;
    pipes::Bind(dev_.Get(), root_.Get());  // breakdown-recomp patch: pipeline recipes
    CreateFrames();
    CreateGammaLut();
    ImGui_ImplDX12_Init(dev_.Get(), kFrames, DXGI_FORMAT_B8G8R8A8_UNORM, ui_heap_.Get(),
                        ui_heap_->GetCPUDescriptorHandleForHeapStart(), ui_heap_->GetGPUDescriptorHandleForHeapStart());
    LoadSettings();
    Begin();
    LOGI("d3d12: %ux%u guest, %ux%u window, render scale %.3f", width, height, bb_w_, bb_h_, scale_);
    return true;
}

bool D3D12Backend::CreateDevice() {
    if (GetEnvironmentVariableW(L"XBE_D3D12_DEBUG", nullptr, 0)) {
        ComPtr<ID3D12Debug> dbg;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) dbg->EnableDebugLayer();
    }
#ifndef _WIN32
    // breakdown-recomp patch (native Linux build): vkd3d-proton picks the Vulkan device (VKD3D_FILTER_DEVICE_NAME to
    // choose another); no DXGI adapter to name
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_)))) {
        LOGE("d3d12: no device (vkd3d-proton found no usable Vulkan device)");
        return false;
    }
    LOGR("D3D12 device: vkd3d-proton (native)");
#else
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_)))) return false;
    // dedicated GPU first on hybrid laptops
    ComPtr<IDXGIFactory6> f6;
    ComPtr<IDXGIAdapter1> adapter;
    if (SUCCEEDED(factory_.As(&f6))) {
        // mechassault-recomp patch: XBE_GPU=low picks the power-saving GPU (an integrated one), to measure low-end
        // hardware on a PC that has both
        const char* pick = std::getenv("XBE_GPU");
        bool low = pick && std::string(pick) == "low";
        f6->EnumAdapterByGpuPreference(0, low ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                       IID_PPV_ARGS(&adapter));
    }
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_))) &&
        FAILED(D3D12CreateDevice((adapter = nullptr).Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev_)))) {
        LOGE("d3d12: no device");
        return false;
    }
    DXGI_ADAPTER_DESC1 ad{};
    if (adapter) adapter->GetDesc1(&ad);
    LOGR("D3D12 adapter: %ls", adapter ? ad.Description : L"default");
    // mechassault-recomp patch (from breakdown-recomp): the ids, memory, driver version and feature level, for reports
    if (adapter) {
        LARGE_INTEGER umd{};
        char driver[48] = "unknown";
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
            std::snprintf(driver, sizeof(driver), "%u.%u.%u.%u", unsigned(HIWORD(umd.HighPart)),
                          unsigned(LOWORD(umd.HighPart)), unsigned(HIWORD(umd.LowPart)), unsigned(LOWORD(umd.LowPart)));
        LOGR("D3D12 adapter: vendor %04X device %04X rev %02X, %.0f MB video memory, %.0f MB shared, driver %s",
             ad.VendorId, ad.DeviceId, ad.Revision, ad.DedicatedVideoMemory / 1048576.0, ad.SharedSystemMemory / 1048576.0,
             driver);
    }
#endif
    {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_12_0,
                                            D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2};
        D3D12_FEATURE_DATA_FEATURE_LEVELS fl{};
        fl.NumFeatureLevels = UINT(std::size(levels));
        fl.pFeatureLevelsRequested = levels;
        if (SUCCEEDED(dev_->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl))))
            LOGR("D3D12 feature level %u_%u", unsigned(fl.MaxSupportedFeatureLevel) >> 12,
                 (unsigned(fl.MaxSupportedFeatureLevel) >> 8) & 0xF);
    }
#ifdef _WIN32  // the debug layer and DXGI's adapter description are Windows only
    // mechassault-recomp patch: with XBE_D3D12_DEBUG, the debug layer's messages go to the log too (first 200)
    if (GetEnvironmentVariableW(L"XBE_D3D12_DEBUG", nullptr, 0)) {
        ComPtr<ID3D12InfoQueue1> iq;
        DWORD cookie = 0;
        if (SUCCEEDED(dev_.As(&iq)))
            iq->RegisterMessageCallback(
                [](D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY sev, D3D12_MESSAGE_ID id, LPCSTR text, void*) {
                    static std::atomic<int> n{0};
                    if (sev <= D3D12_MESSAGE_SEVERITY_WARNING && n++ < 200) LOGR("d3d12 debug %d (%d): %s", int(sev), int(id), text);
                },
                D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
        LOGR("d3d12: debug layer messages %s", cookie ? "logged" : "not available");
    }

    // mechassault-recomp patch: under 1 GB of its own memory is an integrated GPU: Auto render scale stays at 2x or less
    if (adapter && ad.DedicatedVideoMemory < (1ull << 30)) {
        app::SetLowEndGpu(true);
        LOGR("D3D12: integrated GPU (%llu MB dedicated), render scale Auto at most 2x",
             (unsigned long long)(ad.DedicatedVideoMemory >> 20));
    }
#endif
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    dev_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_));
#ifdef _WIN32
    ComPtr<IDXGIFactory5> f5;
    BOOL tear = FALSE;
    if (SUCCEEDED(factory_.As(&f5))) f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof(tear));
    tearing_ = tear;
#endif
    return true;
}

bool D3D12Backend::CreateSwapChain(HWND hwnd) {
#ifndef _WIN32
    (void)hwnd;
    WindowPixels(bb_w_, bb_h_);
    swap_ = std::make_unique<LinuxSwapChain>();
    if (!swap_->Create(queue_.Get(), static_cast<SDL_Window*>(app::Window()), bb_w_, bb_h_, kFrames)) {
        LOGE("d3d12: no swap chain");
        return false;
    }
    return true;
#else
    RECT rc;
    GetClientRect(hwnd, &rc);
    bb_w_ = std::max<LONG>(rc.right - rc.left, 1);
    bb_h_ = std::max<LONG>(rc.bottom - rc.top, 1);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = bb_w_;
    sd.Height = bb_h_;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrames;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    ComPtr<IDXGISwapChain1> sc1;
    if (FAILED(factory_->CreateSwapChainForHwnd(queue_.Get(), hwnd, &sd, nullptr, nullptr, &sc1))) {
        LOGE("d3d12: no swap chain");
        return false;
    }
    factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    sc1.As(&swap_);
    return true;
#endif
}

uint32_t D3D12Backend::CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE t, uint32_t n, bool visible,
                                  ComPtr<ID3D12DescriptorHeap>& out) {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = t;
    hd.NumDescriptors = n;
    hd.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    dev_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&out));
    return dev_->GetDescriptorHandleIncrementSize(t);
}

void D3D12Backend::CreateBackBufferViews() {
    for (int i = 0; i < kFrames; i++) {
        swap_->GetBuffer(i, IID_PPV_ARGS(&bb_[i]));
        dev_->CreateRenderTargetView(bb_[i].Get(), nullptr, Cpu(rtv_heap_.Get(), kRtvCount + i, rtv_inc_));
    }
}

void D3D12Backend::CreateHeaps() {
    srv_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvCount, true, srv_heap_);
    smp_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerCount, true, smp_heap_);
    rtv_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvCount + kFrames, false, rtv_heap_);
    dsv_inc_ = CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDsvCount, false, dsv_heap_);
    CreateHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, true, ui_heap_);
    for (uint32_t i = kRtvCount; i-- > 0;) free_rtv_.push_back(i);
    for (uint32_t i = kDsvCount; i-- > 0;) free_dsv_.push_back(i);
}

bool D3D12Backend::CreateRootSignature() {
    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 4;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    ranges[1].NumDescriptors = 4;
    D3D12_ROOT_PARAMETER params[4] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 1;
    for (int i = 0; i < 2; i++) {
        params[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2 + i].DescriptorTable.NumDescriptorRanges = 1;
        params[2 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
        params[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 4;
    rsd.pParameters = params;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> rs;
    ComPtr<ID3DBlob> err;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rs, &err))) return false;
    dev_->CreateRootSignature(0, rs->GetBufferPointer(), rs->GetBufferSize(), IID_PPV_ARGS(&root_));
    return true;
}

void D3D12Backend::CreateFrames() {
    for (auto& f : frames_) {
        dev_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.alloc));
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC bd = BufferDesc(kUploadSize);
        dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                      IID_PPV_ARGS(&f.upload));
        f.upload->Map(0, nullptr, reinterpret_cast<void**>(&f.map));
    }
    dev_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
#ifdef _WIN32
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#endif
    dev_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames_[0].alloc.Get(), nullptr, IID_PPV_ARGS(&cl_));
}

// gamma ramp as a 256 x 1 lookup
void D3D12Backend::CreateGammaLut() {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, 256, 1);
    dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                  IID_PPV_ARGS(&lut_));
}

void D3D12Backend::LoadSettings() {
    scale_ = app::RenderScale(guest_h_);
    texturedumper::Update();
    ext_ = g_extension.get();
    if (ext_) {
        ext_->Settings();
        ext_->Reset(*this);
    }
}

void D3D12Backend::Begin() {
    ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get(), smp_heap_.Get()};
    cl_->SetDescriptorHeaps(2, heaps);
    cl_->SetGraphicsRootSignature(root_.Get());
    bound_rt_ = bound_ds_ = nullptr;
    binds_ = {};
    TimeStamp(true);  // mechassault-recomp patch (overnight audit)
    GpuMark("list start");  // mechassault-recomp patch (overnight audit)
}

// mechassault-recomp patch (overnight audit): XBE_GPU_CAPTURE (see GpuMarkLabel)
void D3D12Backend::GpuMark(const char* what, uint32_t n, uint32_t bytes, const Target* t) {
    if (gm_state_ != 1 || gm_labels_.size() >= kGpuMarks) return;
    cl_->EndQuery(gm_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, uint32_t(gm_labels_.size()));
    gm_labels_.push_back({what, n, bytes, t ? t->w : 0, t ? t->h : 0, gm_draw_});
}

void D3D12Backend::GpuMarkResolve() {
    if (gm_state_ != 1) return;
    GpuMark("list end");
    uint32_t n = uint32_t(gm_labels_.size());
    if (n > gm_resolved_)
        cl_->ResolveQueryData(gm_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, gm_resolved_, n - gm_resolved_, gm_rb_.Get(),
                              uint64_t(gm_resolved_) * 8);
    gm_resolved_ = n;
}

// at a frame's start, its command list open: starts the capture, ends it a frame later, logs it once it has run
void D3D12Backend::GpuMarkFrame() {
    if (gm_state_ == 0) {
        if (gm_at_ < 0) {
            const char* v = std::getenv("XBE_GPU_CAPTURE");
            if (!v || !*v) {
                gm_state_ = 3;
                return;
            }
            gm_at_ = std::atof(v);
        }
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - gm_t0_).count() < gm_at_) return;
        D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kGpuMarks, 0};
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd = BufferDesc(uint64_t(kGpuMarks) * sizeof(uint64_t));
        void* p = nullptr;
        UINT64 freq = 0;
        if (FAILED(dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&gm_heap_))) ||
            FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&gm_rb_))) ||
            FAILED(gm_rb_->Map(0, nullptr, &p)) || FAILED(queue_->GetTimestampFrequency(&freq)) || !freq) {
            LOGR("gpu capture: no time stamps");
            gm_state_ = 3;
            return;
        }
        gm_ = static_cast<const uint64_t*>(p);
        gm_ms_ = 1000.0 / double(freq);
        gm_labels_.clear();
        gm_resolved_ = 0;
        gm_draw_ = 0;
        gm_state_ = 1;
        GpuMark("frame start");
        return;
    }
    if (gm_state_ == 1) {
        gm_state_ = 2;  // the frame's last list went in with fence_value_
        gm_fence_ = fence_value_;
        return;
    }
    if (gm_state_ != 2 || fence_->GetCompletedValue() < gm_fence_) return;
    gm_state_ = 3;
    uint32_t n = gm_resolved_;
    struct Item {
        double ms;
        uint32_t i;
    };
    std::vector<Item> items;
    std::vector<std::pair<std::string, double>> kinds;
    double total = 0, idle = 0;
    for (uint32_t i = 1; i < n; i++) {
        double ms = gm_[i] > gm_[i - 1] ? double(gm_[i] - gm_[i - 1]) * gm_ms_ : 0;
        const char* w = gm_labels_[i].what;
        if (!std::strcmp(w, "list start")) {  // the GPU waited for the CPU's next list
            idle += ms;
            continue;
        }
        total += ms;
        items.push_back({ms, i});
        auto k = std::find_if(kinds.begin(), kinds.end(), [&](const auto& e) { return e.first == w; });
        if (k == kinds.end()) kinds.push_back({w, ms});
        else k->second += ms;
    }
    std::sort(kinds.begin(), kinds.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string ks;
    for (auto& k : kinds) {
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %.3f", ks.empty() ? "" : ", ", k.first.c_str(), k.second);
        ks += b;
    }
    LOGR("gpu capture: %u marks, %u draws, %.3f ms busy, %.3f ms between lists | %s", n, gm_draw_, total, idle,
         ks.c_str());
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.ms > b.ms; });
    for (size_t k = 0; k < items.size() && k < 40; k++) {
        const GpuMarkLabel& l = gm_labels_[items[k].i];
        LOGR("gpu capture: %7.3f ms #%u %s count %u bytes %u target %ux%u (after draw %u)", items[k].ms, items[k].i,
             l.what, l.n, l.bytes, l.w, l.h, l.draw);
    }
    // the frame in order, a line per 64 marks: where the time goes over the frame
    std::string run;
    for (uint32_t i = 1; i < n; i += 64) {
        double ms = 0;
        for (uint32_t j = i; j < n && j < i + 64; j++)
            if (gm_[j] > gm_[j - 1] && std::strcmp(gm_labels_[j].what, "list start")) ms += double(gm_[j] - gm_[j - 1]) * gm_ms_;
        char b[32];
        std::snprintf(b, sizeof(b), " %.2f", ms);
        run += b;
    }
    LOGR("gpu capture: ms per 64 marks:%s", run.c_str());
    gm_heap_.Reset();
    gm_rb_.Reset();
    gm_ = nullptr;
}

// mechassault-recomp patch (overnight audit, from Breakdown's perf pass): with XBE_PERF, a time stamp at a command
// list's start or end into the frame slot's range; the pairs are summed once the slot's fence has passed
// (ReadTimeStamps)
void D3D12Backend::TimeStamp(bool start) {
    if (!diag::Perf() || ts_failed_) return;
    if (!ts_heap_) {
        D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kTimeStamps * kFrames, 0};
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd = BufferDesc(uint64_t(kTimeStamps) * kFrames * sizeof(uint64_t));
        void* p = nullptr;
        UINT64 freq = 0;
        if (FAILED(dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&ts_heap_))) ||
            FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&ts_rb_))) ||
            FAILED(ts_rb_->Map(0, nullptr, &p)) || FAILED(queue_->GetTimestampFrequency(&freq)) || !freq) {
            ts_failed_ = true;
            LOGR("perf: no GPU time stamps");
            return;
        }
        ts_ = static_cast<const uint64_t*>(p);
        ts_ms_ = 1000.0 / double(freq);
        ts_freq_ = double(freq);
        Calibrate();
    }
    Frame& f = CurrentFrame();
    if (start) {
        ts_open_ = f.ts_used + 2 <= kTimeStamps;
        if (!ts_open_) return;
    } else if (!ts_open_) {
        return;
    }
    uint32_t q = uint32_t(&f - frames_) * kTimeStamps + f.ts_used++;
    cl_->EndQuery(ts_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, q);
    if (!start) {
        cl_->ResolveQueryData(ts_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, q - 1, 2, ts_rb_.Get(), uint64_t(q - 1) * 8);
        ts_open_ = false;
        ts_pair_ = int((f.ts_used - 2) / 2);
    }
}

// the GPU and CPU clocks side by side, for the queue wait
void D3D12Backend::Calibrate() {
#ifdef _WIN32
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    qpc_freq_ = double(f.QuadPart);
    if (FAILED(queue_->GetClockCalibration(&ts_cal_gpu_, &ts_cal_cpu_))) ts_cal_cpu_ = 0;
#endif
}

// the GPU time of a frame slot whose fence has passed: the sum of its command lists' spans
void D3D12Backend::ReadTimeStamps(Frame& f) {
    if (!ts_ || f.ts_used < 2) {
        f.ts_used = 0;
        return;
    }
    if (++ts_cal_n_ % 256 == 0) Calibrate();  // the clocks drift apart slowly
    const uint64_t* t = ts_ + uint32_t(&f - frames_) * kTimeStamps;
    double ms = 0;
    for (uint32_t i = 0; i + 1 < f.ts_used; i += 2) {
        if (t[i + 1] > t[i]) ms += double(t[i + 1] - t[i]) * ts_ms_;
        uint64_t& sent = f.ts_qpc[i / 2];
        if (sent && ts_cal_cpu_ && qpc_freq_ > 0 && ts_freq_ > 0) {
            double start = double(ts_cal_cpu_) + (double(t[i]) - double(ts_cal_gpu_)) * qpc_freq_ / ts_freq_;
            double wait = (start - double(sent)) * 1000.0 / qpc_freq_;
            if (wait > -1 && wait < 1000) {
                g_perf.queued += std::max(wait, 0.0);
                g_perf.queued_max = std::max(g_perf.queued_max, wait);
                g_perf.queued_n++;
            }
        }
        sent = 0;
    }
    f.ts_used = 0;
    g_perf.gpu += ms;
    g_perf.gpu_frames++;
    g_perf.gpu_max = std::max(g_perf.gpu_max, ms);
}

void D3D12Backend::Submit(bool wait) {
    last_vsc_gpu_ = 0;
    last_dc_gpu_ = 0;
    TimeStamp(false);  // mechassault-recomp patch (overnight audit)
    GpuMarkResolve();  // mechassault-recomp patch (overnight audit)
    cl_->Close();
    Frame& f = CurrentFrame();
    ID3D12CommandList* lists[] = {cl_.Get()};
    queue_->ExecuteCommandLists(1, lists);
#ifdef _WIN32
    if (ts_pair_ >= 0 && ts_pair_ < 64) {  // mechassault-recomp patch (overnight audit): for the queue wait
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        f.ts_qpc[ts_pair_] = uint64_t(now.QuadPart);
    }
#endif
    ts_pair_ = -1;
    queue_->Signal(fence_.Get(), ++fence_value_);
    f.fence = fence_value_;
    if (wait) {
        WaitFence(fence_value_);
        f.alloc->Reset();
        f.garbage.clear();
        f.used = 0;
        f.srv = 0;
        view_sets_.clear();
        cl_->Reset(f.alloc.Get(), nullptr);
        Begin();
    }
}

// mechassault-recomp patch (overnight audit, from upstream XboxXBE-Recomp e867755): the GPU is idle after it, every report asked for
// so far is written, as a title waiting on one expects
void D3D12Backend::Flush() {
    Submit(true);
    DeliverReports();
}

void D3D12Backend::WaitFence(uint64_t value) {
#ifdef _WIN32
    fence_->SetEventOnCompletion(value, event_);
    WaitForSingleObject(event_, INFINITE);
#else
    // breakdown-recomp patch (native Linux build): no event: a null one makes the call wait
    if (value > fence_->GetCompletedValue()) fence_->SetEventOnCompletion(value, nullptr);
#endif
}

void D3D12Backend::SetFullViewport(uint32_t w, uint32_t h) {
    D3D12_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    D3D12_RECT scissor{0, 0, LONG(w), LONG(h)};
    cl_->RSSetViewports(1, &vp);
    cl_->RSSetScissorRects(1, &scissor);
    binds_ = {};
}

// one w x h colour target for a Blit, the draw's bound targets forgotten
void D3D12Backend::SetBlitTarget(D3D12_CPU_DESCRIPTOR_HANDLE rtv, uint32_t w, uint32_t h) {
    cl_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    SetFullViewport(w, h);
}

D3D12Backend::Alloc D3D12Backend::Upload(uint64_t size, uint64_t align) {
    Frame& f = CurrentFrame();
    g_perf.upload += size;
    uint64_t o = (f.used + align - 1) & ~(align - 1);
    if (o + size <= kUploadSize) {
        f.used = o + size;
        return {f.upload.Get(), o, f.map + o, f.upload->GetGPUVirtualAddress() + o};
    }
    // too big for the ring: a buffer of its own, released with the frame
    g_perf.overflow++;
    ComPtr<ID3D12Resource> r;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
    constexpr uint64_t kOwnAlign = 0x10000;  // a committed buffer's size granularity
    D3D12_RESOURCE_DESC bd = BufferDesc((size + kOwnAlign - 1) & ~(kOwnAlign - 1));
    dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                  IID_PPV_ARGS(&r));
    uint8_t* p = nullptr;
    r->Map(0, nullptr, reinterpret_cast<void**>(&p));
    f.garbage.push_back(r);
    return {r.Get(), 0, p, r->GetGPUVirtualAddress()};
}

uint32_t D3D12Backend::AllocSrvSlots(uint32_t n) {
    Frame& f = CurrentFrame();
    const uint32_t per = kSrvCount / kFrames;
    if (f.srv + n > per) {
        LOG_FIRST(4, "d3d12: descriptor ring wrapped within a frame");
        f.srv = 0;
        view_sets_.clear();
    }
    uint32_t i = uint32_t(frame_ % kFrames) * per + f.srv;
    f.srv += n;
    return i;
}

void D3D12Backend::Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES want) {
    if (cur == want) return;
    g_perf.barriers++;  // mechassault-recomp patch (overnight audit): counted for the perf log
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = cur;
    b.Transition.StateAfter = want;
    cl_->ResourceBarrier(1, &b);
    cur = want;
}

// a resized target gives back its view and its resources
void D3D12Backend::ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it) {
    if (bound_rt_ == &it->second || bound_ds_ == &it->second) bound_rt_ = bound_ds_ = nullptr;
    (it->second.depth ? free_dsv_ : free_rtv_).push_back(it->second.view);
    CurrentFrame().garbage.push_back(it->second.res);
    if (it->second.fb) CurrentFrame().garbage.push_back(it->second.fb);
    targets_.erase(it);
}

// the host texture of a new target, at render scale or the extension's
bool D3D12Backend::CreateTargetResource(Target& t, const Surface& s) {
    float sc = scale_;
    if (ext_) ext_->MakeTarget(s, t.depth, t.gw, t.gh, sc, t.fmt);
    t.w = std::max(1u, uint32_t(std::lround(t.gw * sc)));
    t.h = std::max(1u, uint32_t(std::lround(t.gh * sc)));
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_UNKNOWN, t.w, t.h);
    D3D12_CLEAR_VALUE cv{};
    if (t.depth) {
        td.Format = kDepthTypeless;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        cv.Format = kDepthFormat;
        cv.DepthStencil.Depth = kDepthFar;
        t.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    } else {
        td.Format = t.fmt;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        cv.Format = td.Format;
        t.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    return SUCCEEDED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, t.state, &cv,
                                                   IID_PPV_ARGS(&t.res)));
}

// a view from the free pool, cleared; false when the pool is empty
bool D3D12Backend::CreateTargetView(Target& t) {
    auto& pool = t.depth ? free_dsv_ : free_rtv_;
    if (pool.empty()) return false;
    t.view = pool.back();
    pool.pop_back();
    if (t.depth) {
        D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = kDepthFormat;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        dev_->CreateDepthStencilView(t.res.Get(), &dv, Cpu(dsv_heap_.Get(), t.view, dsv_inc_));
        cl_->ClearDepthStencilView(Cpu(dsv_heap_.Get(), t.view, dsv_inc_),
                                   D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, kDepthFar, 0, 0, nullptr);
        GpuMark("clear new depth");  // mechassault-recomp patch (overnight audit)
    } else {
        dev_->CreateRenderTargetView(t.res.Get(), nullptr, Cpu(rtv_heap_.Get(), t.view, rtv_inc_));
        float black[4] = {0, 0, 0, 0};
        cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), black, 0, nullptr);
        GpuMark("clear new target");  // mechassault-recomp patch (overnight audit)
    }
    return true;
}

// targets_ key of a surface's colour or depth target
uint64_t TargetMapKey(uint32_t data, bool depth) { return uint64_t(data) << 1 | (depth ? 1 : 0); }

// a smaller depth surface's console size, above the address bits
constexpr int kKeyWidthShift = 34;
constexpr int kKeyHeightShift = 48;

// a smaller depth surface laid on the depth buffer's memory is a target of its own
uint64_t D3D12Backend::SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const {
    uint64_t key = TargetMapKey(data, depth);
    bool small_depth = depth && (gw != guest_w_ || gh != guest_h_);
    if (!small_depth) return key;
    return key | uint64_t(gw) << kKeyWidthShift | uint64_t(gh) << kKeyHeightShift;
}

// alt: the extension's bits of the key
D3D12Backend::TargetSlot D3D12Backend::FindTargetSlot(const Surface& s, bool depth, uint64_t alt) {
    TargetSlot slot;
    slot.data = mem::VirtualFromPhysical(s.data);
    SurfaceSize(s, slot.gw, slot.gh);
    slot.key = SizedTargetKey(slot.data, depth, slot.gw, slot.gh) | alt;
    slot.it = targets_.find(slot.key);
    slot.sized = slot.it != targets_.end() && slot.it->second.gw == slot.gw && slot.it->second.gh == slot.gh;
    return slot;
}

// the surface's target at its size, null when there is none
Target* D3D12Backend::FindTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint64_t alt = 0;
    if (ext_ && !ext_->TargetKey(s, depth, alt)) return nullptr;
    TargetSlot slot = FindTargetSlot(s, depth, alt);
    if (!slot.sized) return nullptr;
    UpdateTargetUsed(slot.data);
    return &slot.it->second;
}

// the surface's target, made again at its size when that changed
Target* D3D12Backend::EnsureTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint64_t alt = 0;
    if (ext_ && !ext_->TargetKey(s, depth, alt)) return nullptr;
    TargetSlot slot = FindTargetSlot(s, depth, alt);
    UpdateTargetUsed(slot.data);
    if (slot.sized) return &slot.it->second;
    // breakdown-recomp patch: the other size steps aside, and one set aside for this size comes back
    if (slot.it != targets_.end()) {
        Target& cur = slot.it->second;
        auto back = aside_.find(AsideKey(slot.data, depth, slot.gw, slot.gh));
        if (back != aside_.end() || aside_.size() < 64) {
            if (bound_rt_ == &cur || bound_ds_ == &cur) bound_rt_ = bound_ds_ = nullptr;
            Target keep = std::move(cur);
            targets_.erase(slot.it);
            if (back != aside_.end()) {
                Target t = std::move(back->second);
                aside_.erase(back);
                aside_[AsideKey(keep.data, keep.depth, keep.gw, keep.gh)] = std::move(keep);
                t.epoch = DirtyEpoch(slot.data);
                t.sig = MemSig(slot.data, t.bytes);
                auto& ref = targets_[slot.key] = std::move(t);
                return &ref;
            }
            aside_[AsideKey(keep.data, keep.depth, keep.gw, keep.gh)] = std::move(keep);
        } else {
            ReleaseTarget(slot.it);
        }
    }
    Target t;
    t.depth = depth;
    t.gw = slot.gw;
    t.gh = slot.gh;
    if (!CreateTargetResource(t, s)) return nullptr;
    g_perf.targets++;
    // an empty pool drops the new resource with t
    if (!CreateTargetView(t)) return nullptr;
    t.data = slot.data;
    t.bytes = GuestPitch(slot.gw) * slot.gh;
    if (depth) t.bytes = slot.gw * slot.gh * 4;
    t.epoch = DirtyEpoch(slot.data);
    t.sig = MemSig(slot.data, t.bytes);
    auto& ref = targets_[slot.key] = std::move(t);
    if (depth && slot.gw >= 640) pipes::SetScale(float(ref.w) / ref.gw);  // mechassault-recomp patch: pipeline recipes
    return &ref;
}

void D3D12Backend::UpdateTargetUsed(uint32_t data) {
    for (const UsedTarget& u : recent_used_) {
        if (u.data == data && u.frame == frame_) return;
    }
    target_used_[data] = frame_;
    recent_used_[recent_used_next_++ % recent_used_.size()] = {data, frame_};
}

bool D3D12Backend::BindTargets(const State& s) {
    Target* rt = EnsureTarget(s.rt, false);
    Target* ds = s.rs[kRsZEnable] || s.rs[kRsStencilEnable] ? EnsureTarget(s.zs, true) : nullptr;
    if (rt && ds && (rt->w != ds->w || rt->h != ds->h)) ds = nullptr;
    if (!rt && !ds) return false;
    if (rt) {
        if (LatchCpuWrite(*rt)) UploadTarget(*rt, s.rt);
        Transition(rt->res.Get(), rt->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        rt->drawn = true;
    }
    if (ds) {
        Transition(ds->res.Get(), ds->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ds->drawn = true;
    }
    if (rt != bound_rt_ || ds != bound_ds_) {
        D3D12_CPU_DESCRIPTOR_HANDLE rh = rt ? Cpu(rtv_heap_.Get(), rt->view, rtv_inc_) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        D3D12_CPU_DESCRIPTOR_HANDLE dh = ds ? Cpu(dsv_heap_.Get(), ds->view, dsv_inc_) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        cl_->OMSetRenderTargets(rt ? 1 : 0, rt ? &rh : nullptr, FALSE, ds ? &dh : nullptr);
        g_perf.rt_binds++;  // mechassault-recomp patch (overnight audit): counted for the perf log
        bound_rt_ = rt;
        bound_ds_ = ds;
    }
    return true;
}

constexpr uint64_t kDepthCopyKey = ~0ull;  // DepthCopy's pipeline in blit_psos_

// DepthCopy's pipeline, kept in blit_psos_: writes depth only, always passing; null when it can't be made
ID3D12PipelineState* D3D12Backend::EnsureDepthCopyPipeline() {
    auto& pso = blit_psos_[kDepthCopyKey];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(kDepthHlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(kDepthHlsl, "psmain", "ps_5_0", h);
    if (!vs || !ps) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature = root_.Get();
    p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    p.SampleMask = UINT_MAX;
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    p.RasterizerState.DepthClipEnable = TRUE;
    p.DepthStencilState.DepthEnable = TRUE;
    p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.DSVFormat = kDepthFormat;
    p.SampleDesc.Count = 1;
    if (FAILED(dev_->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

// src's depth drawn into dst's depth buffer
void D3D12Backend::DrawDepthCopy(Target& src, Target& dst, ID3D12PipelineState* pso) {
    if (cap_) fprintf(cap_, "%04u depth copy %08X to %08X\n", cap_i_++, src.data, dst.data);
    Transition(src.res.Get(), src.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(dst.res.Get(), dst.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    D3D12_CPU_DESCRIPTOR_HANDLE dh = Cpu(dsv_heap_.Get(), dst.view, dsv_inc_);
    cl_->OMSetRenderTargets(0, nullptr, FALSE, &dh);
    SetFullViewport(dst.w, dst.h);
    uint32_t slot = AllocSrvSlots(1);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = kDepthRead;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(src.res.Get(), &sv, Cpu(srv_heap_.Get(), slot, srv_inc_));
    Alloc cb = Upload(256, 256);
    DrawFullScreen(pso, cb.gpu, slot);
    dst.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

// a depth buffer drawn as colour into another depth buffer's memory: copied as depth
bool D3D12Backend::DepthCopy(const State& s) {
    TextureDesc d;
    if (!s.rt.header || !s.textures[0] || !Describe(s.textures[0], d) || Format(d.format).depth || d.cube ||
        d.depth != 1) {
        return false;
    }
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(s.rt, gw, gh);
    auto di = targets_.find(SizedTargetKey(mem::VirtualFromPhysical(s.rt.data), true, gw, gh));
    auto si = targets_.find(SizedTargetKey(d.data, true, d.width, d.height));
    if (di == targets_.end() || si == targets_.end() || di == si) return false;
    Target& dst = di->second;
    Target& src = si->second;
    ID3D12PipelineState* pso = EnsureDepthCopyPipeline();
    if (!pso) return false;
    DrawDepthCopy(src, dst, pso);
    return true;
}

// the pixels the CPU changed since the last Sync, opaque, the rest 0; t.read takes them
std::vector<uint8_t> LatchCpuChanges(Target& t) {
    std::vector<uint8_t> px(t.read.size(), 0);
    uint32_t guest_pitch = GuestPitch(t.gw);
    const uint8_t* guest = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++) {
        for (uint32_t x = 0; x < t.gw; x++) {
            const uint8_t* c = guest + size_t(y) * guest_pitch + x * 4;
            size_t i = (size_t(y) * t.gw + x) * 4;
            if (!std::memcmp(c, &t.read[i], 4)) continue;
            std::memcpy(&t.read[i], c, 4);
            std::memcpy(&px[i], c, 3);
            px[i + 3] = 255;
        }
    }
    return px;
}

// BGRA pixels into a new w x h texture, left as a shader resource
ComPtr<ID3D12Resource> D3D12Backend::CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w,
                                                        uint32_t h) {
    ComPtr<ID3D12Resource> tex;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, w, h);
    dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                  IID_PPV_ARGS(&tex));
    uint32_t row = UploadPitch(w * 4);
    Alloc a = Upload(uint64_t(row) * h, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    for (uint32_t y = 0; y < h; y++) std::memcpy(a.cpu + size_t(y) * row, &px[size_t(y) * pitch], w * 4);
    D3D12_TEXTURE_COPY_LOCATION dst{tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION src{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    src.PlacedFootprint.Offset = a.off;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, w, h, 1, row};
    cl_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    GpuMark("pixel texture");  // mechassault-recomp patch (overnight audit)
    D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COPY_DEST;
    Transition(tex.Get(), st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return tex;
}

// CPU pixels of a color surface into its host target, scaled
void D3D12Backend::UploadTarget(Target& t, const Surface& s) {
    g_perf.rtups++;
    TextureDesc d;
    if (!Describe(s.header, d) || Format(d.format).depth) return;
    std::vector<uint8_t> px;
    uint32_t pitch;
    // after a Sync only the pixels the CPU changed go over the picture, which stays at render scale
    bool over = !t.drawn && d.width == t.gw && d.height == t.gh && t.read.size() == size_t(t.gw) * t.gh * 4;
    if (over) {
        LOG_FIRST(4, "d3d12: CPU pixels drawn over target %08X", t.data);
        pitch = t.gw * 4;
        px = LatchCpuChanges(t);
    } else {
        DecodeLevel(d, 0, 0, static_cast<const uint8_t*>(kernel::HostPtr(d.data)), nullptr, px, pitch);
    }
    ComPtr<ID3D12Resource> tex = CreatePixelTexture(px, pitch, d.width, d.height);
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    SetBlitTarget(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), t.w, t.h);
    float uv[4] = {0, 0, 1, 1};
    float mul = 1 / t.range;
    Blit(tex.Get(), kBgra, uv, {.alpha = true, .mul = mul, .rtv = t.fmt, .over = over});
    CurrentFrame().garbage.push_back(tex);
    t.epoch = DirtyEpoch(t.data);
    t.sig = MemSig(t.data, t.bytes);
}

// samplers_ key of the full screen passes' samplers, apart from the stage samplers' hashed keys
constexpr uint64_t kBlitSamplerKey = 0xB117;

// four clamp samplers: linear at slot 0, point at slots 1 to 3
uint32_t D3D12Backend::EnsureBlitSamplers() {
    uint64_t key = kBlitSamplerKey;
    auto it = samplers_.find(key);
    uint32_t si;
    if (it == samplers_.end()) {
        if (smp_used_ + 4 > kSamplerCount) {
            samplers_.clear();
            smp_used_ = 0;
        }
        si = smp_used_;
        smp_used_ += 4;
        for (int i = 0; i < 4; i++) {
            D3D12_SAMPLER_DESC sd{};
            sd.Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sd.MaxLOD = D3D12_FLOAT32_MAX;
            dev_->CreateSampler(&sd, Cpu(smp_heap_.Get(), si + i, smp_inc_));
        }
        samplers_[key] = si;
    } else {
        si = it->second;
    }
    return si;
}

// the full screen triangle: cb at b0 and b1, views at srv_slot; without a sampler slot EnsureBlitSamplers gives it
void D3D12Backend::DrawFullScreen(ID3D12PipelineState* pso, D3D12_GPU_VIRTUAL_ADDRESS cb, uint32_t srv_slot,
                                  std::optional<uint32_t> sampler_slot) {
    binds_ = {};
    cl_->SetPipelineState(pso);
    cl_->SetGraphicsRootConstantBufferView(0, cb);
    cl_->SetGraphicsRootConstantBufferView(1, cb);
    cl_->SetGraphicsRootDescriptorTable(2, Gpu(srv_heap_.Get(), srv_slot, srv_inc_));
    // without a slot the passes take the blit samplers, looked up at this point as they always were
    uint32_t si = sampler_slot ? *sampler_slot : EnsureBlitSamplers();
    cl_->SetGraphicsRootDescriptorTable(3, Gpu(smp_heap_.Get(), si, smp_inc_));
    cl_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl_->DrawInstanced(3, 1, 0, 0);
    GpuMark("full screen pass");  // mechassault-recomp patch (overnight audit)
}

void D3D12Backend::Blit(ID3D12Resource* src, DXGI_FORMAT fmt, const float uvrect[4], const BlitOptions& o) {
    uint32_t slot = AllocSrvSlots(2);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = fmt;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    dev_->CreateShaderResourceView(src, &sv, Cpu(srv_heap_.Get(), slot, srv_inc_));
    sv.Format = kBgra;
    dev_->CreateShaderResourceView(lut_.Get(), &sv, Cpu(srv_heap_.Get(), slot + 1, srv_inc_));
    uint32_t si = EnsureBlitSamplers();
    Alloc cb = Upload(256, 256);
    float c[8] = {uvrect[0], uvrect[1], uvrect[2], uvrect[3],
                  o.gamma ? 1.0f : 0.0f, o.alpha ? 1.0f : 0.0f, float(o.taps), o.mul};
    std::memcpy(cb.cpu, c, sizeof(c));
    DrawFullScreen(EnsureBlitPipeline(o.rtv, o.over), cb.gpu, slot, si);
}

// breakdown-recomp patch: compiled shaders are kept on disk (runtime\shaders\<hash>.dxbc). D3DCompile takes
// milliseconds a shader and a new scene's first frames ask for dozens, which showed as stalls at scene changes; from
// the second run on they load instead. Empty when the folder cannot be made: no disk cache.
namespace {
const std::filesystem::path& ShaderCacheDir() {
    static const std::filesystem::path dir = [] {
        std::filesystem::path p = app::Paths().runtime / "shaders";
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return ec ? std::filesystem::path() : p;
    }();
    return dir;
}

std::filesystem::path ShaderCacheFile(uint64_t hash) {
    if (ShaderCacheDir().empty()) return {};
    char name[40];
    std::snprintf(name, sizeof(name), "%016llx.dxbc", static_cast<unsigned long long>(hash));
    return ShaderCacheDir() / name;
}

// one source can hold several entry points
uint64_t SourceHash(const std::string& src, const char* entry, const char* profile) {
    uint64_t profile_seed = Hash(profile, std::strlen(profile));
    uint64_t entry_seed = Hash(entry, std::strlen(entry), profile_seed);
    return Hash(src.data(), src.size(), entry_seed);
}

// written aside and renamed: a second instance, another thread or a crash never leaves half a file under the real name
void WriteShaderCache(const std::filesystem::path& cached, ID3DBlob* code) {
    std::filesystem::path tmp = cached;
    tmp += L".tmp" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetCurrentThreadId());
    if (FILE* f = _wfopen(tmp.c_str(), L"wb")) {
        bool ok = std::fwrite(code->GetBufferPointer(), 1, code->GetBufferSize(), f) == code->GetBufferSize();
        ok = std::fclose(f) == 0 && ok;
        std::error_code ec;
        if (ok) std::filesystem::rename(tmp, cached, ec);
        if (!ok || ec) std::filesystem::remove(tmp, ec);
    }
}

// breakdown-recomp patch: shaders compiled ahead, on worker threads, into the disk cache. A vertex program's shader is
// large (a skinned mesh's is 15 to 20 KB of HLSL) and took 0.3 to 0.5 s to compile under Proton on a Steam Deck, which
// froze a first visit to an area for seconds as its draws met them one by one. The title hands its programs to
// CreateVertexShader while it loads, so the shader its draws will most likely need is built from there
// (PrecompileVertexProgram). A draw whose shader is still queued takes it back and compiles it itself; one whose shader
// is being compiled waits for it, then reads it from the disk cache like any other.
namespace ahead {
struct Job {
    std::string src;
    const char* entry = nullptr;
    const char* profile = nullptr;
};
std::mutex g_m;
std::condition_variable g_work, g_done;
std::deque<uint64_t> g_queue;              // in order; hashes no longer in g_jobs were taken back
std::unordered_map<uint64_t, Job> g_jobs;  // queued
std::unordered_set<uint64_t> g_running;    // being compiled
std::unordered_set<uint64_t> g_seen;       // handed in this run, so the same source is never queued twice
uint32_t g_threads = 0;
// the batch since the queue was last empty, logged when it empties
uint32_t g_built = 0, g_failed = 0, g_taken = 0, g_waited = 0;
double g_build_ms = 0, g_wait_ms = 0;
PerfClock::time_point g_batch_start;

void LogBatchLocked() {
    if (!g_queue.empty() || !g_running.empty() || g_built + g_failed + g_taken == 0) return;
    LOGR("d3d12: shaders compiled ahead: %u in %.0f ms on %u threads (%.0f ms of compiling, %u failed), %u taken back "
         "by draws, %u draws waited %.0f ms",
         g_built, PerfMs(g_batch_start), g_threads, g_build_ms, g_failed, g_taken, g_waited, g_wait_ms);
    g_built = g_failed = g_taken = g_waited = 0;
    g_build_ms = g_wait_ms = 0;
}

void Worker() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        uint64_t hash;
        Job job;
        {
            std::unique_lock lock(g_m);
            g_work.wait(lock, [] { return !g_queue.empty(); });
            hash = g_queue.front();
            g_queue.pop_front();
            auto it = g_jobs.find(hash);
            if (it == g_jobs.end()) {  // taken back by a draw
                LogBatchLocked();
                continue;
            }
            job = std::move(it->second);
            g_jobs.erase(it);
            g_running.insert(hash);
        }
        auto t0 = PerfClock::now();
        ComPtr<ID3DBlob> code, err;
        HRESULT hr = D3DCompile(job.src.data(), job.src.size(), nullptr, nullptr, nullptr, job.entry, job.profile,
                                D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
        if (SUCCEEDED(hr)) WriteShaderCache(ShaderCacheFile(hash), code.Get());
        double ms = PerfMs(t0);
        {
            std::lock_guard lock(g_m);
            g_running.erase(hash);
            (SUCCEEDED(hr) ? g_built : g_failed)++;
            g_build_ms += ms;
            LogBatchLocked();
        }
        g_done.notify_all();
    }
}

// hands a source to the workers unless this run has seen it or the disk cache has it
void Enqueue(std::string src, const char* entry, const char* profile) {
    if (ShaderCacheDir().empty()) return;
    uint64_t hash = SourceHash(src, entry, profile);
    {
        std::lock_guard lock(g_m);
        if (!g_seen.insert(hash).second) return;
    }
    std::error_code ec;
    if (std::filesystem::exists(ShaderCacheFile(hash), ec)) return;
    {
        std::lock_guard lock(g_m);
        if (!g_threads) {
            unsigned hc = std::thread::hardware_concurrency();
            g_threads = hc >= 16 ? 4 : hc >= 8 ? 3 : hc >= 4 ? 2 : 1;  // the Steam Deck (8): 3
            for (uint32_t i = 0; i < g_threads; i++) std::thread(Worker).detach();
        }
        if (g_queue.empty() && g_running.empty()) g_batch_start = PerfClock::now();
        g_jobs.emplace(hash, Job{std::move(src), entry, profile});
        g_queue.push_back(hash);
    }
    g_work.notify_one();
}

// a draw needs this shader now: take it back from the queue (the caller compiles it), or wait until a worker has
// written it to the disk cache
void Claim(uint64_t hash) {
    std::unique_lock lock(g_m);
    if (g_jobs.erase(hash)) {
        g_taken++;
        return;
    }
    if (!g_running.count(hash)) return;
    auto t0 = PerfClock::now();
    g_done.wait(lock, [&] { return !g_running.count(hash); });
    g_waited++;
    g_wait_ms += PerfMs(t0);
}

// a pipeline worker needs this shader: wait while it is queued or being compiled (false: stopped waiting at exit)
void WaitFor(uint64_t hash, const std::atomic<bool>& stop) {
    std::unique_lock lock(g_m);
    while ((g_jobs.count(hash) || g_running.count(hash)) && !stop)
        g_done.wait_for(lock, std::chrono::milliseconds(100));
}

// a shader's compiled code from the disk cache, null when it is not there
ComPtr<ID3DBlob> ReadCached(uint64_t hash) {
    std::filesystem::path cached = ShaderCacheFile(hash);
    ComPtr<ID3DBlob> code;
    if (cached.empty()) return code;
    if (FILE* f = _wfopen(cached.c_str(), L"rb")) {
        std::fseek(f, 0, SEEK_END);
        long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (size <= 0 || FAILED(D3DCreateBlob(SIZE_T(size), &code)) ||
            std::fread(code->GetBufferPointer(), 1, size_t(size), f) != size_t(size))
            code.Reset();
        std::fclose(f);
    }
    return code;
}
}  // namespace ahead
}  // namespace

// breakdown-recomp patch: the programs this run has seen, by EnsureProgramHash's hash, so a recipe can make its vertex
// shader again from the program hash it recorded (the program itself, the title's code, is never written anywhere)
std::mutex g_programs_m;
std::unordered_map<uint64_t, std::shared_ptr<const std::vector<uint32_t>>> g_programs;

std::shared_ptr<const std::vector<uint32_t>> FindProgram(uint64_t hash) {
    std::lock_guard lock(g_programs_m);
    auto it = g_programs.find(hash);
    return it == g_programs.end() ? nullptr : it->second;
}

void PrecompileVertexProgramNow(const VertexShader& vs) {
    if (vs.program.empty()) return;
    uint64_t hash = Hash(vs.program.data(), vs.program.size() * 4) | 1;  // as EnsureProgramHash
    {
        std::lock_guard lock(g_programs_m);
        auto& p = g_programs[hash];
        if (!p) p = std::make_shared<const std::vector<uint32_t>>(vs.program);
    }
    // with recipes, the shaders they recorded for this program are built instead (none: the program is likely unused)
    if (pipes::ProgramSeen(hash)) return;
    uint16_t regs;
    uint64_t decode;
    if (!PredictInputs(vs, regs, decode)) return;
    // as EnsureVertexShader builds a program's shader for a draw that is neither a screen quad nor point sprites
    ahead::Enqueue(ReversedDepthHlsl(VertexProgramHlsl(vs.program, regs, decode)), "main", "vs_5_0");
}

ID3DBlob* D3D12Backend::Compile(const std::string& src, const char* entry, const char* profile, uint64_t& hash) {
    hash = SourceHash(src, entry, profile);
    auto it = blobs_.find(hash);
    if (it != blobs_.end()) return it->second.Get();
    ahead::Claim(hash);
    // breakdown-recomp patch: XBE_SHADER_SOURCES=<folder> writes each new source there as <hash>.hlsl, its entry
    // point and profile on the first line, to check them all with another compiler (Wine's, which Proton uses)
    static const char* sources = std::getenv("XBE_SHADER_SOURCES");
    if (sources && *sources) {
        char name[48];
        std::snprintf(name, sizeof(name), "%016llx.hlsl", static_cast<unsigned long long>(hash));
        std::filesystem::path p = std::filesystem::path(sources) / name;
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) {
            std::filesystem::create_directories(sources, ec);
            std::ofstream(p, std::ios::binary) << "// " << entry << " " << profile << "\n" << src;
        }
    }
    ComPtr<ID3DBlob> code;
    std::filesystem::path cached = ShaderCacheFile(hash);
    if (!cached.empty()) {
        if (FILE* f = _wfopen(cached.c_str(), L"rb")) {
            std::fseek(f, 0, SEEK_END);
            long size = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (size > 0 && SUCCEEDED(D3DCreateBlob(SIZE_T(size), &code)) &&
                std::fread(code->GetBufferPointer(), 1, size_t(size), f) == size_t(size)) {
                std::fclose(f);
                g_perf.shaders_cached++;
                blobs_[hash] = code;
                return code.Get();
            }
            std::fclose(f);
            code.Reset();
        }
    }
    ComPtr<ID3DBlob> err;
    PerfScope perf_compile{g_perf.compile};
    g_perf.shaders++;
    HRESULT hr = D3DCompile(src.data(), src.size(), nullptr, nullptr, nullptr, entry, profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
    if (FAILED(hr)) {
        LOGE("d3d12: %s compile failed: %s", profile, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        LOGE("%s", src.c_str());
        blobs_[hash] = nullptr;
        return nullptr;
    }
    if (!cached.empty()) WriteShaderCache(cached, code.Get());
    if (diag::Perf())  // breakdown-recomp patch: which shaders a draw still had to wait for
        LOGR("perf: compiled %s %016llx at the draw, %zu bytes of HLSL, %.1f ms", profile,
             static_cast<unsigned long long>(hash), src.size(), PerfMs(perf_compile.t));
    blobs_[hash] = code;
    return code.Get();
}

// a full screen pass's pipeline: solid, no culling, one target, writing all channels; callers set the blend
D3D12_GRAPHICS_PIPELINE_STATE_DESC D3D12Backend::FullScreenPipelineDesc(ID3DBlob* vs, ID3DBlob* ps,
                                                                        DXGI_FORMAT rtv) const {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_.Get();
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = rtv;
    d.SampleDesc.Count = 1;
    return d;
}

ID3D12PipelineState* D3D12Backend::EnsureBlitPipeline(DXGI_FORMAT rtv, bool over) {
    auto& pso = blit_psos_[uint64_t(rtv) | uint64_t(over) << 32];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(kBlitHlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(kBlitHlsl, "psmain", "ps_5_0", h);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = FullScreenPipelineDesc(vs, ps, rtv);
    if (over) {
        auto& blend = d.BlendState.RenderTarget[0];
        // premultiplied colour, the target keeps its alpha
        blend.BlendEnable = TRUE;
        blend.SrcBlend = D3D12_BLEND_ONE;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        blend.SrcBlendAlpha = D3D12_BLEND_ZERO;
        blend.DestBlendAlpha = D3D12_BLEND_ONE;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));
    return pso.Get();
}

// Pass's pipeline for the shader, kept in blit_psos_; null when it can't be made
ID3D12PipelineState* D3D12Backend::EnsurePassPipeline(const char* hlsl, const char* entry, DXGI_FORMAT rtv,
                                                      float blend) {
    uint64_t seed = uint64_t(rtv) << 1 | (blend >= 0 ? 1 : 0);
    uint64_t source_seed = Hash(hlsl, std::strlen(hlsl), seed);
    auto& pso = blit_psos_[Hash(entry, std::strlen(entry), source_seed)];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(hlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(hlsl, entry, "ps_5_0", h);
    if (!vs || !ps) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = FullScreenPipelineDesc(vs, ps, rtv);
    if (blend >= 0) {
        auto& b = d.BlendState.RenderTarget[0];
        b.BlendEnable = TRUE;
        b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_BLEND_FACTOR;
        b.DestBlend = b.DestBlendAlpha = D3D12_BLEND_INV_BLEND_FACTOR;
        b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

void D3D12Backend::Pass(const char* hlsl, const char* entry, DXGI_FORMAT rtv, D3D12_CPU_DESCRIPTOR_HANDLE rh,
                        uint32_t w, uint32_t h, ID3D12Resource* const src[3], const DXGI_FORMAT fmt[3],
                        const float p[8], float blend) {
    ID3D12PipelineState* pso = EnsurePassPipeline(hlsl, entry, rtv, blend);
    if (!pso) return;
    uint32_t slot = AllocSrvSlots(4);
    for (int i = 0; i < 4; i++) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = i < 3 && src[i] ? fmt[i] : kBgra;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        dev_->CreateShaderResourceView(i < 3 ? src[i] : nullptr, &sv, Cpu(srv_heap_.Get(), slot + i, srv_inc_));
    }
    Alloc cb = Upload(256, 256);
    std::memcpy(cb.cpu, p, 8 * sizeof(float));
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    SetFullViewport(w, h);
    if (blend >= 0) {
        float f[4] = {blend, blend, blend, blend};
        cl_->OMSetBlendFactor(f);
        binds_ = {};
    }
    DrawFullScreen(pso, cb.gpu, slot);
    bound_rt_ = bound_ds_ = nullptr;
}

// a copy of the target to read while drawing to it
ID3D12Resource* D3D12Backend::Feedback(Target& t) {
    if (!t.fb) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC td = t.res->GetDesc();
        td.Flags = D3D12_RESOURCE_FLAG_NONE;
        t.fb_state = D3D12_RESOURCE_STATE_COPY_DEST;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, t.fb_state, nullptr,
                                                 IID_PPV_ARGS(&t.fb)))) {
            return nullptr;
        }
    }
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(t.fb.Get(), t.fb_state, D3D12_RESOURCE_STATE_COPY_DEST);
    cl_->CopyResource(t.fb.Get(), t.res.Get());
    GpuMark("feedback copy");  // mechassault-recomp patch (overnight audit)
    Transition(t.fb.Get(), t.fb_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return t.fb.Get();
}

// the key's vertex attributes, ATTR0 to ATTR15 in register order; returns how many
uint32_t FillInputLayout(const PsoKey& k, D3D12_INPUT_ELEMENT_DESC el[16]) {
    uint32_t n = 0;
    for (uint32_t r = 0; r < 16; r++) {
        if (!((k.regs >> r) & 1)) continue;
        uint32_t e = k.elements[r];
        el[n++] = {"ATTR", r, DXGI_FORMAT(e & 0xFF), (e >> 8) & 0xFF, e >> 16,
                   D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    }
    return n;
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyType(uint32_t topo) {
    switch (topo) {
        case 0: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case 1: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        default: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

constexpr uint32_t kFillWireframe = 0x1B01;  // D3DFILL_WIREFRAME
constexpr uint32_t kCullCw = 0x900;          // D3DCULL_CW

// a D3DCMP test on reversed depth: less and greater trade places
D3D12_COMPARISON_FUNC ReversedCmp(uint32_t v) {
    static const uint8_t mirror[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    return D3D12_COMPARISON_FUNC(mirror[Cmp(v) - 1] + 1);
}

void FillDepthStencilDesc(const PsoKey& k, D3D12_DEPTH_STENCIL_DESC& ds) {
    ds.DepthEnable = k.zen;
    ds.DepthWriteMask = k.zwrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = ReversedCmp(k.zfunc);
    ds.StencilEnable = k.sten;
    ds.StencilReadMask = UINT8(k.smask);
    ds.StencilWriteMask = UINT8(k.swmask);
    D3D12_DEPTH_STENCILOP_DESC so{StencilOp(k.sfail), StencilOp(k.szfail), StencilOp(k.spass), Cmp(k.sfunc)};
    ds.FrontFace = ds.BackFace = so;
}

// everything of the pipeline but its input layout
void FillPipelineDescWith(ID3D12RootSignature* root, const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps,
                          D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);

void D3D12Backend::FillPipelineDesc(const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps,
                                    D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) const {
    FillPipelineDescWith(root_.Get(), k, vs, ps, d);
}

// breakdown-recomp patch: FillPipelineDesc for a root signature given, so pipeline workers can use it
void FillPipelineDescWith(ID3D12RootSignature* root, const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps,
                          D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    d.pRootSignature = root;
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    auto& b = d.BlendState.RenderTarget[0];
    b.BlendEnable = k.blend;
    b.SrcBlend = Blend(k.src, false);
    b.DestBlend = Blend(k.dst, false);
    b.BlendOp = BlendOp(k.op);
    b.SrcBlendAlpha = Blend(k.src, true);
    b.DestBlendAlpha = Blend(k.dst, true);
    b.BlendOpAlpha = BlendOp(k.op);
    b.RenderTargetWriteMask = UINT8(k.wmask);
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = k.fill == kFillWireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = k.cull ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = k.ccw;
    d.RasterizerState.DepthBias = k.zbias;
    d.RasterizerState.SlopeScaledDepthBias = k.zslope;
    d.RasterizerState.DepthClipEnable = TRUE;
    FillDepthStencilDesc(k, d.DepthStencilState);
    d.PrimitiveTopologyType = TopologyType(k.topo);
    d.NumRenderTargets = k.has_rt ? 1 : 0;
    d.RTVFormats[0] = k.has_rt ? DXGI_FORMAT(k.rtfmt) : DXGI_FORMAT_UNKNOWN;
    d.DSVFormat = k.has_ds ? kDepthFormat : DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
}

// A point sprite is a square of the program's point size in console pixels (oPts, which SpriteSizeHlsl passes in
// tc3.x) with the sprite's coordinates across it, 0 to 1 from the top left, as the console makes them for stage 3.
std::string SpriteHlsl() {
    std::string s = PointHlsl();
    s.erase(s.find("[maxvertexcount"));
    return s + R"([maxvertexcount(4)]
void main(point VOut v[1], inout TriangleStream<VOut> strip) {
    float2 half_size = v[0].tc3.x * v[0].pos.w / surf.xy;  // in clip units, the target spans 2 across surf.xy pixels
    for (int i = 0; i < 4; i++) {
        VOut o = v[0];
        float2 corner = float2(i & 1, i >> 1);
        o.pos.x += (corner.x * 2 - 1) * half_size.x;
        o.pos.y -= (corner.y * 2 - 1) * half_size.y;
        o.tc0 = float4(corner, 0, 1);  // stage 3 drawn as stage 0 (SpriteStageZero)
        o.tc3 = o.tc0;
        strip.Append(o);
    }
}
)";
}

// a point is drawn as its whole console pixel, or a sprite as its square, by a geometry shader, solid, front facing
// and never culled
void D3D12Backend::ExpandPoints(D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, bool sprite) {
    uint64_t hash;
    ID3DBlob* gs = Compile(sprite ? SpriteHlsl() : PointHlsl(), "main", "gs_5_0", hash);
    if (!gs) return;
    d.GS = {gs->GetBufferPointer(), gs->GetBufferSize()};
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = FALSE;
}

float D3D12Backend::TargetScale() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw) return 1;
    return float(t->w) / float(t->gw);
}

// the XDK's screen space offset puts the console's positions half a pixel right and down of the host's, unless a
// program writes them without c-37; render target reads move back that far (TexUv)
float D3D12Backend::RenderTargetShift(const State& s, const DrawShaders& sh) const {
    bool offset = !sh.prog || ReadsViewportOffset(s.vs->program);
    return offset ? -0.5f * TargetScale() : 0.0f;
}

// breakdown-recomp patch: pipeline recipes. A pipeline made the first time cost 20 to 30 ms under Proton on a Steam
// Deck (vkd3d-proton builds a Vulkan pipeline), and an area wants dozens as it appears. A PsoKey is a recipe that is the
// same in every run: shader hashes (of their HLSL), the vertex layout and render state, no pointers. With the pixel
// shader's PixelKey beside it (combiner and stage settings, from which its HLSL is made again) a recipe is recorded per
// stage (the area the title loads, gpu::SetPipelineStage) to runtime\shaders\pipelines.bin, and the release brings
// the ones recorded playing every area (runtime\pipelines.txt, tools\export_pipelines.py). When an area starts
// loading, its recipes go to worker threads: the pixel shader is compiled ahead, the vertex shader comes from the disk
// cache (a program's, compiled ahead from CreateVertexShader), and the pipeline is built, while the title loads. A draw
// whose pipeline is still queued takes it back and builds it itself; one being built is waited for.
std::string SpriteSizeHlsl(std::string s);  // below

namespace pipes {
struct VertexGen;
std::string VertexSource(const VertexGen& g);  // below
constexpr uint32_t kRecipeVersion = 1;  // bump when what a recipe builds changes: old files are then dropped
constexpr size_t kStageChars = 32;
// what EnsureVertexShader made the vertex shader from: a program (by hash) or the fixed function pipeline
struct VertexGen {
    uint64_t prog = 0;  // EnsureProgramHash, 0: fixed function
    uint64_t decode = 0;
    uint32_t prog_source = 0, prog_dwords = 0;  // VertexShader::source and the program's size
    uint32_t regs = 0;
    uint32_t quad = 0, sprite = 0, pretransformed = 0;
    FixedKey fk;
};
struct Record {
    char stage[kStageChars];
    PsoKey k;
    PixelKey pk;
    VertexGen vg;
};
constexpr char kMagic[8] = {'B', 'D', 'P', 'I', 'P', 'E', 'S', 0};

std::mutex g_m;
std::condition_variable g_work, g_done;
std::atomic<bool> g_stop{false};
ComPtr<ID3D12Device> g_dev;
ComPtr<ID3D12RootSignature> g_root;
bool g_loaded = false;
std::vector<Record> g_recipes;
std::unordered_set<uint64_t> g_known;                               // stage hash ^ pipeline hash
std::unordered_map<std::string, std::vector<uint32_t>> g_by_stage;  // stage -> indexes in g_recipes
std::unordered_map<uint64_t, std::vector<uint32_t>> g_by_program;    // vertex program hash -> indexes in g_recipes
std::string g_stage = "front";                                       // the front end until an area loads
uint64_t g_stage_hash = 0;
FILE* g_record = nullptr;
std::deque<uint32_t> g_queue;                                         // recipe indexes
std::unordered_map<uint64_t, uint32_t> g_queued;                      // pipeline hash -> recipe index
std::unordered_set<uint64_t> g_running, g_handed;                     // being built, handed this run
std::unordered_map<uint64_t, ComPtr<ID3D12PipelineState>> g_ready;   // built, not yet taken by a draw
uint32_t g_threads = 0, g_busy = 0;
uint32_t g_built = 0, g_failed = 0, g_no_shader = 0, g_taken = 0, g_waited = 0, g_shipped = 0, g_user = 0;
uint32_t g_renamed = 0, g_renamed_all = 0;  // mechassault-recomp patch (overnight audit): see Rename
double g_build_ms = 0, g_wait_ms = 0;
PerfClock::time_point g_batch_start;

// mechassault-recomp patch: an overlay pass has a slope that follows the render scale (KeyDepthStencil), so the
// release's recipes, recorded at the console's size, matched no draw at any other scale (2 on a Steam Deck): their
// pipelines were built ahead for nothing and again at the draws. A recipe keeps the slope per console pixel, whatever
// scale it was recorded at, and is built with this run's scale
float g_scale = 1;  // target pixels per console pixel, SetScale
PsoKey ScaledKey(const PsoKey& key, bool program, float scale) {
    PsoKey k = key;
    if (k.zbias == kOverlayBias) k.zslope = program ? kOverlaySlope * scale : 0.0f;
    return k;
}
PsoKey HostKey(const Record& r) { return ScaledKey(r.k, r.vg.prog != 0, g_scale); }

uint64_t StageHash(const std::string& s) { return Hash(s.data(), s.size()); }
std::filesystem::path UserFile() { return ShaderCacheDir().empty() ? std::filesystem::path() : ShaderCacheDir() / "pipelines.bin"; }

// a record this run has not seen in its stage: kept, and true
bool AddLocked(Record r) {
    r.k = ScaledKey(r.k, r.vg.prog != 0, 1);  // mechassault-recomp patch
    uint64_t h = Hash(&r.k, sizeof(r.k));
    if (!g_known.insert(StageHash(r.stage) ^ h).second) return false;
    g_by_stage[r.stage].push_back(uint32_t(g_recipes.size()));
    if (r.vg.prog) g_by_program[r.vg.prog].push_back(uint32_t(g_recipes.size()));
    g_recipes.push_back(r);
    return true;
}

// the release's list: a header line "BDPIPES <version> <record bytes>", then a record in hex per line
void LoadText(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::string line;
    char header[64];
    std::snprintf(header, sizeof(header), "BDPIPES %u %zu", kRecipeVersion, sizeof(Record));
    bool ok = false;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (!ok) {
            if (line != header) {
                LOGR("d3d12: %s is from another version (%s), not used", path.string().c_str(), line.c_str());
                return;
            }
            ok = true;
            continue;
        }
        if (line.size() != sizeof(Record) * 2) continue;
        Record r;
        auto* b = reinterpret_cast<uint8_t*>(&r);
        for (size_t i = 0; i < sizeof(Record); i++) b[i] = uint8_t(std::stoul(line.substr(i * 2, 2), nullptr, 16));
        r.stage[kStageChars - 1] = 0;
        g_shipped += AddLocked(r);
    }
}

// this PC's recordings: kMagic, version, record bytes, then the records; false when missing or another version
bool LoadUser() {
    std::filesystem::path path = UserFile();
    if (path.empty()) return false;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    char magic[8];
    uint32_t v[2] = {};
    bool ok = std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, kMagic, 8) == 0 && std::fread(v, 4, 2, f) == 2 &&
              v[0] == kRecipeVersion && v[1] == sizeof(Record);
    Record r;
    while (ok && std::fread(&r, sizeof(r), 1, f) == 1) {
        r.stage[kStageChars - 1] = 0;
        g_user += AddLocked(r);
    }
    std::fclose(f);
    return ok;
}

void LoadLocked() {
    if (g_loaded) return;
    g_loaded = true;
    g_stage_hash = StageHash(g_stage);
    LoadText(app::Paths().runtime / "pipelines.txt");
    bool user_ok = LoadUser();
    if (!UserFile().empty()) {
        g_record = _wfopen(UserFile().c_str(), user_ok ? L"ab" : L"wb");
        if (g_record && !user_ok) {
            uint32_t v[2] = {kRecipeVersion, uint32_t(sizeof(Record))};
            std::fwrite(kMagic, 1, 8, g_record);
            std::fwrite(v, 4, 2, g_record);
        }
    }
    LOGR("d3d12: pipeline recipes: %u from the release, %u recorded on this PC, %zu stages", g_shipped, g_user,
         g_by_stage.size());
}

void LogBatchLocked() {
    if (!g_queue.empty() || !g_running.empty() || g_built + g_failed + g_no_shader + g_taken == 0) return;
    LOGR("d3d12: pipelines built ahead for %s: %u in %.0f ms on %u threads (%.0f ms of building, %u failed, %u without "
         "their vertex shader), %u taken back by draws, %u draws waited %.0f ms",
         g_stage.c_str(), g_built, PerfMs(g_batch_start), g_threads, g_build_ms, g_failed, g_no_shader, g_taken,
         g_waited, g_wait_ms);
    if (g_renamed)  // mechassault-recomp patch (overnight audit): Rename, any stage's
        LOGR("d3d12: %u more recipes took this build's shader hashes (%u in all)", g_renamed, g_renamed_all);
    g_built = g_failed = g_no_shader = g_taken = g_waited = g_renamed = 0;
    g_build_ms = g_wait_ms = 0;
}

// mechassault-recomp patch (overnight audit): a recipe names its shaders by the hash of the HLSL the generators made
// when it was recorded. A change to the generators (an SDK fix that reaches every vertex or every pixel shader, like
// upstream's w 0 and final combiner fixes) gives the same settings other HLSL: the release's recipes then name shaders
// no draw makes any more and are never built. The HLSL is made again from the recipe's own settings (PixelKey,
// VertexGen) anyway, so the recipe takes that hash, the one a draw makes now, and is known under its new key too (a
// draw's Note does not record it twice). True when it changed. Mission 1 on an empty shader folder with the release's
// recipes (tools-overnight/cold_test.ps1): 45 pipelines built ahead (19 without their vertex shader, 1 failed) and 22
// shaders compiled at draws before, 65 (5 without) and 12 after; the 10 s the mission appears in: p99 78 -> 32 ms,
// longest frame 143 -> 102 ms, 8 -> 5 stalls. (v0.7.1, before those SDK fixes: 52 built ahead, 13 without.)
bool Rename(Record& r, uint64_t& field, uint64_t hash) {
    if (field == hash) return false;
    field = hash;
    g_known.insert(StageHash(r.stage) ^ Hash(&r.k, sizeof(r.k)));
    g_renamed++;
    g_renamed_all++;
    return true;
}

// the pixel shaders of a stage's recipes not yet handed, and the vertex shaders whose program is known: renamed to
// this build's hashes, their HLSL to the caller (null: not wanted)
void RenameStageLocked(const std::string& stage, std::vector<std::string>* pixel_sources,
                       std::vector<std::string>* vertex_sources) {
    auto it = g_by_stage.find(stage);
    if (it == g_by_stage.end()) return;
    for (uint32_t index : it->second) {
        Record& r = g_recipes[index];
        PsoKey host = HostKey(r);
        if (g_handed.count(Hash(&host, sizeof(host)))) continue;
        std::string ps = PixelHlsl(r.pk);
        Rename(r, r.k.ps, SourceHash(ps, "main", "ps_5_0"));
        if (pixel_sources) pixel_sources->push_back(std::move(ps));
        std::string vs = VertexSource(r.vg);
        if (vs.empty()) continue;
        Rename(r, r.k.vs, SourceHash(vs, "main", "vs_5_0"));
        if (vertex_sources) vertex_sources->push_back(std::move(vs));
    }
}

ComPtr<ID3D12PipelineState> Build(const Record& r) {
    ComPtr<ID3D12PipelineState> pso;
    ahead::WaitFor(r.k.vs, g_stop);
    ahead::WaitFor(r.k.ps, g_stop);
    ComPtr<ID3DBlob> vs = ahead::ReadCached(r.k.vs), ps = ahead::ReadCached(r.k.ps);
    if (!ps && vs && !g_stop) {  // not handed to the shader workers (the stage began before the device was up)
        std::string src = PixelHlsl(r.pk);
        if (SourceHash(src, "main", "ps_5_0") == r.k.ps) {
            ComPtr<ID3DBlob> err;
            if (SUCCEEDED(D3DCompile(src.data(), src.size(), nullptr, nullptr, nullptr, "main", "ps_5_0",
                                     D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &ps, &err)))
                WriteShaderCache(ShaderCacheFile(r.k.ps), ps.Get());
            else
                ps.Reset();
        }
    }
    if (!vs || !ps || g_stop) return pso;
    D3D12_INPUT_ELEMENT_DESC el[16];
    uint32_t n = FillInputLayout(r.k, el);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.InputLayout = {el, n};
    FillPipelineDescWith(g_root.Get(), r.k, vs.Get(), ps.Get(), d);
    if (FAILED(g_dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) pso.Reset();
    return pso;
}

void Worker() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        uint64_t h;
        Record r;  // a copy: the vector may grow while this one builds
        {
            std::unique_lock lock(g_m);
            g_work.wait(lock, [] { return g_stop || !g_queue.empty(); });
            if (g_stop) return;
            uint32_t index = g_queue.front();
            g_queue.pop_front();
            r = g_recipes[index];
            r.k = HostKey(r);
            h = Hash(&r.k, sizeof(r.k));
            auto it = g_queued.find(h);
            if (it == g_queued.end() || it->second != index) {  // taken back by a draw, or the scale changed
                LogBatchLocked();
                continue;
            }
            g_queued.erase(it);
            g_running.insert(h);
            g_busy++;
        }
        auto t0 = PerfClock::now();
        ComPtr<ID3D12PipelineState> pso = Build(r);
        bool have_vs = pso || ahead::ReadCached(r.k.vs);
        {
            std::lock_guard lock(g_m);
            g_running.erase(h);
            g_busy--;
            if (pso) {
                g_ready[h] = pso;
                g_built++;
            } else {
                (have_vs ? g_failed : g_no_shader)++;
            }
            g_build_ms += PerfMs(t0);
            LogBatchLocked();
        }
        g_done.notify_all();
    }
}

void StopWorkers() {
    {
        std::lock_guard lock(g_m);
        g_stop = true;
        g_queue.clear();
        g_queued.clear();
    }
    g_work.notify_all();
    std::unique_lock lock(g_m);
    g_done.wait_for(lock, std::chrono::seconds(3), [] { return g_busy == 0; });
}

// the stage's recipes to the workers, with their pixel shaders to the shader workers first
void HandStageLocked(const std::string& stage) {
    auto it = g_by_stage.find(stage);
    if (it == g_by_stage.end() || !g_dev) return;
    uint32_t handed = 0;
    for (uint32_t index : it->second) {
        const Record& r = g_recipes[index];
        if (r.k.topo == uint32_t(Topology::Points)) continue;  // their geometry shader is made at the draw
        PsoKey host = HostKey(r);
        uint64_t h = Hash(&host, sizeof(host));
        if (!g_handed.insert(h).second) continue;
        if (!g_threads) {
            unsigned hc = std::thread::hardware_concurrency();
            g_threads = hc >= 16 ? 4 : hc >= 8 ? 3 : hc >= 4 ? 2 : 1;  // the Steam Deck (8): 3
            for (uint32_t i = 0; i < g_threads; i++) std::thread(Worker).detach();
            std::atexit(StopWorkers);
        }
        if (g_queue.empty() && g_running.empty()) g_batch_start = PerfClock::now();
        g_queued[h] = index;
        g_queue.push_back(index);
        handed++;
    }
    if (handed) g_work.notify_all();
}

// the vertex shader's HLSL as EnsureVertexShader makes it; empty when the program has not been seen this run
std::string VertexSource(const VertexGen& g) {
    std::string src;
    if (g.prog) {
        auto program = FindProgram(g.prog);
        // not seen yet this run: read again where the title keeps it, if the same program is there
        if (!program && g.prog_source && g.prog_dwords && g.prog_dwords < 0x10000 && mem::IsCommitted(g.prog_source) &&
            mem::IsCommitted(g.prog_source + g.prog_dwords * 4 - 1)) {
            std::vector<uint32_t> words(g.prog_dwords);
            std::memcpy(words.data(), kernel::HostPtr(g.prog_source), words.size() * 4);
            if ((Hash(words.data(), words.size() * 4) | 1) == g.prog) {
                auto p = std::make_shared<const std::vector<uint32_t>>(std::move(words));
                std::lock_guard lock(g_programs_m);
                g_programs[g.prog] = p;
                program = p;
            }
        }
        if (!program) return src;
        src = VertexProgramHlsl(*program, uint16_t(g.regs), g.decode);
        if (g.sprite) src = SpriteSizeHlsl(std::move(src));
    } else {
        src = FixedVertexHlsl(uint16_t(g.regs), g.pretransformed != 0, g.decode, g.fk);
    }
    src = ReversedDepthHlsl(std::move(src));
    return g.quad ? QuadHlsl(std::move(src)) : src;
}

// a program the title just made: the vertex shaders the recipes made from it go to the shader workers; false when there
// are no recipes at all (then the shader its declaration predicts is built)
bool ProgramSeen(uint64_t hash) {
    std::vector<std::string> sources;
    bool renamed = false;
    {
        std::lock_guard lock(g_m);
        LoadLocked();
        if (g_recipes.empty()) return false;
        auto it = g_by_program.find(hash);
        if (it == g_by_program.end()) return true;
        for (uint32_t index : it->second) {
            Record& r = g_recipes[index];
            std::string src = VertexSource(r.vg);
            if (src.empty()) continue;
            // mechassault-recomp patch (overnight audit): renamed to this build's hash (Rename) instead of passed over
            renamed |= Rename(r, r.k.vs, SourceHash(src, "main", "vs_5_0"));
            sources.push_back(std::move(src));
        }
    }
    for (std::string& src : sources) ahead::Enqueue(std::move(src), "main", "vs_5_0");
    if (renamed) {  // the current stage's renamed recipes go to the workers, after their vertex shaders
        std::lock_guard lock(g_m);
        HandStageLocked(g_stage);
    }
    return true;
}

void Bind(ID3D12Device* dev, ID3D12RootSignature* root) {
    std::lock_guard lock(g_m);
    g_dev = dev;
    g_root = root;
    LoadLocked();
    RenameStageLocked(g_stage, nullptr, nullptr);  // mechassault-recomp patch (overnight audit): Build compiles them
    HandStageLocked(g_stage);
}

void SetStage(const std::string& name) {
    std::vector<std::string> pixel_sources, vertex_sources;
    {
        std::lock_guard lock(g_m);
        if (name == g_stage) return;
        g_stage = name.substr(0, kStageChars - 1);
        g_stage_hash = StageHash(g_stage);
        if (!g_loaded) return;  // Bind hands the stage once the device is up
        RenameStageLocked(g_stage, &pixel_sources, &vertex_sources);  // mechassault-recomp patch (overnight audit)
    }
    // the shaders first, so the pipelines find them compiled (or being compiled)
    for (std::string& src : vertex_sources) ahead::Enqueue(std::move(src), "main", "vs_5_0");
    for (std::string& src : pixel_sources) ahead::Enqueue(std::move(src), "main", "ps_5_0");
    std::lock_guard lock(g_m);
    HandStageLocked(g_stage);
}

// mechassault-recomp patch: the size the title's picture is drawn at (a new depth buffer); the area's recipes that
// depend on it go to the workers again
void SetScale(float scale) {
    std::lock_guard lock(g_m);
    if (scale == g_scale) return;
    for (uint32_t index : g_queue) {  // queued for the old scale: handed again below, or when their area is
        PsoKey host = HostKey(g_recipes[index]);
        if (host.zslope == 0) continue;
        uint64_t h = Hash(&host, sizeof(host));
        g_queued.erase(h);
        g_handed.erase(h);
    }
    g_scale = scale;
    HandStageLocked(g_stage);
}

// the draw's pipeline when a worker built it: taken out of the ready ones (waiting while it is being built); null when
// the caller builds it (a queued one is taken back)
ComPtr<ID3D12PipelineState> Take(uint64_t h) {
    std::unique_lock lock(g_m);
    if (g_queued.erase(h)) {
        g_taken++;
        return nullptr;
    }
    if (g_running.count(h)) {
        auto t0 = PerfClock::now();
        g_done.wait(lock, [&] { return !g_running.count(h); });
        g_waited++;
        g_wait_ms += PerfMs(t0);
    }
    auto it = g_ready.find(h);
    if (it == g_ready.end()) return nullptr;
    ComPtr<ID3D12PipelineState> pso = std::move(it->second);
    g_ready.erase(it);
    return pso;
}

// a pipeline a draw used in the current stage, first time in this stage: appended to this PC's recipes
void Note(const PsoKey& k, uint64_t h, const PixelKey& pk, const VertexGen& vg) {
    if (k.topo == uint32_t(Topology::Points)) return;
    std::lock_guard lock(g_m);
    PsoKey console = ScaledKey(k, vg.prog != 0, 1);  // mechassault-recomp patch: known at any scale
    if (!g_loaded || g_known.count(g_stage_hash ^ Hash(&console, sizeof(console)))) return;
    Record r{};
    std::snprintf(r.stage, sizeof(r.stage), "%s", g_stage.c_str());
    r.k = console;
    r.pk = pk;
    r.vg = vg;
    AddLocked(r);
    g_handed.insert(h);
    if (g_record) {
        std::fwrite(&r, sizeof(r), 1, g_record);
        std::fflush(g_record);
    }
}
}  // namespace pipes

ID3D12PipelineState* D3D12Backend::EnsurePipeline(const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps) {
    uint64_t h = Hash(&k, sizeof(k));
    auto it = psos_.find(h);
    if (it != psos_.end()) return it->second.Get();
    if (ComPtr<ID3D12PipelineState> ready = pipes::Take(h)) {  // breakdown-recomp patch: built ahead
        psos_[h] = ready;
        return ready.Get();
    }
    D3D12_INPUT_ELEMENT_DESC el[16];
    uint32_t n = FillInputLayout(k, el);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.InputLayout = {el, n};
    FillPipelineDesc(k, vs, ps, d);
    if (k.topo == uint32_t(Topology::Points)) ExpandPoints(d, k.sprite);
    ComPtr<ID3D12PipelineState> pso;
    g_perf.psos++;
    {
        PerfScope perf_pso{g_perf.pso};
        if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) LOGE("d3d12: pipeline creation failed");
    }
    psos_[h] = pso;
    return pso.Get();
}

TexKind TextureKind(const TextureDesc& d) {
    if (d.cube) return kTexCube;
    if (d.depth > 1) return kTex3D;
    return kTex2D;
}

constexpr float kUpscaledMin = 1.01f;  // host texels per console texel past rounding: the target is upscaled

ID3D12Resource* D3D12Backend::BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t, bool box,
                                                DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    D3D12_SHADER_RESOURCE_VIEW_DESC& sv = stages.sv[stage];
    if (&t == draw_ds_) return nullptr;
    bool feedback = &t == draw_rt_;
    stages.rt[stage] = true;
    info.flags |= kTexTarget;
    if (!t.depth && LatchCpuWrite(t)) {
        Surface su;
        su.header = s.textures[size_t(stage)];
        UploadTarget(t, su);
    }
    info.kind = kTex2D;
    // a pass shrinking it averages each tap over a console texel, else upscaled taps skip texels and ghost
    Target* rt = FindTarget(s.rt, false);
    float k = float(t.w) / (t.gw * stages.k[stage]);
    if (!t.depth && box && k > kUpscaledMin && rt && rt != &t && (t.gw > rt->gw || t.gh > rt->gh)) {
        stages.wide[stage] = k;
        info.flags |= kTexWide;
    }
    if (ext_) ext_->Sampled(d, &t, 0, info);
    sv.Format = t.depth ? kDepthRead : t.fmt;
    // the console reads the pixels it is about to overwrite: give the draw a copy
    if (feedback) return Feedback(t);
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (t.depth) info.shadow = ShadowDepthKind(d.format);
    info.kind = kTex2D;
    return t.res.Get();
}

bool SameTexture(const Tex& tx, const TextureDesc& d) {
    return tx.res && tx.d.format == d.format && tx.d.width == d.width && tx.d.height == d.height &&
           tx.d.depth == d.depth && tx.d.levels == d.levels && tx.d.cube == d.cube && tx.d.pitch == d.pitch;
}

// false when the texture could not be made, its entry dropped
bool D3D12Backend::CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key) {
    g_perf.newtex++;
    if (tx.res) CurrentFrame().garbage.push_back(tx.res);
    tx = Tex{};
    tx.d = d;
    tx.fmt = HostFormat(fi.host);
    bool bc = fi.compressed;
    uint32_t w = d.width;
    uint32_t h = d.height;
    tx.levels = d.levels;
    if (bc && ((w & 3) || (h & 3))) {
        w = (w + 3) & ~3u;
        h = (h + 3) & ~3u;
        tx.levels = 1;
    }
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td{};
    td.Dimension = d.depth > 1 ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = w;
    td.Height = h;
    td.DepthOrArraySize = UINT16(d.cube ? 6 : d.depth);
    td.MipLevels = UINT16(tx.levels);
    td.Format = tx.fmt;
    td.SampleDesc.Count = 1;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&tx.res)))) {
        textures_.erase(key);
        return false;
    }
    return true;
}

void CopyLevelRows(uint8_t* out, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp, UINT rows, UINT64 row_size,
                   const std::vector<uint8_t>& px, uint32_t pitch) {
    uint32_t slices = fp.Footprint.Depth;
    size_t src_rows = pitch ? px.size() / pitch / std::max(slices, 1u) : 0;
    for (uint32_t z = 0; z < slices; z++) {
        for (uint32_t y = 0; y < rows; y++) {
            uint8_t* dst = out + (size_t(z) * rows + y) * fp.Footprint.RowPitch;
            if (y < src_rows) {
                std::memcpy(dst, &px[(size_t(z) * src_rows + y) * pitch], std::min<size_t>(pitch, row_size));
            } else {
                std::memset(dst, 0, size_t(row_size));
            }
        }
    }
}

void D3D12Backend::UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px,
                                      uint32_t pitch) {
    D3D12_RESOURCE_DESC rd = tx.res->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size;
    UINT64 bytes;
    uint32_t sub = f * tx.levels + l;
    dev_->GetCopyableFootprints(&rd, sub, 1, 0, &fp, &rows, &row_size, &bytes);
    Alloc a = Upload(bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    CopyLevelRows(a.cpu, fp, rows, row_size, px, pitch);
    fp.Offset = a.off;
    D3D12_TEXTURE_COPY_LOCATION dl{tx.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    dl.SubresourceIndex = sub;
    D3D12_TEXTURE_COPY_LOCATION sl{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    sl.PlacedFootprint = fp;
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    GpuMark("texture upload", 0, uint32_t(px.size()));  // mechassault-recomp patch (overnight audit)
}

void D3D12Backend::UploadTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint8_t* p,
                                 const uint32_t* colours, bool same) {
    D3D12_RESOURCE_STATES st = same ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
    Transition(tx.res.Get(), st, D3D12_RESOURCE_STATE_COPY_DEST);
    uint32_t faces = d.cube ? 6 : 1;
    std::vector<uint8_t> px;
    for (uint32_t f = 0; f < faces; f++) {
        for (uint32_t l = 0; l < tx.levels; l++) {
            uint32_t pitch;
            DecodeLevel(d, l, f, p, colours, px, pitch);
            if (ext_) ext_->Decoded(d, fi, f, l, px, pitch, tx.flags);
            UploadTextureLevel(tx, f, l, px, pitch);
        }
    }
    Transition(tx.res.Get(), st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void FillTextureView(const Tex& tx, const TextureDesc& d, D3D12_SHADER_RESOURCE_VIEW_DESC& sv) {
    sv.Format = tx.fmt;
    if (d.cube) {
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        sv.TextureCube.MipLevels = tx.levels;
    } else if (d.depth > 1) {
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        sv.Texture3D.MipLevels = tx.levels;
    } else {
        sv.Texture2D.MipLevels = tx.levels;
    }
}

// a P8 texture's palette: its colours, their address (part of the texture's key) and their hash, all 0 without one
struct StagePalette {
    uint32_t colours[256] = {};
    uint32_t va = 0;
    uint64_t hash = 0;
};

// a P8 texture is decoded with the stage's palette: 256 colours, fewer by the size code in the top two bits
void ReadStagePalette(const State& s, int stage, const TextureDesc& d, StagePalette& palette) {
    constexpr uint32_t kFmtP8 = 0x0B;          // D3DFMT_P8
    constexpr uint32_t kPaletteCommon = 0;     // D3DPalette: Common, its top two bits the size code
    constexpr uint32_t kPaletteData = 4;       // D3DPalette: Data, physical address of the colours
    constexpr uint32_t kPaletteSizeShift = 30;
    if (d.format != kFmtP8 || !s.palettes[size_t(stage)]) return;
    uint32_t header = s.palettes[size_t(stage)];
    palette.va = mem::VirtualFromPhysical(kernel::R32(header + kPaletteData));
    uint32_t size_code = kernel::R32(header + kPaletteCommon) >> kPaletteSizeShift;
    size_t bytes = (std::size(palette.colours) >> size_code) * sizeof(uint32_t);
    std::memcpy(palette.colours, kernel::HostPtr(palette.va), bytes);
    palette.hash = Hash(palette.colours, sizeof(palette.colours));
}

// a texture in guest memory: made again when its layout changed, uploaded again when its bytes did
ID3D12Resource* D3D12Backend::BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                               DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    StagePalette palette;
    ReadStagePalette(s, stage, d, palette);
    const uint64_t key = uint64_t(palette.va) << 32 | d.data;
    const uint32_t* colours = palette.va ? palette.colours : nullptr;
    Tex& tx = textures_[key];
    uint32_t total = TotalSize(d);
    bool same = SameTexture(tx, d);
    if (!same && !CreateTexture(tx, d, fi, key)) return nullptr;
    // cheap change check once per frame: lock epochs plus a sample of the bytes
    if (tx.frame != presents_ + 1 || !same || tx.palette != palette.hash) {
        tx.frame = presents_ + 1;
        tx.palette = palette.hash;
        const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
        auto perf_t = PerfClock::now();
        uint64_t sig = MemSig(d.data, total) ^ DirtyEpoch(d.data) ^ palette.hash;
        g_perf.sig += PerfMs(perf_t);
        if (sig != tx.sig || !same) {
            PerfScope perf_up{g_perf.texup};
            g_perf.texups++;
            g_perf.texup_bytes += total;
            tx.sig = sig;
            UploadTexture(tx, d, fi, p, colours, same);
            tx.pack_gen = 0;
        }
    }
    if (tx.pack_gen != texturedumper::Generation()) LatchPackKey(tx, d, fi, colours);
    if (tx.pack_key) LatchPackImage(tx);
    const Tex& drawn = tx.swap ? *tx.swap : tx;
    if (stage == 0) bound0_key_ = tx.swap ? tx.swap_key : 0;  // mechassault-recomp patch: RecordPrompt
    // mechassault-recomp patch: the menus' highlight bar, a 512x64 DXT1 glow behind the chosen item (RecordPrompt)
    if (stage == 0) bound0_bar_ = d.width == 512 && d.height == 64 && d.format == 0xC;
    FillTextureView(drawn, d, stages.sv[stage]);
    // mechassault-recomp patch (j, 2026-12-30): an image drawn in the texture's place (AI textures, a pack's) draws
    // only the levels the console's texture has, plus its larger ones. AI images carry a whole mip chain, but most
    // of the game's effect textures (fire, flashes, shots, smoke: 770 of its 1955) have one level, and the console
    // draws those sharp at any size; the chain's small levels drew a shot far away or seen edge on as a blurred
    // square of colour
    if (tx.swap && !d.cube && d.depth == 1) {
        uint32_t extra = 0;
        while (extra < 4 && (d.width << (extra + 1)) <= drawn.d.width) extra++;
        stages.sv[stage].Texture2D.MipLevels = std::min(drawn.levels, d.levels + extra);
    }
    if (fi.depth) info.shadow = ShadowDepthKind(d.format);
    if (ext_) ext_->Sampled(d, nullptr, tx.flags, info);
    return drawn.res.Get();
}

// after new bytes or a texture setting change: the name the pack and the dumps know the bytes by
void D3D12Backend::LatchPackKey(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint32_t* colours) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
    tx.pack_gen = texturedumper::Generation();
    tx.swap = nullptr;
    tx.swap_key = 0;
    uint64_t key = texturedumper::Key(d, fi, p, colours);
    texturedumper::Dump(key, d, p, colours);
    // dumping alone keys the bytes too: the pack image is not drawn then
    tx.pack_key = texturedumper::Replacing() ? key : 0;
}

// the pack image for tx's bytes once it has loaded; textures with the same bytes share its GPU copy
void D3D12Backend::LatchPackImage(Tex& tx) {
    auto it = pack_textures_.find(tx.pack_key);
    if (it == pack_textures_.end()) {
        // mechassault-recomp patch (j, 2026-12-19): a few dozen MB a frame at most. After a switch to AI 4x every
        // cached image arrived at once and one frame uploaded them all (over a second); the rest wait a frame
        constexpr size_t kPackUploadBudget = 32u << 20;
        if (pack_upload_ >= kPackUploadBudget) return;
        texturedumper::Image img;
        texturedumper::Lookup got = texturedumper::Take(tx.pack_key, img);
        if (got == texturedumper::Lookup::Loading) return;
        if (got == texturedumper::Lookup::None) {
            tx.pack_key = 0;
            return;
        }
        it = pack_textures_.emplace(tx.pack_key, Tex{}).first;
        CreatePackTexture(it->second, img);
        for (const texturedumper::Level& l : img.levels) pack_upload_ += l.px.size();
    }
    if (it->second.res) {
        tx.swap = &it->second;
        tx.swap_key = tx.pack_key;
    }
    tx.pack_key = 0;
}

void D3D12Backend::CreatePackTexture(Tex& r, const texturedumper::Image& img) {
    r.fmt = img.format;
    r.levels = uint32_t(img.levels.size());
    r.d.width = img.width;  // mechassault-recomp patch: the levels it draws (BindGuestTexture)
    r.d.height = img.height;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(r.fmt, img.width, img.height);
    td.MipLevels = UINT16(r.levels);
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&r.res)))) {
        LOGE("texture pack: a %ux%u image could not be made", img.width, img.height);
        return;
    }
    for (uint32_t l = 0; l < r.levels; l++) UploadTextureLevel(r, 0, l, img.levels[l].px, img.levels[l].pitch);
    D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COPY_DEST;
    Transition(r.res.Get(), st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

// the pack's files changed: each image is made again when next drawn; Generation moved on, so every texture lets
// go of its old copy before it draws
void D3D12Backend::ReleasePackTextures() {
    for (auto& entry : pack_textures_) CurrentFrame().garbage.push_back(entry.second.res);
    pack_textures_.clear();
}

ID3D12Resource* D3D12Backend::BindTexture(const State& s, int stage, DrawTextures& stages) {
    if (stage == 0) bound0_key_ = 0, bound0_bar_ = false;
    TexInfo& info = stages.info[stage];
    D3D12_SHADER_RESOURCE_VIEW_DESC& sv = stages.sv[stage];
    info = {};
    sv = {};
    stages.rt[stage] = false;
    stages.k[stage] = 1;
    stages.wide[stage] = 0;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sv.Texture2D.MipLevels = 1;
    TextureDesc d;
    if (!s.textures[size_t(stage)] || !Describe(s.textures[size_t(stage)], d)) return nullptr;
    const FormatInfo& fi = Format(d.format);
    info.kind = TextureKind(d);
    info.rect = d.linear;

    // rendered by the GPU: sample the target itself; DXT data loaded over a target's memory is not it
    uint64_t alt = 0;
    bool box = true;
    if (ext_) ext_->Sample(d.data, fi.depth, stage, alt, stages.k[stage], box);
    auto tit = targets_.find(SizedTargetKey(d.data, fi.depth, d.width, d.height) | alt);
    if (tit != targets_.end() && !d.cube && d.depth == 1 && !fi.compressed) {
        return BindTargetTexture(s, stage, d, tit->second, box, stages);
    }
    // breakdown-recomp patch: inside a target at an offset, sample a copy of that part of it
    uint32_t x0 = 0, y0 = 0;
    if (Target* parent = !alt && !d.cube && d.depth == 1 ? ContainingTarget(d, fi, x0, y0) : nullptr) {
        if (Target* sub = SubCopy(*parent, d, x0, y0)) return BindTargetTexture(s, stage, d, *sub, box, stages);
    }
    return BindGuestTexture(s, stage, d, fi, stages);
}

Target* D3D12Backend::ContainingTarget(const TextureDesc& d, const FormatInfo& fi, uint32_t& x0, uint32_t& y0) {
    if (fi.depth || fi.compressed || fi.swizzled || fi.bits != 32 || !d.linear) return nullptr;
    for (auto& [key, t] : targets_) {
        if (t.depth || !t.res || d.data <= t.data || d.data >= t.data + t.bytes) continue;
        uint32_t pitch = GuestPitch(t.gw), off = d.data - t.data;
        if (d.pitch && d.pitch != pitch) continue;
        x0 = (off % pitch) / 4;
        y0 = off / pitch;
        if ((off % pitch) % 4 || x0 + d.width > t.gw || y0 + d.height > t.gh) continue;
        LOG_FIRST(8, "d3d12: texture %08X %ux%u is target %08X from (%u, %u), sampled from a copy", d.data, d.width,
                  d.height, t.data, x0, y0);
        return &t;
    }
    return nullptr;
}

Target* D3D12Backend::SubCopy(Target& p, const TextureDesc& d, uint32_t x0, uint32_t y0) {
    D3D12_RESOURCE_DESC pd = p.res->GetDesc();
    if (pd.SampleDesc.Count > 1) return nullptr;
    float sc = float(p.w) / float(p.gw);
    uint32_t w = std::max(1u, uint32_t(std::lround(d.width * sc))), h = std::max(1u, uint32_t(std::lround(d.height * sc)));
    uint32_t sx = std::min(uint32_t(std::lround(x0 * sc)), p.w), sy = std::min(uint32_t(std::lround(y0 * sc)), p.h);
    w = std::min(w, p.w - sx);
    h = std::min(h, p.h - sy);
    if (!w || !h) return nullptr;
    uint64_t key = uint64_t(d.data) << 24 | uint64_t(d.width & 0xFFF) << 12 | (d.height & 0xFFF);
    Target& c = subs_[key];
    if (!c.res || c.w != w || c.h != h || c.fmt != p.fmt) {
        if (c.res) CurrentFrame().garbage.push_back(c.res);
        c = Target{};
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC td = pd;
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.Flags = D3D12_RESOURCE_FLAG_NONE;
        c.state = D3D12_RESOURCE_STATE_COPY_DEST;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, c.state, nullptr, IID_PPV_ARGS(&c.res)))) {
            subs_.erase(key);
            return nullptr;
        }
        c.gw = d.width;
        c.gh = d.height;
        c.w = w;
        c.h = h;
        c.fmt = p.fmt;
        c.range = p.range;
        c.data = d.data;
        c.epoch = ~0ull;  // never taken from guest memory: the GPU target is the truth
    }
    Transition(p.res.Get(), p.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(c.res.Get(), c.state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = c.res.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.pResource = p.res.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_BOX box{sx, sy, 0, sx + w, sy + h, 1};
    cl_->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    GpuMark("sub copy");  // mechassault-recomp patch (overnight audit)
    if (cap_) fprintf(cap_, "%04u sub copy of target %08X (%u, %u) %ux%u for texture %08X\n", cap_i_++, p.data, x0, y0,
                      d.width, d.height, d.data);
    return &c;
}

// D3DTEXF: 1 point, 2 linear, 3 anisotropic
constexpr uint32_t kTexfLinear = 2;
constexpr uint32_t kTexfAnisotropic = 3;
// D3DTADDRESS values the samplers test
constexpr uint32_t kTaddressWrap = 1;
constexpr uint32_t kTaddressClamp = 3;

D3D12_SAMPLER_DESC StageSampler(const State& s, int i, const DrawTextures& stages, bool clamp, uint32_t aniso,
                                float bias) {
    D3D12_SAMPLER_DESC sd = {};
    const auto& t = s.tss[size_t(i)];
    uint32_t mag = t[kTssMagFilter];
    uint32_t min = t[kTssMinFilter];
    uint32_t mip = t[kTssMipFilter];
    auto lin = [](uint32_t f) { return f >= kTexfLinear; };
    D3D12_FILTER_TYPE fmin = lin(min) ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
    D3D12_FILTER_TYPE fmag = lin(mag) ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
    D3D12_FILTER_TYPE fmip = mip == kTexfLinear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
    sd.Filter = D3D12_FILTER(fmin << 4 | fmag << 2 | fmip);
    bool anisotropic = min == kTexfAnisotropic || mag == kTexfAnisotropic;
    uint32_t an = anisotropic ? std::max<uint32_t>(t[kTssMaxAnisotropy], 1) : 1;
    // forced only where the title filters across mip levels and the texture has them
    if (aniso && lin(min) && mip && stages.sv[i].Texture2D.MipLevels > 1 && !stages.info[i].shadow) an = aniso;
    if (an > 1) {
        sd.Filter = D3D12_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = std::min<uint32_t>(an, 16);
    }
    // clamp: the draw's coordinates all lie in 0..1 (UnitTexcoords), so wrap is read as clamp
    sd.AddressU = Address(clamp && t[kTssAddressU] == kTaddressWrap ? kTaddressClamp : t[kTssAddressU]);
    sd.AddressV = Address(clamp && t[kTssAddressV] == kTaddressWrap ? kTaddressClamp : t[kTssAddressV]);
    sd.AddressW = Address(t[kTssAddressW]);
    // mechassault-recomp patch (overnight audit, from upstream XboxXBE-Recomp 655fdcd): the title can ask past the range the hardware takes
    sd.MipLODBias = std::clamp(Bits(t[kTssMipLodBias]), D3D12_MIP_LOD_BIAS_MIN, D3D12_MIP_LOD_BIAS_MAX);
    // mechassault-recomp patch: Texture sharpness, where the title filters across mip levels the texture has
    if (bias != 0 && lin(min) && mip && stages.sv[i].Texture2D.MipLevels > 1 && !stages.info[i].shadow)
        sd.MipLODBias += bias;
    sd.MinLOD = float(t[kTssMaxMipLevel]);
    sd.MaxLOD = mip ? D3D12_FLOAT32_MAX : sd.MinLOD;
    Color(t[kTssBorderColor], sd.BorderColor);
    if (stages.info[i].shadow) {
        // the console tests texel OP r, D3D12 tests r OP texel; with both reversed (g_reversed_depth) it is the same OP
        sd.Filter = lin(min) || lin(mag) ? D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                                         : D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        sd.ComparisonFunc = Cmp(s.rs[kRsShadowFunc]);
        sd.MaxAnisotropy = 0;
    }
    return sd;
}

uint32_t D3D12Backend::EnsureStageSamplers(const State& s, const DrawTextures& stages, bool clamp) {
    D3D12_SAMPLER_DESC sd[4];
    uint32_t aniso = app::Get().aniso;
    float bias = -0.1f * float(std::min(app::Get().texture_detail, 15u));
    for (int i = 0; i < 4; i++) sd[i] = StageSampler(s, i, stages, clamp, aniso, bias);
    uint64_t key = Hash(sd, sizeof(sd));
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    if (smp_used_ + 4 > kSamplerCount) {
        samplers_.clear();
        smp_used_ = 0;
    }
    uint32_t base = smp_used_;
    smp_used_ += 4;
    for (int i = 0; i < 4; i++) dev_->CreateSampler(&sd[i], Cpu(smp_heap_.Get(), base + i, smp_inc_));
    samplers_[key] = base;
    return base;
}

uint32_t SimpleState(const State& s, uint32_t method) {
    return s.simple[method >> 2];
}

constexpr uint32_t kQuadVertices = 6;  // a quad drawn as two triangles

DrawShaders ClassifyShaders(const State& s, const Assembled& a, uint32_t count) {
    DrawShaders sh;
    // a shader made from a declaration alone (no program) is the fixed function pipeline on those inputs
    sh.prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    // up to a quad with no depth test: it may be a pass over the whole target, see QuadHlsl; points never are
    bool points = a.topology == Topology::Points;
    sh.quad = count <= kQuadVertices && !s.rs[kRsZEnable] && !points;
    sh.fixed_transform = !sh.prog && !a.pretransformed;
    sh.sprite = points && sh.prog && s.rs[kRsPointSpriteEnable];
    if (!sh.prog) sh.fk = MakeFixedKey(s);
    return sh;
}

// the program's hash is cached in the guest shader object
void EnsureProgramHash(const State& s) {
    if (!s.vs->hash) s.vs->hash = Hash(s.vs->program.data(), s.vs->program.size() * 4) | 1;
}

// vertex shader cache key salts
constexpr uint64_t kDeclarationSalt = 0x10000;    // fixed function seed, above the 16 bit register mask
constexpr uint64_t kPretransformedSalt = 0x5A5A;  // screen space fixed function vertices, apart from untransformed
constexpr uint64_t kQuadSalt = 0xC3C30000;        // the QuadHlsl variant, apart from the plain shader
constexpr uint64_t kSpriteSalt = 0x3C3C0000;      // the SpriteSizeHlsl variant

uint64_t VertexKey(const State& s, const Assembled& a, const DrawShaders& sh) {
    uint64_t seed = sh.prog ? s.vs->hash ^ a.regs : Hash(&s.vs_handle, 4, a.regs | kDeclarationSalt);
    uint64_t vkey = Hash(&a.decode, 8, seed);
    if (!sh.prog && a.pretransformed) vkey ^= kPretransformedSalt;
    if (sh.quad) vkey ^= kQuadSalt;
    if (sh.sprite) vkey ^= kSpriteSalt;
    if (!sh.prog) vkey = Hash(&sh.fk, sizeof(sh.fk), vkey);
    return vkey;
}

// a point sprite's program hands its point size to SpriteHlsl in tc3, whose coordinates the sprite makes
std::string SpriteSizeHlsl(std::string s) {
    const char* tc3 = "    o.tc3 = oT3;\n";
    size_t at = s.find(tc3);
    if (at == std::string::npos) {
        LOGE("d3d12: a vertex shader no longer fits SpriteSizeHlsl");
        return s;
    }
    s.replace(at, std::strlen(tc3), "    o.tc3 = oPts;\n");
    return s;
}

std::string VertexHlsl(const State& s, const Assembled& a, const DrawShaders& sh) {
    if (sh.prog) {
        std::string src = VertexProgramHlsl(s.vs->program, a.regs, a.decode);
        return sh.sprite ? SpriteSizeHlsl(std::move(src)) : src;
    }
    return FixedVertexHlsl(a.regs, a.pretransformed, a.decode, sh.fk);
}

// sets sh.vh and sh.vs_code, compiling the shader on a cache miss
void D3D12Backend::EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh) {
    auto vit = shader_src_.find(sh.vkey);
    if (vit != shader_src_.end()) {
        sh.vs_code = blobs_[vit->second].Get();
        sh.vh = vit->second;
        return;
    }
    std::string src = ReversedDepthHlsl(VertexHlsl(s, a, sh));
    sh.vs_code = Compile(sh.quad ? QuadHlsl(std::move(src)) : src, "main", "vs_5_0", sh.vh);
    shader_src_[sh.vkey] = sh.vh;
}

bool D3D12Backend::BindStageTexturesAndTargets(const State& s, DrawTextures& stages) {
    draw_rt_ = bound_rt_;
    draw_ds_ = bound_ds_;
    {
        PerfScope perf_bind{g_perf.bind};
        for (int i = 0; i < 4; i++) stages.res[i] = BindTexture(s, i, stages);
    }
    // textures may have recorded copies that unbound the targets or moved them out of their target states
    if (bound_rt_ != draw_rt_ || bound_ds_ != draw_ds_) return BindTargets(s);
    if (bound_rt_) Transition(bound_rt_->res.Get(), bound_rt_->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (bound_ds_) Transition(bound_ds_->res.Get(), bound_ds_->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    return true;
}

constexpr uint64_t kPixelKeySalt = 0x9E3779B97F4A7C15ull;

// sets sh.ph and sh.ps_code, compiling the shader on a cache miss
void D3D12Backend::EnsurePixelShader(const PixelKey& pk, DrawShaders& sh) {
    // pixel shaders share the map with vertex shaders, the salt keeps their keys apart
    auto pit = shader_src_.find(sh.pkey ^ kPixelKeySalt);
    if (pit != shader_src_.end()) {
        sh.ps_code = blobs_[pit->second].Get();
        sh.ph = pit->second;
        return;
    }
    sh.ps_code = Compile(PixelHlsl(pk), "main", "ps_5_0", sh.ph);
    shader_src_[sh.pkey ^ kPixelKeySalt] = sh.ph;
}

void KeyBlend(const State& s, PsoKey& k) {
    k.blend = SimpleState(s, kMBlendEnable) != 0;
    if (k.blend) {
        k.src = SimpleState(s, kMSrcBlend);
        k.dst = SimpleState(s, kMDestBlend);
        k.op = SimpleState(s, kMBlendOp);
    }
    uint32_t cw = SimpleState(s, kMColorWriteEnable);
    // console ARGB bytes to D3D12 RGBA bits
    k.wmask = ((cw >> 16) & 1) | ((cw >> 8) & 1) << 1 | (cw & 1) << 2 | ((cw >> 24) & 1) << 3;
}

constexpr uint32_t kZUseW = 2;  // D3DZB_USEW

bool OffsetsPolygons(const State& s, Topology topology) {
    return topology == Topology::Triangles && SimpleState(s, kMSolidOffsetEnable);
}

// polygon offset slopes are per console pixel, an upscaled target's pixels are smaller
float HostSlopeScale(const State& s, const Target* ds) {
    return Bits(SimpleState(s, kMSlopeScale)) * (ds ? float(ds->w) / ds->gw : 1.0f);
}

void D3D12Backend::KeyDepthStencil(const State& s, const Assembled& a, PsoKey& k) {
    k.zen = s.rs[kRsZEnable] != 0;
    if (k.zen) {
        k.zwrite = SimpleState(s, kMZWriteEnable) != 0;
        k.zfunc = SimpleState(s, kMZFunc);
    }
    k.sten = s.rs[kRsStencilEnable] != 0;
    if (k.sten) {
        k.sfunc = SimpleState(s, kMStencilFunc);
        k.smask = SimpleState(s, kMStencilMask) & 0xFF;
        k.swmask = SimpleState(s, kMStencilWriteMask) & 0xFF;
        k.sfail = s.rs[kRsStencilFail];
        k.szfail = SimpleState(s, kMStencilZFail);
        k.spass = SimpleState(s, kMStencilPass);
    }
    // polygon offset: the slope here, toward the camera is up on reversed depth; the units are in ReversedDepthHlsl
    if (OffsetsPolygons(s, a.topology)) k.zslope = -HostSlopeScale(s, bound_ds_);
    // mechassault-recomp patch: a pass laid over a surface already drawn (no depth write, less-equal or equal) has to
    // land on exactly the depth the surface wrote. MechAssault draws roads, pads and ice with fixed-function vertices,
    // then multiplies its projected lighting and shadow texture over them with its own vertex programs (B01065D1/F1,
    // blend dst colour * src) and adds shine passes the same way. On the console every transform ran through the same
    // vertex unit; here the fixed-function surface (our matrices) and the program (the game's own composite constants)
    // round differently, so the pass failed its depth test on some triangles: hard-edged patches of light, shadow and
    // wet sheen that came and went as the camera moved. A bias toward the camera (64 units of the primitive's largest
    // depth, about 8e-6 of it, and twice the slope) absorbs that and is far below anything visible.
    // mechassault-recomp patch: twice the slope per console pixel, like the title's own polygon offset
    // (HostSlopeScale): D3D12's slope is per target pixel, so at 4K an upscaled target's smaller pixels left a fifth of
    // it and the patches came back on terrain (a player's report on v0.8.1: blocky light and shadow on a rainy canyon)
    // mechassault-recomp patch: a fixed-function pass runs our own matrices, like the fixed-function surface under it, so
    // it gets the 64 units alone. The slope drew layers that lie just behind a surface on top of it: the dark layer
    // under a 'Mech bay shed's roof (the start of Mission 6B, issue #16), the broken panes behind a building's windows
    if (k.zen && !k.zwrite && (k.zfunc == 0x203 || k.zfunc == 0x202) && !k.zslope) {
        const bool program = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
        k.zbias = kOverlayBias;
        if (program) k.zslope = kOverlaySlope * (bound_ds_ && bound_ds_->gw ? float(bound_ds_->w) / bound_ds_->gw : 1.0f);
    }
}

void KeyRasterizer(const State& s, const Assembled& a, PsoKey& k) {
    uint32_t cull = s.rs[kRsCullMode];
    k.cull = cull != 0 && a.topology == Topology::Triangles;
    k.ccw = cull == kCullCw;  // culling clockwise leaves counter clockwise as the front
    k.fill = s.rs[kRsFillMode];
}

void D3D12Backend::BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k) {
    std::memset(&k, 0, sizeof(k));
    k.vs = vh;
    k.ps = ph;
    k.regs = a.regs;
    for (int r = 0; r < 16; r++) {
        if ((a.regs >> r) & 1) {
            const VertexElement& e = a.elements[size_t(r)];
            k.elements[r] = e.format | uint32_t(e.buffer) << 8 | uint32_t(e.offset) << 16;
        }
    }
    k.topo = uint32_t(a.topology);
    k.has_rt = bound_rt_ != nullptr;
    k.has_ds = bound_ds_ != nullptr;
    k.rtfmt = bound_rt_ ? bound_rt_->fmt : 0;
    KeyBlend(s, k);
    if (k.has_ds) KeyDepthStencil(s, a, k);
    KeyRasterizer(s, a, k);
}

// alpha test off: compare always, in Cmp() minus 1 terms like the enabled test
constexpr float kAlphaTestAlways = float(D3D12_COMPARISON_FUNC_ALWAYS - 1);

// D3DRS_FOGTABLEMODE values
constexpr uint32_t kFogTableNone = 0;
constexpr float kFogTableLinear = 3.0f;

// table mode none under a vertex program: oFog is the blend factor, passed on as linear fog from 1 to 0
void FillFogConstants(const State& s, bool vertex_program, DrawConstants& c) {
    if (!s.rs[kRsFogEnable]) return;
    if (vertex_program && s.rs[kRsFogTableMode] == kFogTableNone) {
        c.fog[0] = 1.0f;
        c.fog[1] = 0.0f;
        c.fog[2] = 0.0f;
        c.fog[3] = kFogTableLinear;
        return;
    }
    float scale = wide::g_fog_scale.load(std::memory_order_relaxed);  // mechassault-recomp patch: draw distance
    c.fog[0] = Bits(s.rs[kRsFogStart]) * scale;
    c.fog[1] = Bits(s.rs[kRsFogEnd]) * scale;
    c.fog[2] = Bits(s.rs[kRsFogDensity]) / scale;
    c.fog[3] = float(s.rs[kRsFogTableMode]);
}

void FillSurfaceConstants(const State& s, GuestExtent size, DrawConstants& c) {
    c.surf[0] = float(size.w);
    c.surf[1] = float(size.h);
    c.surf[2] = 1.0f / s.zscale;
    Color(s.rs[kRsFogColor], c.fog_color);
    c.misc[0] = float(SimpleState(s, kMAlphaRef) & 0xFF);
    c.misc[1] = SimpleState(s, kMAlphaTestEnable) ? float(Cmp(SimpleState(s, kMAlphaFunc)) - 1) : kAlphaTestAlways;
    c.misc[2] = float(Cmp(s.rs[kRsShadowFunc]) - 1);
    c.misc[3] = s.rs[kRsSpecularEnable] ? 1.0f : 0.0f;
}

void FillCombinerConstants(const State& s, DrawConstants& c) {
    for (int i = 0; i < 8; i++) {
        Color(SimpleState(s, kMPsConstant0 + i * 4), c.pc[i * 2]);
        Color(SimpleState(s, kMPsConstant1 + i * 4), c.pc[i * 2 + 1]);
    }
    Color(SimpleState(s, kMPsFinalConstant0), c.pc[16]);
    Color(SimpleState(s, kMPsFinalConstant1), c.pc[17]);
    Color(s.rs[kRsTextureFactor], c.tfactor);
}

constexpr float kGlowBoxTexels = 3.0f;  // console texels across the box each wide tap averages

void D3D12Backend::FillTexelConstants(int i, const TextureDesc& d, const DrawTextures& stages, DrawConstants& c) {
    c.texsize[i][0] = float(d.width);
    c.texsize[i][1] = float(d.height);
    if (!stages.rt[i]) return;
    float k = stages.k[i];
    // a 3 console texel box per tap keeps the console chain's glow width and brightness
    if (stages.wide[i] > 0) {
        float n = std::ceil(kGlowBoxTexels * stages.wide[i] * 0.5f);
        c.spread[i][0] = kGlowBoxTexels / (n * float(d.width) * k);
        c.spread[i][1] = kGlowBoxTexels / (n * float(d.height) * k);
        c.spread[i][2] = n;
    }
}

void D3D12Backend::FillTextureConstants(const State& s, const DrawShaders& sh, const DrawTextures& stages,
                                        DrawConstants& c) {
    for (int i = 0; i < 4; i++) {
        TextureDesc d;
        if (s.textures[size_t(i)] && Describe(s.textures[size_t(i)], d)) FillTexelConstants(i, d, stages, c);
        if (stages.rt[i]) c.rtshift[i] = RenderTargetShift(s, sh);
        const auto& t = s.tss[size_t(i)];
        c.bump[i][0] = Bits(t[kTssBumpEnvMat00]);
        c.bump[i][1] = Bits(t[kTssBumpEnvMat01]);
        c.bump[i][2] = Bits(t[kTssBumpEnvMat10]);
        c.bump[i][3] = Bits(t[kTssBumpEnvMat11]);
        c.bumpl[i][0] = Bits(t[kTssBumpEnvLScale]);
        c.bumpl[i][1] = Bits(t[kTssBumpEnvLOffset]);
    }
}

void MatMul(const float* x, const float* y, float* o) {
    for (int r = 0; r < 4; r++) {
        for (int col = 0; col < 4; col++) {
            o[r * 4 + col] = x[r * 4] * y[col] + x[r * 4 + 1] * y[4 + col] + x[r * 4 + 2] * y[8 + col] +
                             x[r * 4 + 3] * y[12 + col];
        }
    }
}

// HLSL mul(row vector, matrix) with column major packing wants the transpose
void Transpose(const float* m, float* o) {
    for (int r = 0; r < 4; r++) {
        for (int col = 0; col < 4; col++) o[col * 4 + r] = m[r * 4 + col];
    }
}

void InverseTranspose3x3(const float* wv, float* n) {
    float det = wv[0] * (wv[5] * wv[10] - wv[6] * wv[9]) - wv[1] * (wv[4] * wv[10] - wv[6] * wv[8]) +
                wv[2] * (wv[4] * wv[9] - wv[5] * wv[8]);
    float id = det != 0 ? 1.0f / det : 0.0f;
    for (int r = 0; r < 3; r++) {
        for (int col = 0; col < 3; col++) {
            int r1 = (r + 1) % 3;
            int r2 = (r + 2) % 3;
            int c1 = (col + 1) % 3;
            int c2 = (col + 2) % 3;
            n[r * 4 + col] = (wv[r1 * 4 + c1] * wv[r2 * 4 + c2] - wv[r1 * 4 + c2] * wv[r2 * 4 + c1]) * id;
        }
    }
}

// D3DTRANSFORMSTATETYPE indices into s.transforms
constexpr size_t kTsView = 2;
constexpr size_t kTsProjection = 3;
constexpr size_t kTsTexture0 = 16;
constexpr size_t kTsWorld = 256;

void FillTransformConstants(const State& s, GuestExtent size, DrawConstants& c) {
    uint32_t gw = size.w;
    uint32_t gh = size.h;
    // world, view, projection, then the viewport inside the target
    float wv[16];
    float wvp[16];
    MatMul(s.transforms[kTsWorld].data(), s.transforms[kTsView].data(), wv);
    MatMul(wv, s.transforms[kTsProjection].data(), wvp);
    const auto& v = s.viewport;
    float sx = float(v.w) / gw;
    float sy = float(v.h) / gh;
    float ox = (2.0f * v.x + v.w) / gw - 1;
    float oy = 1 - (2.0f * v.y + v.h) / gh;
    float vpm[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, v.max_z - v.min_z, 0, ox, oy, v.min_z, 1};
    float full[16];
    MatMul(wvp, vpm, full);
    Transpose(full, c.wvp);
    Transpose(wv, c.wv);
    // normals take the inverse transpose of the upper 3x3
    float n[16] = {};
    InverseTranspose3x3(wv, n);
    Transpose(n, c.wvn);
    for (int t = 0; t < 4; t++) Transpose(s.transforms[kTsTexture0 + size_t(t)].data(), c.tm[t]);
}

// D3DLIGHT8 as floats: Type, Diffuse[4], Specular[4], Ambient[4], Position[3], Direction[3], Range, Falloff,
// Attenuation0 to 2, Theta, Phi
constexpr int kLightFloats = 26;
constexpr int kLightDiffuse = 1;
constexpr int kLightSpecular = 5;
constexpr int kLightAmbient = 9;
constexpr int kLightPosition = 13;
constexpr int kLightDirection = 16;
constexpr int kLightRange = 19;
constexpr int kLightFalloff = 20;
constexpr int kLightAttenuation0 = 21;
constexpr int kLightAttenuation1 = 22;
constexpr int kLightAttenuation2 = 23;
constexpr int kLightTheta = 24;
constexpr int kLightPhi = 25;

void LightToView(const std::array<uint32_t, kLightFloats>& l, const float* vm, float (&o)[7][4]) {
    float f[kLightFloats];
    std::memcpy(f, l.data(), sizeof(f));
    for (int j = 0; j < 4; j++) {
        o[0][j] = f[kLightDiffuse + j];
        o[1][j] = f[kLightSpecular + j];
        o[2][j] = f[kLightAmbient + j];
    }
    const float* pos = f + kLightPosition;
    const float* dir = f + kLightDirection;
    for (int j = 0; j < 3; j++) {
        o[3][j] = pos[0] * vm[j] + pos[1] * vm[4 + j] + pos[2] * vm[8 + j] + vm[12 + j];
        o[4][j] = dir[0] * vm[j] + dir[1] * vm[4 + j] + dir[2] * vm[8 + j];
    }
    o[3][3] = f[kLightRange];
    o[4][3] = f[kLightFalloff];
    o[5][0] = f[kLightAttenuation0];
    o[5][1] = f[kLightAttenuation1];
    o[5][2] = f[kLightAttenuation2];
    o[6][0] = std::cos(f[kLightTheta] * 0.5f);
    o[6][1] = std::cos(f[kLightPhi] * 0.5f);
}

void FillLightConstants(const State& s, const FixedKey& fk, DrawConstants& c) {
    std::memcpy(c.mat, s.material.data(), sizeof(float) * 16);
    c.mat[4][0] = s.material[16];
    Color(s.rs[kRsAmbient], c.amb);
    // lights to view space
    const float* vm = s.transforms[kTsView].data();
    for (int i = 0; i < 8; i++) {
        if (!((fk.types >> (i * 2)) & 3)) continue;
        LightToView(s.lights[size_t(i)], vm, c.lt[i]);
    }
}

// a w buffer's clip range in the units of a draw's clip w
struct WRange {
    float near_w;
    float far_w;
};

// the projection's near and far clip w as D3DDevice_SetTransform finds them
WRange ProjectionWRange(const float* m) {
    float m33 = m[10];
    float m34 = m[11];
    float m43 = m[14];
    float m44 = m[15];
    if (m33 == m34 || m33 == 0) return {0, 1};
    return {m44 - m43 / m33 * m34, (m44 - m43) / (m33 - m34) * m34 + m44};
}

// NV097_SET_CLIP_MIN and MAX in buffer units, sent by D3DDevice_SetDepthClipPlanes
constexpr uint32_t kMClipMin = 0x394;
constexpr uint32_t kMClipMax = 0x398;
constexpr float kFallbackNear = 1.0f / 65536;  // of the far w, when no range is known

// Fixed function clip w is the host's view depth over the projection's range; a program's is in buffer units up to
// zscale, its near end the clip minimum the title sent
WRange DrawWRange(const State& s, bool program) {
    WRange r{0, s.zscale};
    if (!program) {
        r = ProjectionWRange(s.transforms[kTsProjection].data());
    } else if (SimpleState(s, kMClipMax)) {
        r.near_w = Bits(SimpleState(s, kMClipMin));
    }
    if (r.near_w <= 0 || r.near_w >= r.far_w) r.near_w = r.far_w * kFallbackNear;
    return r;
}

// ReversedDepthHlsl's zparams: x the w buffer's scale (0 for a z buffer), y its far w, z the polygon offset in units of
// the clip w for a w buffer, of depth for a z buffer
void D3D12Backend::FillDepthConstants(const State& s, const DrawShaders& sh, const PsoKey& k, DrawConstants& c) const {
    bool offset = OffsetsPolygons(s, Topology(k.topo));
    float units = offset ? Bits(SimpleState(s, kMDepthOffset)) : 0;
    if (s.rs[kRsZEnable] != kZUseW) {
        c.zparams[2] = units / s.zscale;
        return;
    }
    WRange r = DrawWRange(s, sh.prog);
    c.zparams[0] = r.near_w / (r.far_w - r.near_w);
    c.zparams[1] = r.far_w;
    c.zparams[2] = sh.prog ? units : units * r.far_w / s.zscale;
}

// a fresh copy of the draw's vertex constants, kept as the last upload
uint8_t* D3D12Backend::UploadVertexConstants(const State& s) {
    Alloc vc = Upload(sizeof(s.vsc), 256);
    std::memcpy(vc.cpu, s.vsc.data(), sizeof(s.vsc));
    std::memcpy(last_vsc_.data(), s.vsc.data(), sizeof(s.vsc));
    last_vsc_gpu_ = vc.gpu;
    return vc.cpu;
}

// mechassault-recomp patch: in widescreen, a HUD piece at the side of the 4:3 picture moves out to the screen's edge,
// keeping its distance from it, instead of staying beside the middle: how far, in target pixels before the squeeze
// (gpu/widescreen.h). Only in play (a frame drew 150 or more 3D draws into a 4:3 target, menus and 'Mech select draw
// few, and each frame since has moved HUD pieces, as a paused game's do) and only for flat XYZRHW draws of a texture drawn once a frame, wholly in the outer 36% of a side, before any
// text: text and framed boxes draw one texture many times (each glyph, each frame piece), and what is drawn after them
// stays with them (a popup's button icon) unless it is a HUD piece already moved in play (a paused game draws the HUD
// after its popup). So a message box, subtitles and their icons keep the 4:3 layout. Splitscreen draws each HUD texture
// once per player: the title's known pieces (wide::KnownHud) still move, each to its own side.
float D3D12Backend::HudShift(const State& s, GuestExtent size, float factor) {
    const Assembled& a = asm_;
    if (!a.pretransformed) {
        if (factor != 1.0f) hud_3d_now_++;
        return 0;
    }
    uint32_t tex = s.textures[0];
    hud_tex_now_[tex]++;
    // mechassault-recomp patch: the title screen's logo drawn this frame (wide::SetTitlePictures)
    if (tex && !hud_title_now_ && wide::TitlePicture(HudSignature(tex))) hud_title_now_ = true;
    const VertexElement& e = a.elements[0];
    const VertexBuffer& b = a.buffers[e.buffer];
    const bool readable = b.src && b.stride && e.format == DXGI_FORMAT_R32G32B32A32_FLOAT;
    float lo = 1e30f, hi = -1e30f, top = 1e30f, bottom = -1e30f;
    for (uint32_t off = e.offset; readable && off + 8 <= b.bytes; off += b.stride) {
        float p[2];
        std::memcpy(p, b.src + off, 8);
        lo = std::min(lo, p[0]);
        hi = std::max(hi, p[0]);
        top = std::min(top, p[1]);
        bottom = std::max(bottom, p[1]);
    }
    // mechassault-recomp patch (issue #10): which halves of the picture a texture was drawn in this frame
    if (readable && size.w) hud_sides_now_[tex] |= lo + hi > float(size.w) ? 2 : 1;
    auto last = hud_tex_last_.find(tex);
    uint32_t uses = last == hud_tex_last_.end() ? 1 : last->second;
    // mechassault-recomp patch: a known HUD piece drawn once for each player of a splitscreen game (up to four) is not
    // text: it is placed in its player's half (below). Only when last frame's copies were in both halves: a radar
    // blip is a known piece too, drawn once per 'Mech it shows, all on the one radar (issue #10: two blips took the
    // splitscreen shift and sat outside the radar)
    const bool known_many = uses >= 2 && HudSignatureKnown(tex);
    auto sides = hud_sides_last_.find(tex);
    const bool split = known_many && uses <= 4 && sides != hud_sides_last_.end() && sides->second == 3;
    const bool many = uses > 1 && !known_many;
    if (many) hud_text_ = true;
    const bool edges = app::Get().hud_edges;
    if (factor == 1.0f || !hud_play_ || !size.w || (!split && !edges && !hud_split_game_ && hud_rects_last_.empty()))
        return 0;
    if (!readable) return 0;
    float w = float(size.w);
    // mechassault-recomp patch (issue #10): a small draw wholly inside a HUD piece moved this frame or the last (the
    // radar's blips: an enemy's square, a nav point's triangle) moves with it, whatever it is taken for below: a blip
    // drawn more than once a frame counts as text, and one not yet learned would otherwise stay in the 4:3 layout,
    // outside the radar that moved
    // the ammo count is written in the font of the popups (a kNotHud picture, drawn once a glyph): with no popup up, its
    // digits inside the gauge go with the gauge (v0.8.3 left the number in the 4:3 place, beside the gauge); under a
    // popup, which stops the game, only the glyphs where the digits last were
    // a larger picture inside a moved piece, not known yet (the weapon symbol, its level bars), is the HUD's too: it is
    // learned at once, with no popup up, and not only once a frame without text has shown it
    const bool popup = hud_box_last_ || hud_box_now_, not_hud = wide::NotHud(HudSignature(tex));
    if (edges || !hud_rects_last_.empty()) {
        for (const auto* rects : {&hud_rects_now_, &hud_rects_last_})
            for (const auto& r : *rects) {
                const float rw = r[2] - r[0], rh = r[3] - r[1];
                if (r[4] == 0 || lo < r[0] - 1 || hi > r[2] + 1 || top < r[1] - 1 || bottom > r[3] + 1) continue;
                const bool fits = hi - lo <= 0.5f * rw && bottom - top <= 0.5f * rh;
                if (fits && not_hud && uses > 1) {
                    const std::array<float, 4> glyph{lo, top, hi, bottom};
                    if (popup && std::find(hud_digits_.begin(), hud_digits_.end(), glyph) == hud_digits_.end()) continue;
                    if (!popup) {
                        if (hud_digits_.size() >= 16) hud_digits_.erase(hud_digits_.begin());
                        hud_digits_.push_back(glyph);
                    }
                    return r[4];
                }
                if (fits && !not_hud) return r[4];
                if (!fits && !not_hud && !popup && uses == 1 && r[5] == 0 && !HudSignatureKnown(tex)) hud_sticky_.insert(tex);
            }
    }
    bool text = many || (hud_text_ && !hud_sticky_.count(tex) && !HudSignatureKnown(tex));
    if (text && hud_rects_last_.empty()) return 0;
    // mechassault-recomp patch: a piece over half the picture high is a popup's side line, never the HUD, even when
    // learned as a popup faded out (j 2026-11-26: Basic Controls' box lost its sides to the screen's edges)
    // mechassault-recomp patch: a popup's box (Basic Controls, the pause menu): wide and tall but not the whole screen.
    // While one is up, its text stays with it (its last line and Continue were taken by the gauge's shift)
    // (issue #8) not, in a splitscreen game, a flat draw wholly in one player's half: the game darkens or flashes a
    // player's whole view with one (a player's 2-player Grinder video, and a local 2-player Grinder: an untextured
    // quad over x 0..320 or 320..640, y 0..480, each frame while it lasts), and taking it for a popup's box left that
    // frame's and the next one's player pieces in the 4:3 place: the aiming reticle and the weapon symbol, ammo count,
    // jump jets' arrow and defence arc inside the gauge jumped toward the middle and back. The pause menu's box spans
    // the line between the halves
    const bool one_view = hud_split_game_ && (hi <= 0.5f * w + 1.0f || lo >= 0.5f * w - 1.0f);
    if (hi - lo > 0.4f * w && hi - lo < 0.95f * w && size.h && bottom - top > 0.25f * float(size.h) && !one_view)
        hud_box_now_ = true;
    if (size.h && bottom - top > 0.5f * float(size.h)) return 0;
    float out = 0.5f * w * (1.0f / factor - 1.0f);
    if (split) {
        // mechassault-recomp patch: splitscreen (j 2026-11-26). Each player's half of the picture is widened about its
        // own middle, so its HUD is too: half of `out` toward that half's outer side puts the aiming brackets where the
        // 'Mech aims. With HUD at the edges, a piece in the outer or inner part of its half then moves the other half
        // of `out` toward that side, and the half's pieces a little further out (2.4% of the width), so the radar and
        // the gauge sit as far from the half's edges as from the line between the halves.
        const bool right = lo + hi > w;
        const float hw = 0.5f * w, mid = (0.5f * (lo + hi) - (right ? hw : 0.0f)) / hw;  // 0..1 across its half
        const float outward = right ? 1.0f : -1.0f;
        float shift = outward * 0.5f * out;
        if (edges && (mid < 0.4f || mid > 0.6f)) {  // by its middle, so a radar's pieces all go one way
            shift += (mid < 0.4f ? -0.5f : 0.5f) * out;
            shift += outward * 0.024f * w;
        }
        hud_moved_++;
        hud_split_now_ = true;
        hud_sticky_.insert(tex);
        hud_rects_now_.push_back({lo, top, hi, bottom, shift, 1.0f});
        return shift;
    }
    // mechassault-recomp patch: in a splitscreen game (the known pieces split last frame), any other piece wholly in
    // one player's half is that player's too, when its picture is drawn up to four times a frame (once per player) or
    // every copy last frame was in that same half: its aiming reticle (each 'Mech's weapon has its own picture, and
    // only the default 'Mech's is known, so two players in other 'Mechs had theirs left in the 4:3 place), a lock-on
    // bracket over an enemy, which only one player may draw. It takes its half's widening like the known pieces, so it
    // sits where that player's 'Mech aims (a 4K player's report on v0.8.1: both reticles sat toward the screen's
    // middle). Not while a popup's box is up (the pause menu stays whole), and not a picture drawn many times in both
    // halves (a font: a line across the middle would come apart; text by a moved piece still follows it, below)
    const bool one_half = sides != hud_sides_last_.end() && sides->second == (lo + hi > w ? 2 : 1);
    if (hud_split_game_ && (uses <= 4 || one_half) && !hud_box_last_ && !hud_box_now_ &&
        !wide::NotHud(HudSignature(tex)) && (hi <= 0.5f * w || lo >= 0.5f * w) && hi - lo < 0.45f * w) {
        // a piece over a known one (a gauge's fill bar, drawn once when only one player's shows) takes that one's
        // shift, so it stays in its gauge with HUD at the edges, and so does text near one (the ammo count)
        const bool right = lo + hi > w;
        const float reach = many ? 0.08f * w : 0.0f;
        auto over = [&]() {
            for (const auto* rects : {&hud_rects_now_, &hud_rects_last_})
                for (const auto& r : *rects)
                    if (r[5] == 1.0f && (r[0] + r[2] > w) == right && lo < r[2] + reach && hi > r[0] - reach &&
                        top < r[3] + reach && bottom > r[1] - reach)
                        return r[4];
            return (right ? 0.5f : -0.5f) * out;
        };
        const float shift = over();
        hud_moved_++;
        hud_rects_now_.push_back({lo, top, hi, bottom, shift, 2.0f});
        return shift;
    }
    // mechassault-recomp patch: a popup's pieces the title lists as never HUD (wide::SetNotHud) keep the 4:3 layout
    if (wide::NotHud(HudSignature(tex))) return 0;
    float shift = !edges ? 0.0f : lo > 0.5f && hi <= 0.36f * w ? -out : hi < w - 0.5f && lo >= 0.64f * w ? out : 0.0f;
    bool known = hud_sticky_.count(tex) != 0;
    if (!edges && !text) return 0;  // only text by a splitscreen player's piece moves without HUD at the edges
    if (!text && !known && (hud_text_last_ || !wide::g_hud_learn)) {
        // mechassault-recomp patch: a piece the title knows by its picture moves at once (wide::KnownHud), and so does
        // one drawn once beside a piece that moved last frame, with no popup up: a timed match has text on screen in
        // every frame, and the jump jets' symbol and the defence's arc, drawn before it, were never learned there
        // (v0.8.3 in LAN Destruction: both stayed in the 4:3 place while the gauge moved)
        auto beside = [&]() {
            if (shift == 0 || hud_box_last_ || hud_box_now_ || !wide::g_hud_learn) return false;
            const float reach = 0.08f * w;
            for (const auto& r : hud_rects_last_)
                if (r[5] == 0 && r[4] == shift && lo < r[2] + reach && hi > r[0] - reach && top < r[3] + reach &&
                    bottom > r[1] - reach)
                    return true;
            return false;
        };
        if (!HudSignatureKnown(tex) && !beside()) return 0;
        known = true;
        hud_sticky_.insert(tex);
    }
    if (text) {
        // text in the outer part only moves when it sits by a HUD piece moved last frame, on the same side (each
        // glyph is a draw of its own, so a message box's text reaching that far would otherwise come apart); by a
        // splitscreen player's piece it takes that piece's shift
        if (hud_box_last_) return 0;
        float reach = 0.08f * w;
        for (const auto& r : hud_rects_last_) {
            bool by = lo < r[2] + reach && hi > r[0] - reach && top < r[3] + reach && bottom > r[1] - reach;
            if (by && r[5] != 0) return r[4];
            if (by && shift != 0 && r[4] == shift) return shift;
        }
        return 0;
    }
    if (shift != 0) {
        hud_moved_++;
        if (!known) hud_learn_now_.push_back(tex);
        hud_rects_now_.push_back({lo, top, hi, bottom, shift, 0.0f});
    }
    return shift;
}

// mechassault-recomp patch: a flat draw of a provided prompt image into a 4:3 target: its rectangle where it lands on
uint64_t D3D12Backend::HudSignature(uint32_t header) {
    TextureDesc d;
    if (!header || !Describe(header, d) || !d.data) return 0;
    auto it = hud_sigs_.find(header);
    if (it != hud_sigs_.end() && it->second.first == d.data) return it->second.second;
    uint32_t bytes = std::min<uint32_t>(LevelSize(d, 0), 1u << 20);
    const void* p = kernel::HostPtr(d.data);
    uint64_t dims[3] = {d.width, d.height, d.format};
    uint64_t sig = p ? Hash(p, bytes, Hash(dims, sizeof(dims))) : 0;
    hud_sigs_[header] = {d.data, sig};
    return sig;
}

// the picture (after the widescreen squeeze and HudShift), for clicks on it (gpu/prompts.h)
void D3D12Backend::RecordPrompt(GuestExtent size, const DrawConstants& c) {
    const Assembled& a = asm_;
    if ((!bound0_key_ && !bound0_bar_) || !a.pretransformed || !size.w || !size.h || size.w * 3 != size.h * 4) return;
    if (!bound0_bar_ && !texturedumper::IsProvided(bound0_key_)) return;
    const VertexElement& e = a.elements[0];
    const VertexBuffer& b = a.buffers[e.buffer];
    if (!b.src || !b.stride || e.format != DXGI_FORMAT_R32G32B32A32_FLOAT) return;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (uint32_t off = e.offset; off + 8 <= b.bytes; off += b.stride) {
        float p[2];
        std::memcpy(p, b.src + off, 8);
        x0 = std::min(x0, p[0]), x1 = std::max(x1, p[0]);
        y0 = std::min(y0, p[1]), y1 = std::max(y1, p[1]);
    }
    if (x1 < x0) return;
    float w = float(size.w), h = float(size.h);
    float k = c.wide[0] > 0 ? c.wide[0] : 1.0f;
    auto squeeze = [&](float x) { return w * 0.5f + (x + c.wide[2] - w * 0.5f) * k; };
    prompts_now_.push_back(
        {bound0_bar_ ? kPromptHighlight : bound0_key_, squeeze(x0) / w, y0 / h, squeeze(x1) / w, y1 / h});
}

void D3D12Backend::UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                                   GuestExtent size, DrawConstants& c) {
    // the extension edits the uploaded copy, so its draws always get their own
    bool same = !ext_ && last_vsc_gpu_ && !std::memcmp(last_vsc_.data(), s.vsc.data(), sizeof(s.vsc));
    uint8_t* vsc = same ? nullptr : UploadVertexConstants(s);
    FillSurfaceConstants(s, size, c);
    // points: host pixels per console pixel, also keeps them off the far edge pull out of screen passes
    if (k.topo == uint32_t(Topology::Points)) c.surf[3] = TargetScale();
    FillFogConstants(s, sh.prog, c);
    FillCombinerConstants(s, c);
    if (ext_) ext_->Constants(reinterpret_cast<float(*)[4]>(vsc), c.ext, bound_rt_, k.blend ? k.src : 1);
    FillDepthConstants(s, sh, k, c);
    FillTextureConstants(s, sh, stages, c);
    if (soft_draw_) {  // mechassault-recomp patch: soft shadow edges (kSoftShadowHlsl)
        std::memcpy(c.texsize[2], soft_c_[0], sizeof(soft_c_[0]));
        std::memcpy(c.texsize[3], soft_c_[1], sizeof(soft_c_[1]));
    }
    // breakdown-recomp patch: true widescreen (gpu/widescreen.h)
    bool reads_target = false;
    // only stages the shader reads: the HUD keeps a glow buffer bound that it never samples
    for (int i = 0; i < 4; i++)
        reads_target |= ((sh.sampled >> i) & 1) && (stages.rt[i] || (stages.info[i].flags & kTexTarget) != 0);
    c.wide[0] = gpu::wide::Factor(size.w, size.h, reads_target);
    if (c.wide[0] != 1.0f) {
        TextureDesc movie;
        c.wide[1] = s.textures[0] && Describe(s.textures[0], movie) && gpu::wide::MovieFormat(movie.format) ? 1.0f : 0.0f;
    }
    c.wide[2] = HudShift(s, size, c.wide[0]);
    RecordPrompt(size, c);
    if (sh.fixed_transform) {
        FillTransformConstants(s, size, c);
        FillLightConstants(s, sh.fk, c);
    }
    if (!last_dc_gpu_ || std::memcmp(&last_dc_, &c, sizeof(c))) {
        Alloc dc = Upload(sizeof(DrawConstants), 256);
        std::memcpy(dc.cpu, &c, sizeof(c));
        last_dc_ = c;
        last_dc_gpu_ = dc.gpu;
    }
    if (last_vsc_gpu_ != binds_.vsc) cl_->SetGraphicsRootConstantBufferView(0, last_vsc_gpu_);
    if (last_dc_gpu_ != binds_.dc) cl_->SetGraphicsRootConstantBufferView(1, last_dc_gpu_);
    binds_.vsc = last_vsc_gpu_;
    binds_.dc = last_dc_gpu_;
}

void D3D12Backend::CaptureTextures(const State& s, const DrawTextures& stages) {
    for (int i = 0; i < 4; i++) {
        ID3D12Resource* res = stages.res[i];
        TextureDesc d;
        if (!s.textures[size_t(i)] || !Describe(s.textures[size_t(i)], d)) continue;
        bool tg = targets_.count(SizedTargetKey(d.data, Format(d.format).depth, d.width, d.height));
        fprintf(cap_, " | t%d %08X fmt %X %ux%u%s%s", i, d.data, d.format, d.width, d.height, tg ? " target" : "",
                res ? "" : " unbound");
        if (res && !tg && stages.info[i].kind == kTex2D && cap_seen_.insert(d.data).second) {
            cap_tex_.push_back({res, stages.sv[i].Format, d.data, d.width, d.height});
        }
    }
}

// s.vsc holds the 192 vertex shader constants in hardware order: D3D register + 96
constexpr int kVsConstants = 192;
constexpr int kVsConstantBias = 96;

void D3D12Backend::CaptureInputs(const State& s, const Assembled& a, const DrawConstants& c) {
    fprintf(cap_, "\n     verts");
    uint32_t n = 0;
    for (int r = 0; r < 16; r++) n += (a.regs >> r) & 1;
    for (size_t v = 0; v < std::min<size_t>(4, n ? a.vertices.size() / (n * 4) : 0); v++) {
        fprintf(cap_, " [");
        for (uint32_t k = 0; k < n * 4; k++) fprintf(cap_, " %g", a.vertices[v * n * 4 + k]);
        fprintf(cap_, " ]");
    }
    for (int r = 0; r < kVsConstants; r++) {
        const auto& v = s.vsc[r];
        if (v[0] || v[1] || v[2] || v[3]) {
            fprintf(cap_, "\n     c%d %g %g %g %g", r - kVsConstantBias, v[0], v[1], v[2], v[3]);
        }
    }
    fprintf(cap_, "\n     pc");
    for (size_t r = 0; r < std::size(c.pc); r++) {
        fprintf(cap_, " (%.3f %.3f %.3f %.3f)", c.pc[r][0], c.pc[r][1], c.pc[r][2], c.pc[r][3]);
    }
}

// the draw's line: its state, then its textures
void D3D12Backend::CaptureDraw(const State& s, uint32_t prim, uint32_t count, const PsoKey& k, const DrawConstants& c,
                               const DrawTextures& stages) {
    fprintf(cap_,
            "%04u draw rt %08X ds %08X prim %u count %u vs %08X ps %08X blend %u %X %X zen %u %X zwrite %u "
            "zbias %d %.2f cull %u cw %X c0 %.3f %.3f %.3f %.3f",
            cap_i_++, s.rt.data, bound_ds_ ? s.zs.data : 0, prim, count, s.vs_handle, s.ps ? s.ps->handle : 0, k.blend,
            k.src, k.dst, k.zen, k.zfunc, k.zwrite, k.zbias, k.zslope, k.cull, k.wmask, c.pc[0][0], c.pc[0][1],
            c.pc[0][2], c.pc[0][3]);
    CaptureTextures(s, stages);
    // mechassault-recomp patch: fixed function stages that generate coordinates or transform them: the generation
    // (D3DTSS_TEXCOORDINDEX's high word), the transform flags and matrix, and the view they are relative to
    if (!(s.vs_handle & 1)) {
        bool any = false;
        for (int t = 0; t < 4; t++) {
            uint32_t tci = s.tss[size_t(t)][kTssTexCoordIndex], ttf = s.tss[size_t(t)][kTssTextureTransformFlags];
            if (!(tci >> 16) && !ttf) continue;
            const float* m = s.transforms[16 + size_t(t)].data();
            fprintf(cap_, "\n     t%d gen %X set %X ttf %X tm", t, tci >> 16, tci & 0xFFFF, ttf);
            for (int i = 0; i < 16; i++) fprintf(cap_, " %.3f", m[i]);
            any = true;
        }
        if (any) {
            const float* v = s.transforms[2].data();
            fprintf(cap_, "\n     view");
            for (int i = 0; i < 16; i++) fprintf(cap_, " %.3f", v[i]);
        }
    }
}

// small draws: their inputs and constants; then ends the draw's line
void D3D12Backend::EndDrawCapture(const State& s, const Assembled& a, uint32_t count, const DrawConstants& c) {
    if (count <= kQuadVertices) CaptureInputs(s, a, c);
    fputc('\n', cap_);
}

// each shader once, as translated
void D3D12Backend::CaptureShader(const char* kind, uint64_t key, const std::string& src) {
    if (!cap_sh_.insert(key).second) return;
    char name[48];
    snprintf(name, sizeof(name), "%s_%016llX.hlsl", kind, (unsigned long long)key);
    if (FILE* f = _wfopen((cap_dir_ / name).c_str(), L"w")) {
        fwrite(src.data(), 1, src.size(), f);
        fclose(f);
    }
    fprintf(cap_, "     %s\n", name);
}

void D3D12Backend::CaptureShaders(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk) {
    std::string src = ReversedDepthHlsl(VertexHlsl(s, a, sh));
    CaptureShader("vs", sh.vkey, sh.quad ? QuadHlsl(std::move(src)) : src);
    CaptureShader("ps", sh.pkey, PixelHlsl(pk));
}

D3D12_SRV_DIMENSION NullViewDimension(uint8_t kind) {
    if (kind == kTexCube) return D3D12_SRV_DIMENSION_TEXTURECUBE;
    if (kind == kTex3D) return D3D12_SRV_DIMENSION_TEXTURE3D;
    return D3D12_SRV_DIMENSION_TEXTURE2D;
}

// A small draw whose every float2 input lies in 0..1: sprites, HUD pieces, text, full screen passes. The console's
// pixel centres sample such a quad from its first texel to half a texel short of its far edge; upscaled, the far
// edge's last half texel is drawn too, and wrapped it blends in the opposite edge (thin dark lines on HUD sprites).
// Clamped, it takes the edge texel instead, which a wrapped texture used once over 0..1 has there anyway.
bool UnitTexcoords(const Assembled& a) {
    constexpr float kLo = -1e-4f;
    constexpr float kHi = 1.0001f;
    constexpr uint32_t kSmallDrawVertices = 4096;  // most vertices a small draw has
    if (!a.vertices.empty() || !a.vertex_count || a.vertex_count > kSmallDrawVertices) return false;
    bool any = false;
    for (int r = 0; r < 16; r++) {
        const VertexElement& e = a.elements[size_t(r)];
        if (!(a.regs >> r & 1) || e.format != DXGI_FORMAT_R32G32_FLOAT) continue;
        const VertexBuffer& vb = a.buffers[e.buffer];
        if (!vb.src || !vb.stride || uint64_t(a.vertex_count) * vb.stride > vb.bytes) return false;
        for (uint32_t v = 0; v < a.vertex_count; v++) {
            float uv[2];
            std::memcpy(uv, vb.src + size_t(v) * vb.stride + e.offset, sizeof(uv));
            if (!(uv[0] >= kLo && uv[0] <= kHi && uv[1] >= kLo && uv[1] <= kHi)) return false;
        }
        any = true;
    }
    return any;
}

// UnitTexcoords only changes stages that wrap
bool AnyStageWraps(const State& s) {
    for (const auto& t : s.tss) {
        if (t[kTssAddressU] == kTaddressWrap || t[kTssAddressV] == kTaddressWrap) return true;
    }
    return false;
}

// the first slot of the stages' four views, made only when this frame has not made the same set yet
uint32_t D3D12Backend::EnsureViewSet(const DrawTextures& stages) {
    if (view_sets_frame_ != frame_) {
        view_sets_.clear();
        view_sets_frame_ = frame_;
    }
    uint64_t key = Hash(stages.sv, sizeof(stages.sv), Hash(stages.res, sizeof(stages.res)));
    auto it = view_sets_.find(key);
    if (it != view_sets_.end()) return it->second;
    uint32_t slot = AllocSrvSlots(4);
    for (int i = 0; i < 4; i++) {
        dev_->CreateShaderResourceView(stages.res[i], &stages.sv[i], Cpu(srv_heap_.Get(), slot + i, srv_inc_));
    }
    view_sets_[key] = slot;
    return slot;
}

// a stage without a texture gets a null view of its kind; the samplers read the views after
void D3D12Backend::SetTextureViewsAndSamplers(const State& s, const Assembled& a, DrawTextures& stages) {
    for (int i = 0; i < 4; i++) {
        if (stages.res[i]) continue;
        stages.sv[i].ViewDimension = NullViewDimension(stages.info[i].kind);
        stages.sv[i].Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    uint32_t views = EnsureViewSet(stages);
    if (views != binds_.views) cl_->SetGraphicsRootDescriptorTable(2, Gpu(srv_heap_.Get(), views, srv_inc_));
    binds_.views = views;
    uint32_t samplers = EnsureStageSamplers(s, stages, AnyStageWraps(s) && UnitTexcoords(a));
    if (samplers != binds_.samplers) cl_->SetGraphicsRootDescriptorTable(3, Gpu(smp_heap_.Get(), samplers, smp_inc_));
    binds_.samplers = samplers;
}

// viewport covers the target, the guest viewport is in the shader; scissor clips to it
void D3D12Backend::SetViewportScissor(const State& s, uint32_t gw) {
    float W = float(bound_rt_ ? bound_rt_->w : bound_ds_->w);
    float H = float(bound_rt_ ? bound_rt_->h : bound_ds_->h);
    D3D12_VIEWPORT vp{0, 0, W, H, 0, 1};
    float sc = W / gw;
    LONG x0 = LONG(s.viewport.x * sc);
    LONG y0 = LONG(s.viewport.y * sc);
    LONG x1 = LONG((s.viewport.x + s.viewport.w) * sc);
    LONG y1 = LONG((s.viewport.y + s.viewport.h) * sc);
    if (s.scissor_count) {
        x0 = std::max(x0, LONG(s.scissors[0] * sc));
        y0 = std::max(y0, LONG(s.scissors[1] * sc));
        x1 = std::min(x1, LONG(s.scissors[2] * sc));
        y1 = std::min(y1, LONG(s.scissors[3] * sc));
    }
    D3D12_RECT rect{std::clamp<LONG>(x0, 0, LONG(W)), std::clamp<LONG>(y0, 0, LONG(H)),
                    std::clamp<LONG>(x1, 0, LONG(W)), std::clamp<LONG>(y1, 0, LONG(H))};
    bool same = binds_.rasterizer && !std::memcmp(&vp, &binds_.viewport, sizeof(vp)) &&
                !std::memcmp(&rect, &binds_.scissor, sizeof(rect));
    if (same) return;
    cl_->RSSetViewports(1, &vp);
    cl_->RSSetScissorRects(1, &rect);
    binds_.rasterizer = true;
    binds_.viewport = vp;
    binds_.scissor = rect;
}

void D3D12Backend::SetBlendFactorStencilRef(const State& s) {
    float bf[4];
    Color(SimpleState(s, kMBlendColor), bf);
    uint32_t ref = SimpleState(s, kMStencilRef) & 0xFF;
    if (binds_.output && !std::memcmp(bf, binds_.blend, sizeof(bf)) && ref == binds_.stencil) return;
    cl_->OMSetBlendFactor(bf);
    cl_->OMSetStencilRef(ref);
    binds_.output = true;
    std::memcpy(binds_.blend, bf, sizeof(bf));
    binds_.stencil = ref;
}

D3D_PRIMITIVE_TOPOLOGY PrimitiveTopology(const Assembled& a) {
    if (a.topology == Topology::Points) return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    if (a.topology == Topology::Lines) {
        return a.strip ? D3D_PRIMITIVE_TOPOLOGY_LINESTRIP : D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    }
    return a.strip ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
}

void D3D12Backend::UploadVertexBuffers(const Assembled& a) {
    D3D12_VERTEX_BUFFER_VIEW vbv[16];
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        const VertexBuffer& b = a.buffers[i];
        Alloc vb = Upload(b.bytes, 16);
        std::memcpy(vb.cpu, b.src, b.bytes);
        vbv[i] = {vb.gpu, b.bytes, b.stride};
    }
    cl_->IASetVertexBuffers(0, a.buffer_count, vbv);
}

void D3D12Backend::DrawGeometry(const Assembled& a) {
    UploadVertexBuffers(a);
    D3D_PRIMITIVE_TOPOLOGY topology = PrimitiveTopology(a);
    if (topology != binds_.topology) cl_->IASetPrimitiveTopology(topology);
    binds_.topology = topology;
    if (a.index_count) {
        uint32_t ibytes = a.index_count * (a.index16 ? 2 : 4);
        Alloc ib = Upload(ibytes, 4);
        std::memcpy(ib.cpu, a.index_src, ibytes);
        D3D12_INDEX_BUFFER_VIEW ibv{ib.gpu, ibytes, a.index16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
        cl_->IASetIndexBuffer(&ibv);
        cl_->DrawIndexedInstanced(a.index_count, 1, 0, a.base_vertex, 0);
    } else {
        cl_->DrawInstanced(a.draw_count, 1, 0, 0);
    }
    if (gm_state_ == 1) {  // mechassault-recomp patch (overnight audit)
        uint32_t vb = 0;
        for (uint32_t i = 0; i < a.buffer_count; i++) vb += a.buffers[i].bytes;
        GpuMark("draw", a.index_count ? a.index_count : a.draw_count, vb, bound_rt_);
        gm_draw_++;
    }
}

// calls the extension's EndDraw on every return from Draw once made
struct DrawEnd {
    Extension* e;
    ~DrawEnd() {
        if (e) e->EndDraw();
    }
};

// Assemble, timed and counted
bool D3D12Backend::AssembleDraw(const State& s, uint32_t prim, uint32_t start, uint32_t count,
                                const uint8_t* indices, Assembled& a) {
    bool assembled;
    {
        PerfScope perf_assemble{g_perf.assemble};
        assembled = Assemble(s, prim, start, count, indices, a);
    }
    g_perf.verts += a.vertex_count;
    g_perf.raw += a.vertices.empty();
    return assembled;
}

bool D3D12Backend::EnsureQueries() {
    if (query_counts_) return true;
    D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_OCCLUSION, kQueries, 0};
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd = BufferDesc(uint64_t(kQueries) * sizeof(uint64_t));
    void* p = nullptr;
    bool made = SUCCEEDED(dev_->CreateQueryHeap(&qd, IID_PPV_ARGS(&query_heap_))) &&
                SUCCEEDED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                        nullptr, IID_PPV_ARGS(&query_rb_))) &&
                SUCCEEDED(query_rb_->Map(0, nullptr, &p));
    if (!made) {
        LOG_FIRST(1, "d3d12: no occlusion queries, visibility tests stay pending");
        return false;
    }
    query_counts_ = static_cast<const uint64_t*>(p);
    return true;
}

// a draw while the title counts visible pixels gets an occlusion query of its own, kNoQuery otherwise
uint32_t D3D12Backend::BeginCountedDraw(const State& s) {
    if (!s.simple[kMCountEnable >> 2] || !EnsureQueries()) return kNoQuery;
    uint32_t query = query_next_++ % kQueries;
    cl_->BeginQuery(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, query);
    return query;
}

void D3D12Backend::EndCountedDraw(uint32_t query) {
    if (query == kNoQuery) return;
    cl_->EndQuery(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, query);
    uint64_t at = uint64_t(query) * sizeof(uint64_t);
    cl_->ResolveQueryData(query_heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, query, 1, query_rb_.Get(), at);
    counted_.push_back({query, SamplesPerPixel()});
}

// the console counts its own pixels: the bound target's scale and multisampling come out
float D3D12Backend::SamplesPerPixel() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw || !t->gh) return 1;
    float area = float(t->w) * float(t->h) / (float(t->gw) * float(t->gh));
    return area * float(t->res->GetDesc().SampleDesc.Count);
}

// reports whose draws the GPU has finished, written as the console's GPU writes them: time, count, then 0 for done
void D3D12Backend::DeliverReports() {
    constexpr uint32_t kTime = 0;
    constexpr uint32_t kTimeHigh = 4;
    constexpr uint32_t kCount = 8;
    constexpr uint32_t kStatus = 12;
    uint64_t done = fence_->GetCompletedValue();
    while (!reports_.empty() && reports_.front().fence <= done) {
        const Report& r = reports_.front();
        double pixels = 0;
        for (const Query& q : r.queries) pixels += double(query_counts_[q.index]) / q.samples_per_pixel;
        kernel::W32(r.va + kTime, uint32_t(presents_));
        kernel::W32(r.va + kTimeHigh, 0);
        kernel::W32(r.va + kCount, uint32_t(std::lround(pixels)));
        std::atomic_thread_fence(std::memory_order_release);
        kernel::W32(r.va + kStatus, 0);
        reports_.pop_front();
    }
}

constexpr uint32_t kPointList = 1;   // D3DPT_POINTLIST
constexpr uint32_t kTopDisable = 1;  // the XDK's D3DTOP_DISABLE
constexpr int kSpriteStage = 3;

// a program's point sprites under the fixed function stages: the XDK builds their combiners from stage 3 alone,
// the stage with the sprite's coordinates; a pixel shader reads t3 itself. SpriteStageZero disables stage 3.
bool SpriteOnStage3(const State& s, uint32_t prim) {
    bool prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    bool stage3 = s.tss[kSpriteStage][kTssColorOp] != kTopDisable;
    return prim == kPointList && prog && !s.ps && s.rs[kRsPointSpriteEnable] && stage3;
}

// stage 3 drawn as stage 0, the only stage
State SpriteStageZero(const State& s) {
    State moved = s;
    moved.tss[0] = s.tss[kSpriteStage];
    moved.textures[0] = s.textures[kSpriteStage];
    moved.palettes[0] = s.palettes[kSpriteStage];
    for (int i = 1; i < 4; i++) {
        moved.tss[i][kTssColorOp] = kTopDisable;
        moved.tss[i][kTssAlphaOp] = kTopDisable;
        moved.textures[i] = 0;
    }
    return moved;
}

// mechassault-recomp patch (graphics investigation, 2026-12-20): F1 > Graphics > Terrain filtering. The world draws
// that carry two texture coordinate sets are MechAssault's terrain (a whole-map colour map and lightmap on one set, the
// tiled detail textures on the other) and its lightmapped buildings and cliffs (lightmap and texture): their 2D,
// bilinearly filtered stages read as a cubic B-spline where magnified (shaders.cpp kSmoothHlsl). Models, effects, the
// sky, the HUD and the menus draw with one set or none and are left alone. A view only: nothing the game reads changes.
void MarkSmoothStages(const State& s, bool pretransformed, PixelKey& pk) {
    if (!g_smooth_magnified || pretransformed || (s.vs_handle & 1)) return;
    if (((s.vs_handle >> 8) & 0xF) < 2) return;  // D3DFVF_TEXCOUNT
    for (int i = 0; i < 4; i++) {
        TexInfo& t = pk.tex[i];
        if (t.kind != kTex2D || t.rect || t.shadow || (t.flags & kTexWide)) continue;
        if (s.tss[size_t(i)][kTssMagFilter] < kTexfLinear) continue;  // a point sampled stage stays as it is
        t.flags |= kTexSmooth;
    }
}

// mechassault-recomp patch (soft shadows, j 2026-12-20): F1 > Graphics > Shadow edges. MechAssault draws a 'Mech's
// shadow as stencil volumes, then one untextured screen quad, stencil tested and blended by its alpha, darkens where the
// stencil marks shadow. That quad draws here without the stencil test, reading copies of the depth buffer and its
// stencil (stages 2 and 3, kTexStencil) to give the darkening a soft edge (shaders.cpp kSoftShadowHlsl). Only a quad
// that writes no stencil, tests no depth and blends by source alpha qualifies: nothing else changes, nothing the game
// reads changes.
constexpr float kSoftShadowRadius = 1.5f;      // console pixels each side of the edge
constexpr float kSoftShadowDepthTol = 0.04f;   // taps further than this share of the centre's depth do not count

bool D3D12Backend::SoftShadowDraw(const State& s, const Assembled& a, DrawTextures& stages) {
    if (!g_soft_shadows || !a.pretransformed || s.ps || !s.rs[kRsStencilEnable] || !bound_ds_ || !bound_rt_) return false;
    if (!SimpleState(s, kMBlendEnable) || SimpleState(s, kMSrcBlend) != 0x302) return false;  // GL_SRC_ALPHA
    if (s.rs[kRsZEnable] && SimpleState(s, kMZWriteEnable)) return false;
    bool keeps = StencilOp(s.rs[kRsStencilFail]) == D3D12_STENCIL_OP_KEEP &&
                 StencilOp(SimpleState(s, kMStencilZFail)) == D3D12_STENCIL_OP_KEEP &&
                 StencilOp(SimpleState(s, kMStencilPass)) == D3D12_STENCIL_OP_KEEP;
    if (!keeps && (SimpleState(s, kMStencilWriteMask) & 0xFF)) return false;
    for (int i = 0; i < 4; i++)
        if (s.textures[size_t(i)] || stages.res[i]) return false;
    Target& ds = *bound_ds_;
    if (!soft_z_ || soft_w_ != ds.w || soft_h_ != ds.h) {
        if (soft_z_) CurrentFrame().garbage.push_back(soft_z_);
        if (soft_st_) CurrentFrame().garbage.push_back(soft_st_);
        soft_z_.Reset();
        soft_st_.Reset();
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = ds.w;
        td.Height = ds.h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R32_TYPELESS;
        soft_z_state_ = soft_st_state_ = D3D12_RESOURCE_STATE_COPY_DEST;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, soft_z_state_, nullptr,
                                                 IID_PPV_ARGS(&soft_z_))))
            return false;
        td.Format = DXGI_FORMAT_R8_TYPELESS;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, soft_st_state_, nullptr,
                                                 IID_PPV_ARGS(&soft_st_)))) {
            soft_z_.Reset();
            return false;
        }
        soft_w_ = ds.w;
        soft_h_ = ds.h;
    }
    // the depth plane and the stencil plane, each into its own texture
    Transition(ds.res.Get(), ds.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(soft_z_.Get(), soft_z_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    Transition(soft_st_.Get(), soft_st_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    for (UINT plane = 0; plane < 2; plane++) {
        D3D12_TEXTURE_COPY_LOCATION src{ds.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        src.SubresourceIndex = plane;
        D3D12_TEXTURE_COPY_LOCATION dst{plane ? soft_st_.Get() : soft_z_.Get(),
                                        D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        dst.SubresourceIndex = 0;
        cl_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    GpuMark("soft shadow copy");
    Transition(soft_z_.Get(), soft_z_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(soft_st_.Get(), soft_st_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(ds.res.Get(), ds.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    for (int i = 2; i < 4; i++) {
        stages.res[i] = i == 2 ? soft_z_.Get() : soft_st_.Get();
        stages.sv[i] = {};
        stages.sv[i].Format = i == 2 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8_UINT;
        stages.sv[i].ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        stages.sv[i].Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        stages.sv[i].Texture2D.MipLevels = 1;
    }
    uint32_t mask = SimpleState(s, kMStencilMask) & 0xFF;
    soft_c_[0][0] = float(ds.w);
    soft_c_[0][1] = float(ds.h);
    soft_c_[0][2] = kSoftShadowDepthTol;
    soft_c_[0][3] = 0;
    soft_c_[1][0] = float(SimpleState(s, kMStencilRef) & mask);
    soft_c_[1][1] = float(mask);
    soft_c_[1][2] = float(Cmp(SimpleState(s, kMStencilFunc)));
    soft_c_[1][3] = kSoftShadowRadius * float(ds.w) / float(std::max(ds.gw, 1u));
    return true;
}

void D3D12Backend::Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) {
    if (SpriteOnStage3(s, prim)) {
        Draw(SpriteStageZero(s), prim, start, count, indices);
        return;
    }
    PerfScope perf_draw{g_perf.draw};
    g_perf.draws++;
    if (cap_) CapStep(s.rt);
    if (DepthCopy(s)) return;
    DrawEnd draw_end{ext_};
    if (ext_) ext_->BeginDraw(s);
    Assembled& a = asm_;
    g_fx.draws++;
    auto dropped = [](int why) {
        g_fx.dropped++;
        g_fx.dropped_by[why]++;
    };
    if (!AssembleDraw(s, prim, start, count, indices, a)) return dropped(0);
    // past the ring every upload is a buffer of its own: seconds lost on a frame that draws a whole level once
    if (CurrentFrame().used > kUploadSize - kUploadReserve) Submit(true);
    if (!BindTargets(s)) return dropped(1);
    if (ext_ && ext_->Bound(*this, s, bound_rt_, bound_ds_, a.pretransformed) && !BindTargets(s)) return dropped(5);

    // vertex shader
    DrawShaders sh = ClassifyShaders(s, a, count);
    if (sh.prog) EnsureProgramHash(s);
    sh.vkey = VertexKey(s, a, sh);
    EnsureVertexShader(s, a, sh);

    // stage textures, then the pixel shader made for them
    DrawTextures stages;
    if (!BindStageTexturesAndTargets(s, stages)) return dropped(2);
    soft_draw_ = SoftShadowDraw(s, a, stages);  // mechassault-recomp patch: soft shadow edges
    PixelKey pk = MakePixelKey(s, stages.info);
    pk.quad = sh.quad;
    MarkSmoothStages(s, a.pretransformed, pk);  // mechassault-recomp patch
    if (soft_draw_) pk.tex[2].flags = pk.tex[3].flags = kTexStencil;
    sh.pkey = Hash(&pk, sizeof(pk));
    sh.sampled = SampledStages(pk);
    EnsurePixelShader(pk, sh);
    if (!sh.vs_code || !sh.ps_code) return dropped(3);

    // pipeline
    PsoKey k;
    BuildPipelineKey(s, a, sh.vh, sh.ph, k);
    k.sprite = sh.sprite;
    if (soft_draw_) k.sten = k.sfunc = k.smask = k.swmask = k.sfail = k.szfail = k.spass = 0;  // soft shadow edges
    ID3D12PipelineState* pso = EnsurePipeline(k, sh.vs_code, sh.ps_code);
    if (!pso) return dropped(4);
    if (k.blend) {
        constexpr uint32_t kBlendOne = 1;  // D3DBLEND_ONE (Xbox): added onto the picture, as fire and flashes are
        if (k.dst == kBlendOne) g_fx.added++, g_fx.added_frame++;
        else g_fx.blended++;
    }
    {  // breakdown-recomp patch: pipeline recipes
        pipes::VertexGen vg;
        vg.prog = sh.prog ? s.vs->hash : 0;
        vg.prog_source = sh.prog ? s.vs->source : 0;
        vg.prog_dwords = sh.prog ? uint32_t(s.vs->program.size()) : 0;
        vg.decode = a.decode;
        vg.regs = a.regs;
        vg.quad = sh.quad;
        vg.sprite = sh.sprite;
        vg.pretransformed = !sh.prog && a.pretransformed;
        if (!sh.prog) vg.fk = sh.fk;
        pipes::Note(k, Hash(&k, sizeof(k)), pk, vg);
    }
    if (ext_) binds_ = {};  // the extension may set anything
    if (pso != binds_.pso) cl_->SetPipelineState(pso);
    binds_.pso = pso;

    // constants
    GuestExtent size;
    SurfaceSize(bound_rt_ ? s.rt : s.zs, size.w, size.h);
    DrawConstants c{};
    UploadConstants(s, sh, k, stages, size, c);
    if (ext_) binds_ = {};

    if (cap_) {
        CaptureDraw(s, prim, count, k, c, stages);
        EndDrawCapture(s, a, count, c);
        CaptureShaders(s, a, sh, pk);
    }

    // texture views and samplers, viewport and scissor, blend factor and stencil reference
    SetTextureViewsAndSamplers(s, a, stages);
    SetViewportScissor(s, size.w);
    SetBlendFactorStencilRef(s);

    // geometry, counted while the title runs a visibility test
    uint32_t query = BeginCountedDraw(s);
    DrawGeometry(a);
    EndCountedDraw(query);
    // breakdown-recomp patch: XBE_CAPTURE_STEPS set, a capture also saves the target after each blended draw, named
    // by the index after the draw's own in frame.txt
    static const bool steps = std::getenv("XBE_CAPTURE_STEPS") != nullptr;
    if (cap_ && steps && k.blend && bound_rt_) Capture(*bound_rt_, "blend", bound_rt_->range);
}

// mechassault-recomp patch: HudShift for the game layer's own shapes (gpu/shapes.h), by the piece of the original HUD
// they stand for: to the screen's edge with HUD at the edges, and in a side by side splitscreen game with its player's
// half. The pieces are recorded as the original's are, so what goes by them (a splitscreen player's lock-on bracket)
// still finds them
float D3D12Backend::ShapeShift(const ShapeBox& box, float w, float factor) {
    if (factor == 1.0f || !hud_play_) return 0;
    const bool edges = app::Get().hud_edges;
    const float out = 0.5f * w * (1.0f / factor - 1.0f);
    float shift = 0;
    if (box.split) {
        const bool right = box.x0 + box.x1 > w;
        const float hw = 0.5f * w, mid = (0.5f * (box.x0 + box.x1) - (right ? hw : 0.0f)) / hw;
        const float outward = right ? 1.0f : -1.0f;
        shift = outward * 0.5f * out;
        if (edges && (mid < 0.4f || mid > 0.6f)) shift += (mid < 0.4f ? -0.5f : 0.5f) * out + outward * 0.024f * w;
        hud_split_now_ = true;
    } else if (edges) {
        shift = box.x1 <= 0.36f * w ? -out : box.x0 >= 0.64f * w ? out : 0.0f;
    }
    if (shift != 0 || box.split) {
        hud_moved_++;
        hud_rects_now_.push_back({box.x0, box.y0, box.x1, box.y1, shift, box.split ? 1.0f : 0.0f});
    }
    return shift;
}

constexpr char kShapesHlsl[] = R"(
struct V { float4 pos : SV_Position; float4 col : COLOR0; };
V vs(float2 p : ATTR0, float4 c : ATTR1) { V o; o.pos = float4(p, 0, 1); o.col = c; return o; }
float4 psmain(V v) : SV_Target { return v.col; }
)";
constexpr uint64_t kShapesKey = ~1ull;  // Shapes' pipelines in blit_psos_, less the target's format

ID3D12PipelineState* D3D12Backend::EnsureShapesPipeline(DXGI_FORMAT rtv) {
    auto& pso = blit_psos_[kShapesKey - (uint64_t(rtv) << 40)];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(kShapesHlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(kShapesHlsl, "psmain", "ps_5_0", h);
    if (!vs || !ps) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = FullScreenPipelineDesc(vs, ps, rtv);
    D3D12_INPUT_ELEMENT_DESC el[2] = {
        {"ATTR", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"ATTR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    d.InputLayout = {el, 2};
    auto& b = d.BlendState.RenderTarget[0];
    b.BlendEnable = TRUE;
    b.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    b.SrcBlendAlpha = D3D12_BLEND_ZERO;
    b.DestBlendAlpha = D3D12_BLEND_ONE;
    b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

void D3D12Backend::Shapes(const State& s, const ShapeVertex* v, uint32_t count, const ShapeBox& box) {
    if (CurrentFrame().used > kUploadSize - kUploadReserve) Submit(true);
    if (!BindTargets(s) || !bound_rt_) return;
    Target& t = *bound_rt_;
    GuestExtent size;
    SurfaceSize(s.rt, size.w, size.h);
    if (!size.w || !size.h) return;
    ID3D12PipelineState* pso = EnsureShapesPipeline(t.fmt);
    if (!pso) return;
    // the title's flat draws at its 640 x 480: squeezed about the middle on a wide screen, as shaders.cpp does
    const float w = float(size.w), h = float(size.h), k = wide::Factor(size.w, size.h, false);
    const float shift = ShapeShift(box, w, k);
    Alloc vb = Upload(uint64_t(count) * sizeof(ShapeVertex), 16);
    ShapeVertex* to = reinterpret_cast<ShapeVertex*>(vb.cpu);
    for (uint32_t i = 0; i < count; i++) {
        const float x = 0.5f * w + (v[i].x + shift - 0.5f * w) * k;
        to[i] = {x * 2.0f / w - 1.0f, 1.0f - v[i].y * 2.0f / h, v[i].rgba};
    }
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), t.view, rtv_inc_);
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    SetFullViewport(t.w, t.h);
    cl_->SetPipelineState(pso);
    D3D12_VERTEX_BUFFER_VIEW view{vb.gpu, count * uint32_t(sizeof(ShapeVertex)), sizeof(ShapeVertex)};
    cl_->IASetVertexBuffers(0, 1, &view);
    cl_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl_->DrawInstanced(count, 1, 0, 0);
    binds_ = {};
    bound_rt_ = bound_ds_ = nullptr;  // the next draw binds its own, with its depth buffer
}

// a guest rect scaled to the target and clamped to it
D3D12_RECT ScaledRect(const Target& t, int x0, int y0, int x1, int y1) {
    float sc = float(t.w) / t.gw;
    return {std::clamp<LONG>(LONG(x0 * sc), 0, t.w), std::clamp<LONG>(LONG(y0 * sc), 0, t.h),
            std::clamp<LONG>(LONG(x1 * sc), 0, t.w), std::clamp<LONG>(LONG(y1 * sc), 0, t.h)};
}

// rs: the rects buffer, reused across targets
void D3D12Backend::ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<D3D12_RECT>& rs) {
    rs.clear();
    if (c.count && c.rects) {
        for (uint32_t i = 0; i < c.count; i++) {
            int32_t r[4];
            std::memcpy(r, c.rects + size_t(i) * sizeof(r), sizeof(r));
            rs.push_back(ScaledRect(t, r[0], r[1], r[2], r[3]));
        }
    } else {
        const auto& v = s.viewport;
        rs.push_back(ScaledRect(t, int(v.x), int(v.y), int(v.x + v.w), int(v.y + v.h)));
    }
    if (t.depth) {
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        D3D12_CLEAR_FLAGS cf = D3D12_CLEAR_FLAGS(((c.flags & kClearZ) ? D3D12_CLEAR_FLAG_DEPTH : 0) |
                                                 ((c.flags & kClearStencil) ? D3D12_CLEAR_FLAG_STENCIL : 0));
        float reversed = 1 - std::clamp(c.z, 0.0f, 1.0f);
        cl_->ClearDepthStencilView(Cpu(dsv_heap_.Get(), t.view, dsv_inc_), cf, reversed, UINT8(c.stencil),
                                   UINT(rs.size()), rs.data());
        GpuMark("clear depth", 0, 0, &t);  // mechassault-recomp patch (overnight audit)
    } else {
        // pixels the CPU wrote before this clear go in first, a later upload would paint over the clear
        if (LatchCpuWrite(t)) UploadTarget(t, s.rt);
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        float col[4];
        Color(c.color, col);
        for (int i = 0; t.range != 1 && i < 3; i++) col[i] /= t.range;
        // D3DCLEAR_TARGET_R/G/B/A are bits 4 to 7, D3D12's write mask has the same order
        uint8_t mask = uint8_t((c.flags & kClearTarget) >> 4);
        if (mask == D3D12_COLOR_WRITE_ENABLE_ALL) {
            cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), col, UINT(rs.size()), rs.data());
            GpuMark("clear colour", 0, 0, &t);  // mechassault-recomp patch (overnight audit)
        } else {
            ClearChannels(t, col, mask, rs);
        }
    }
    t.drawn = true;
}

// ClearChannels' pipeline for the target format and channel mask, kept in blit_psos_; null when it can't be made
ID3D12PipelineState* D3D12Backend::EnsureClearPipeline(DXGI_FORMAT rtv, uint8_t mask) {
    uint64_t seed = uint64_t(rtv) << 8 | mask;
    auto& pso = blit_psos_[Hash(kClearHlsl, std::strlen(kClearHlsl), seed)];
    if (pso) return pso.Get();
    uint64_t h;
    ID3DBlob* vs = Compile(kClearHlsl, "vs", "vs_5_0", h);
    ID3DBlob* ps = Compile(kClearHlsl, "psmain", "ps_5_0", h);
    if (!vs || !ps) return nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = FullScreenPipelineDesc(vs, ps, rtv);
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = mask;
    if (FAILED(dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)))) return nullptr;
    return pso.Get();
}

// a clear of some colour channels: drawn over each rect writing only those
void D3D12Backend::ClearChannels(Target& t, const float col[4], uint8_t mask, const std::vector<D3D12_RECT>& rs) {
    ID3D12PipelineState* pso = EnsureClearPipeline(t.fmt, mask);
    if (!pso) {
        LOG_FIRST(4, "d3d12: channel clear pipeline failed, mask %X", mask);
        return;
    }
    SetBlitTarget(Cpu(rtv_heap_.Get(), t.view, rtv_inc_), t.w, t.h);
    Alloc cb = Upload(256, 256);
    std::memcpy(cb.cpu, col, 4 * sizeof(float));
    uint32_t slot = AllocSrvSlots(1);
    for (const D3D12_RECT& r : rs) {
        cl_->RSSetScissorRects(1, &r);
        binds_ = {};
        DrawFullScreen(pso, cb.gpu, slot);
    }
}

void D3D12Backend::Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
                         uint32_t stencil) {
    PerfScope perf_clear{g_perf.clear};
    if (cap_) {
        CapStep(s.rt);
        fprintf(cap_, "%04u clear rt %08X ds %08X flags %X color %08X z %.3f\n", cap_i_++, s.rt.data, s.zs.data, flags,
                color, z);
    }
    Target* rt = (flags & kClearTarget) ? EnsureTarget(s.rt, false) : nullptr;
    Target* ds = (flags & (kClearZ | kClearStencil)) ? EnsureTarget(s.zs, true) : nullptr;
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(rt ? s.rt : s.zs, gw, gh);
    std::vector<D3D12_RECT> rs;
    ClearArgs c{.count = count, .rects = rects, .flags = flags, .color = color, .z = z, .stencil = stencil};
    for (Target* t : {rt, ds}) {
        if (t) ClearTarget(*t, s, c, rs);
    }
}

// CopyRects' guest lists: src_rects RECTs, dst_points POINTs, all int32
constexpr uint32_t kGuestRectBytes = 16;
constexpr uint32_t kRectLeft = 0;
constexpr uint32_t kRectTop = 4;
constexpr uint32_t kRectRight = 8;
constexpr uint32_t kRectBottom = 12;
constexpr uint32_t kGuestPointBytes = 8;
constexpr uint32_t kPointX = 0;
constexpr uint32_t kPointY = 4;

struct GuestRect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

struct GuestPoint {
    int32_t x;
    int32_t y;
};

GuestRect ReadGuestRect(uint32_t rects, uint32_t i) {
    uint32_t r = rects + i * kGuestRectBytes;
    GuestRect g;
    g.left = int32_t(kernel::R32(r + kRectLeft));
    g.top = int32_t(kernel::R32(r + kRectTop));
    g.right = int32_t(kernel::R32(r + kRectRight));
    g.bottom = int32_t(kernel::R32(r + kRectBottom));
    return g;
}

GuestPoint ReadGuestPoint(uint32_t points, uint32_t i) {
    uint32_t p = points + i * kGuestPointBytes;
    GuestPoint g;
    g.x = int32_t(kernel::R32(p + kPointX));
    g.y = int32_t(kernel::R32(p + kPointY));
    return g;
}

// a drawn copy's rect in guest pixels: the source corners and where it lands
struct DrawnRect {
    float x0 = 0;
    float y0 = 0;
    float x1 = 0;
    float y1 = 0;
    float dx = 0;
    float dy = 0;
};

// without dst_points the rect lands where it is
DrawnRect ReadDrawnRect(uint32_t src_rects, uint32_t dst_points, uint32_t i) {
    GuestRect g = ReadGuestRect(src_rects, i);
    DrawnRect r;
    r.x0 = float(g.left);
    r.y0 = float(g.top);
    r.x1 = float(g.right);
    r.y1 = float(g.bottom);
    r.dx = r.x0;
    r.dy = r.y0;
    if (dst_points) {
        GuestPoint p = ReadGuestPoint(dst_points, i);
        r.dx = float(p.x);
        r.dy = float(p.y);
    }
    return r;
}

// a guest coordinate read as unsigned, times the host scale
UINT ScaleUnsigned(int32_t v, float sc) { return UINT(uint32_t(v) * sc); }

// a drawn copy's taps round down a ratio a hair over a whole number
constexpr float kTapsSlack = 1e-3f;

// one Blit per rect: for formats that differ
void D3D12Backend::CopyByDraw(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state,
                              Target& dst_t, const CopyList& l) {
    Transition(src_res, src_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(dst_t.res.Get(), dst_t.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), dst_t.view, rtv_inc_);
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    float src_scale = float(src_t.w) / src_t.gw;
    float dst_scale = float(dst_t.w) / dst_t.gw;
    bool listed = l.count && l.src_rects;
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        float whole_w = float(std::min(src_t.gw, dst_t.gw));
        float whole_h = float(std::min(src_t.gh, dst_t.gh));
        DrawnRect r{.x0 = 0, .y0 = 0, .x1 = whole_w, .y1 = whole_h};
        if (listed) r = ReadDrawnRect(l.src_rects, l.dst_points, i);
        if (r.x1 <= r.x0 || r.y1 <= r.y0) continue;
        D3D12_VIEWPORT vp{r.dx * dst_scale, r.dy * dst_scale, (r.x1 - r.x0) * dst_scale, (r.y1 - r.y0) * dst_scale,
                          0, 1};
        LONG right = std::min(LONG(vp.TopLeftX + vp.Width), LONG(dst_t.w));
        LONG bottom = std::min(LONG(vp.TopLeftY + vp.Height), LONG(dst_t.h));
        D3D12_RECT scissor{LONG(vp.TopLeftX), LONG(vp.TopLeftY), right, bottom};
        if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) continue;
        cl_->RSSetViewports(1, &vp);
        cl_->RSSetScissorRects(1, &scissor);
        binds_ = {};
        float uv[4] = {r.x0 / src_t.gw, r.y0 / src_t.gh, (r.x1 - r.x0) / src_t.gw, (r.y1 - r.y0) / src_t.gh};
        uint32_t taps = uint32_t(std::ceil(std::max(src_scale / dst_scale, 1.0f) - kTapsSlack));
        float mul = 1 / dst_t.range;
        BlitOptions o{.alpha = true, .taps = taps, .mul = mul, .rtv = dst_t.fmt};
        Blit(src_res, src_t.fmt, uv, o);
    }
    dst_t.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

// one CopyTextureRegion per rect, clamped to both targets
void D3D12Backend::CopyByRegion(const Target& src_t, ID3D12Resource* src_res, D3D12_RESOURCE_STATES& src_state,
                                Target& dst_t, const CopyList& l) {
    Transition(src_res, src_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(dst_t.res.Get(), dst_t.state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dl{dst_t.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION sl{src_res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    float dst_scale = float(dst_t.w) / dst_t.gw;
    bool listed = l.count && l.src_rects;
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        D3D12_BOX b{0, 0, 0, std::min(src_t.w, dst_t.w), std::min(src_t.h, dst_t.h), 1};
        uint32_t dx = 0;
        uint32_t dy = 0;
        if (listed) {
            GuestRect r = ReadGuestRect(l.src_rects, i);
            b.left = ScaleUnsigned(r.left, dst_scale);
            b.top = ScaleUnsigned(r.top, dst_scale);
            b.right = std::min(ScaleUnsigned(r.right, dst_scale), src_t.w);
            b.bottom = std::min(ScaleUnsigned(r.bottom, dst_scale), src_t.h);
            dx = b.left;
            dy = b.top;
            if (l.dst_points) {
                GuestPoint p = ReadGuestPoint(l.dst_points, i);
                dx = ScaleUnsigned(p.x, dst_scale);
                dy = ScaleUnsigned(p.y, dst_scale);
            }
        }
        if (b.right <= b.left || b.bottom <= b.top || dx >= dst_t.w || dy >= dst_t.h) continue;
        b.right = std::min<UINT>(b.right, b.left + dst_t.w - dx);
        b.bottom = std::min<UINT>(b.bottom, b.top + dst_t.h - dy);
        cl_->CopyTextureRegion(&dl, dx, dy, 0, &sl, &b);
        GpuMark("copy region");  // mechassault-recomp patch (overnight audit)
    }
    dst_t.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

void D3D12Backend::Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects,
                        uint32_t dst_points) {
    PerfScope perf_copy{g_perf.copy};
    Target* src_t = FindTarget(src, false);
    if (cap_) {
        const char* from = "memory";
        if (src_t) from = src_t->drawn ? "target" : "idle target";
        fprintf(cap_, "%04u copy %08X %s to %08X\n", cap_i_++, src.data, from, dst.data);
    }
    // pixels the CPU made: the copy happens in memory, textures and targets pick it up from there
    if (!src_t || !src_t->drawn) {
        if (!CopySurfaceMemory(src, dst, count, src_rects, dst_points)) {
            LOG_FIRST(8, "d3d12: CopyRects %08X to %08X skipped", src.data, dst.data);
        } else if (Target* dst_t = FindTarget(dst, false)) {
            UploadTarget(*dst_t, dst);
        }
        return;
    }
    Resolve(*src_t);
    Target* dst_t = EnsureTarget(dst, false);
    if (!dst_t || src_t == dst_t) return;
    CopyList l{.count = count, .src_rects = src_rects, .dst_points = dst_points};
    if (src_t->fmt != dst_t->fmt) {
        // formats differ: drawn across
        CopyByDraw(*src_t, src_t->res.Get(), src_t->state, *dst_t, l);
        return;
    }
    CopyByRegion(*src_t, src_t->res.Get(), src_t->state, *dst_t, l);
    if (cap_) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_copy_%08X", cap_i_, dst_t->data);
        CapSave(*dst_t, name);
    }
}

void D3D12Backend::ResizeSwap() {
#ifdef _WIN32
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT rc;
    GetClientRect(hwnd, &rc);
    uint32_t w = std::max<LONG>(rc.right - rc.left, 1);
    uint32_t h = std::max<LONG>(rc.bottom - rc.top, 1);
#else
    uint32_t w = 1, h = 1;
    WindowPixels(w, h);
#endif
    if (w == bb_w_ && h == bb_h_) return;
    Flush();
    for (auto& f : frames_) {
        if (f.fence) WaitFence(f.fence);
    }
    for (auto& b : bb_) b.Reset();
    swap_->ResizeBuffers(kFrames, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    CreateBackBufferViews();
    bb_w_ = w;
    bb_h_ = h;
}

void D3D12Backend::FinishCapture(const Surface& front) {
    CapStep(Surface{});
    if (Target* f = FindTarget(front, false)) CapSave(*f, "final");
    for (auto& t : cap_tex_) {
        char name[32];
        snprintf(name, sizeof(name), "tex_%08X", t.data);
        D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        CapSave({.res = t.res.Get(), .state = &st, .fmt = t.fmt, .w = t.w, .h = t.h}, name);
    }
    fclose(cap_);
    cap_ = nullptr;
    cap_tex_.clear();
    LOGI("d3d12: frame captured to %s", cap_dir_.string().c_str());
}

// each frame: FxCounts into the log every 30 seconds of frames drawn
void FxFrameEnd() {
    using clock = std::chrono::steady_clock;
    static clock::time_point start = clock::now();
    g_fx.frames++;
    g_fx.added_max = std::max(g_fx.added_max, g_fx.added_frame);
    g_fx.added_frame = 0;
    if (clock::now() - start < std::chrono::seconds(30)) return;
    start = clock::now();
    const FxCounts& f = g_fx;
    double n = double(std::max<uint64_t>(f.frames, 1));
    std::string why;
    for (int i = 0; i < 6; i++)
        if (f.dropped_by[i]) why += std::string(why.empty() ? " (" : ", ") + kDropNames[i] + " " + std::to_string(f.dropped_by[i]);
    if (!why.empty()) why += ")";
    const mem::Stats left = mem::Query();
    LOGR("fx: %llu frames, a frame drew %.0f, %.1f added (fire, flashes; most %u), %.1f blended; %llu not drawn%s; game memory left %u KB (as a console %u KB)",
         (unsigned long long)f.frames, f.draws / n, f.added / n, f.added_max, f.blended / n,
         (unsigned long long)f.dropped, why.c_str(), left.available_pages * 4, left.console_left_pages * 4);
    g_fx = FxCounts{};
}

void D3D12Backend::StartCapture() {
    SYSTEMTIME tm;
    GetLocalTime(&tm);
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%02u%02u%02u", tm.wHour, tm.wMinute, tm.wSecond);
    std::error_code ec;
    std::filesystem::path to;
    {
        std::lock_guard l(g_capture_to_lock);
        to.swap(g_capture_to);
    }
    cap_dir_ = !to.empty() ? to : std::filesystem::weakly_canonical(app::ExeDir() / diag::CaptureDir() / stamp, ec);
    std::filesystem::create_directories(cap_dir_, ec);
    cap_ = _wfopen((cap_dir_ / "frame.txt").c_str(), L"w");
    cap_i_ = cap_rt_ = 0;
    cap_seen_.clear();
    cap_sh_.clear();
}

// ramp_ holds the red, green and blue ramps, 256 entries each
constexpr int kRampRed = 0;
constexpr int kRampGreen = 256;
constexpr int kRampBlue = 512;

void D3D12Backend::UploadGammaRamp() {
    constexpr uint32_t kRampBytes = 256 * 4;  // one BGRA texel per ramp entry
    ramp_dirty_ = false;
    Alloc a = Upload(kRampBytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    bool identity = true;
    // mechassault-recomp patch: the brightness setting bends the title's ramp (or the identity) by a gamma curve
    uint32_t bright = brightness_applied_;
    auto out = [&](int channel, int i) -> uint8_t {
        int v = ramp_set_ ? ramp_[channel + i] : i;
        if (bright == 100) return uint8_t(v);
        return uint8_t(std::lround(255.0 * std::pow(v / 255.0, 100.0 / bright)));
    };
    for (int i = 0; i < 256; i++) {
        uint8_t* p = a.cpu + i * 4;
        p[0] = out(kRampBlue, i);
        p[1] = out(kRampGreen, i);
        p[2] = out(kRampRed, i);
        p[3] = 255;
        identity &= p[2] == i && p[1] == i && p[0] == i;
    }
    gamma_ = !identity;
    Transition(lut_.Get(), lut_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dl{lut_.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION sl{a.res, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    sl.PlacedFootprint.Offset = a.off;
    sl.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, 256, 1, 1, kRampBytes};
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    GpuMark("gamma ramp");  // mechassault-recomp patch (overnight audit)
}

// res: the frame, h tall, in the pixel shader resource state
// breakdown-recomp patch: the aspect ratio setting: 4:3, 16:9, or the window's own shape
void D3D12Backend::PictureSize(float& vw, float& vh) {
    float w = float(bb_w_);
    float h = float(bb_h_);
    float aspect = app::PictureAspect();
    if (aspect <= 0) aspect = w / std::max(h, 1.0f);
    vw = std::min(w, h * aspect);
    vh = vw / aspect;
}

void D3D12Backend::BlitFrame(ID3D12Resource* res, DXGI_FORMAT fmt, uint32_t h_src) {
    float w = float(bb_w_);
    float h = float(bb_h_);
    float vw, vh;
    PictureSize(vw, vh);
    float uv[4] = {0, 0, 1, 1};
    D3D12_VIEWPORT vp{(w - vw) / 2, (h - vh) / 2, vw, vh, 0, 1};
    D3D12_RECT scissor{0, 0, LONG(bb_w_), LONG(bb_h_)};
    cl_->RSSetViewports(1, &vp);
    cl_->RSSetScissorRects(1, &scissor);
    binds_ = {};
    // breakdown-recomp patch: a frame rendered taller than the window is averaged down (n x n samples a pixel), so a
    // render scale above the display's resolution is supersampling, not skipped pixels
    uint32_t taps = std::clamp<uint32_t>(uint32_t(std::ceil(float(h_src) / std::max(vh, 1.0f) - 0.05f)), 1, 4);
    Blit(res, fmt, uv, {.gamma = gamma_, .taps = taps});
}

// breakdown-recomp patch: FXAA at the frame's own size into aa_
bool D3D12Backend::EnsureAaTarget(uint32_t w, uint32_t h) {
    if (aa_ && aa_w_ == w && aa_h_ == h) return true;
    if (aa_) CurrentFrame().garbage.push_back(aa_);
    aa_.Reset();
    if (aa_rtv_ == UINT32_MAX) {
        if (free_rtv_.empty()) return false;
        aa_rtv_ = free_rtv_.back();
        free_rtv_.pop_back();
    }
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(kBgra, w, h);
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    aa_state_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, aa_state_, nullptr, IID_PPV_ARGS(&aa_)))) {
        LOG_FIRST(1, "d3d12: no %ux%u target for anti-aliasing", w, h);
        return false;
    }
    dev_->CreateRenderTargetView(aa_.Get(), nullptr, Cpu(rtv_heap_.Get(), aa_rtv_, rtv_inc_));
    aa_w_ = w;
    aa_h_ = h;
    return true;
}

// mechassault-recomp patch: SMAA 1x, Jimenez et al.'s Enhanced Subpixel Morphological Antialiasing
// (sdk/third_party/smaa, MIT, unchanged and embedded): luma edge detection, blending weights from the edges' shapes
// (the precomputed area and search tables), then neighbourhood blending; the HIGH preset. Its vertex-shader parts are
// called from the pixel shaders, the full-screen triangle giving the texture coordinates.
const std::string& SmaaHlsl(int pass) {
    static const std::string head = std::string(R"(
cbuffer B : register(b1) { float4 p0; float4 p1; };
#define SMAA_RT_METRICS p0
#define SMAA_CUSTOM_SL 1
#define SMAA_PRESET_HIGH 1
SamplerState LinearSampler : register(s0);
SamplerState PointSampler : register(s1);
#define SMAATexture2D(tex) Texture2D tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(LinearSampler, coord, 0)
#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(PointSampler, coord, 0)
#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(LinearSampler, coord, 0, offset)
#define SMAASample(tex, coord) tex.Sample(LinearSampler, coord)
#define SMAASamplePoint(tex, coord) tex.Sample(PointSampler, coord)
#define SMAASampleOffset(tex, coord, offset) tex.Sample(LinearSampler, coord, offset)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
#define SMAATexture2DMS2(tex) Texture2DMS<float4, 2> tex
#define SMAALoad(tex, pos, sample) tex.Load(pos, sample)
#define SMAAGather(tex, coord) tex.Gather(LinearSampler, coord, 0)
)") + kSmaaSource + R"(
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = t;
    return o;
}
)";
    static const std::string passes[3] = {
        head + R"(
Texture2D colorTex : register(t0);
float4 psmain(O i) : SV_Target {
    float4 offset[3];
    SMAAEdgeDetectionVS(i.uv, offset);
    return float4(SMAALumaEdgeDetectionPS(i.uv, offset, colorTex), 0, 0);
}
)",
        head + R"(
Texture2D edgesTex : register(t0);
Texture2D areaTex : register(t1);
Texture2D searchTex : register(t2);
float4 psmain(O i) : SV_Target {
    float2 pixcoord;
    float4 offset[3];
    SMAABlendingWeightCalculationVS(i.uv, pixcoord, offset);
    return SMAABlendingWeightCalculationPS(i.uv, pixcoord, offset, edgesTex, areaTex, searchTex, float4(0, 0, 0, 0));
}
)",
        head + R"(
Texture2D colorTex : register(t0);
Texture2D blendTex : register(t1);
float4 psmain(O i) : SV_Target {
    float4 offset;
    SMAANeighborhoodBlendingVS(i.uv, offset);
    return SMAANeighborhoodBlendingPS(i.uv, offset, colorTex, blendTex);
}
)"};
    return passes[pass];
}

bool D3D12Backend::EnsureSmaaResources(uint32_t w, uint32_t h) {
    if (!smaa_area_.res) {
        texturedumper::Image area, search;
        area.format = DXGI_FORMAT_R8G8_UNORM;
        area.width = AREATEX_WIDTH;
        area.height = AREATEX_HEIGHT;
        area.levels.push_back({std::vector<uint8_t>(areaTexBytes, areaTexBytes + AREATEX_SIZE), AREATEX_PITCH});
        search.format = DXGI_FORMAT_R8_UNORM;
        search.width = SEARCHTEX_WIDTH;
        search.height = SEARCHTEX_HEIGHT;
        search.levels.push_back(
            {std::vector<uint8_t>(searchTexBytes, searchTexBytes + SEARCHTEX_SIZE), SEARCHTEX_PITCH});
        CreatePackTexture(smaa_area_, area);
        CreatePackTexture(smaa_search_, search);
        if (!smaa_area_.res || !smaa_search_.res) return false;
    }
    if (smaa_[0] && smaa_w_ == w && smaa_h_ == h) return true;
    const DXGI_FORMAT fmt[2] = {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};  // edges, blend weights
    for (int i = 0; i < 2; i++) {
        if (smaa_[i]) CurrentFrame().garbage.push_back(smaa_[i]);
        smaa_[i].Reset();
        if (smaa_rtv_[i] == UINT32_MAX) {
            if (free_rtv_.empty()) return false;
            smaa_rtv_[i] = free_rtv_.back();
            free_rtv_.pop_back();
        }
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC td = Texture2DDesc(fmt[i], w, h);
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        smaa_state_[i] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, smaa_state_[i], nullptr,
                                                 IID_PPV_ARGS(&smaa_[i])))) {
            LOG_FIRST(1, "d3d12: no %ux%u targets for SMAA", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(smaa_[i].Get(), nullptr, Cpu(rtv_heap_.Get(), smaa_rtv_[i], rtv_inc_));
    }
    smaa_w_ = w;
    smaa_h_ = h;
    return true;
}

ID3D12Resource* D3D12Backend::Smaa(Target& t) {
    D3D12_RESOURCE_DESC d = t.res->GetDesc();
    uint32_t w = uint32_t(d.Width), h = d.Height;
    if (!w || !h || !EnsureAaTarget(w, h) || !EnsureSmaaResources(w, h)) return nullptr;
    const DXGI_FORMAT out[3] = {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, kBgra};
    for (int i = 0; i < 3; i++)
        if (!EnsurePassPipeline(SmaaHlsl(i).c_str(), "psmain", out[i], -1)) {
            LOG_FIRST(1, "d3d12: SMAA shaders did not compile, FXAA instead");
            return nullptr;
        }
    LOG_FIRST(1, "d3d12: SMAA at %ux%u", w, h);
    float p[8] = {1.0f / float(w), 1.0f / float(h), float(w), float(h), 0, 0, 0, 0};
    float clear[4] = {0, 0, 0, 0};
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // edges: only edge pixels are written (the rest discard), so the target starts cleared
    Transition(smaa_[0].Get(), smaa_state_[0], D3D12_RESOURCE_STATE_RENDER_TARGET);
    cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), smaa_rtv_[0], rtv_inc_), clear, 0, nullptr);
    ID3D12Resource* src[3] = {t.res.Get(), nullptr, nullptr};
    DXGI_FORMAT fmt[3] = {t.fmt, kBgra, kBgra};
    Pass(SmaaHlsl(0).c_str(), "psmain", out[0], Cpu(rtv_heap_.Get(), smaa_rtv_[0], rtv_inc_), w, h, src, fmt, p, -1);
    Transition(smaa_[0].Get(), smaa_state_[0], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // blending weights from the edges and the two tables
    Transition(smaa_[1].Get(), smaa_state_[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
    cl_->ClearRenderTargetView(Cpu(rtv_heap_.Get(), smaa_rtv_[1], rtv_inc_), clear, 0, nullptr);
    ID3D12Resource* src2[3] = {smaa_[0].Get(), smaa_area_.res.Get(), smaa_search_.res.Get()};
    DXGI_FORMAT fmt2[3] = {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8_UNORM};
    Pass(SmaaHlsl(1).c_str(), "psmain", out[1], Cpu(rtv_heap_.Get(), smaa_rtv_[1], rtv_inc_), w, h, src2, fmt2, p, -1);
    Transition(smaa_[1].Get(), smaa_state_[1], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // neighbourhood blending into the anti-aliased frame
    Transition(aa_.Get(), aa_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* src3[3] = {t.res.Get(), smaa_[1].Get(), nullptr};
    DXGI_FORMAT fmt3[3] = {t.fmt, DXGI_FORMAT_R8G8B8A8_UNORM, kBgra};
    Pass(SmaaHlsl(2).c_str(), "psmain", out[2], Cpu(rtv_heap_.Get(), aa_rtv_, rtv_inc_), w, h, src3, fmt3, p, -1);
    Transition(aa_.Get(), aa_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return aa_.Get();
}

ID3D12Resource* D3D12Backend::AntiAlias(Target& t) {
    // mechassault-recomp patch: 2 is SMAA; FXAA stands in should it not start
    if (app::Get().anti_aliasing == 2 && t.res)
        if (ID3D12Resource* r = Smaa(t)) return r;
    if (app::Get().anti_aliasing == 0 || !t.res) return nullptr;
    D3D12_RESOURCE_DESC d = t.res->GetDesc();
    uint32_t w = uint32_t(d.Width), h = d.Height;
    if (!w || !h || !EnsureAaTarget(w, h)) return nullptr;
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(aa_.Get(), aa_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Resource* src[3] = {t.res.Get(), nullptr, nullptr};
    DXGI_FORMAT fmt[3] = {t.fmt, kBgra, kBgra};
    float p[8] = {1.0f / float(w), 1.0f / float(h), 0, 0, 0, 0, 0, 0};
    Pass(kFxaaHlsl, "psmain", kBgra, Cpu(rtv_heap_.Get(), aa_rtv_, rtv_inc_), w, h, src, fmt, p, -1);
    Transition(aa_.Get(), aa_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return aa_.Get();
}

bool D3D12Backend::EnsureFsrTargets(uint32_t w, uint32_t h) {
    if (fsr_[0] && fsr_[1] && fsr_w_ == w && fsr_h_ == h) return true;
    for (int i = 0; i < 2; i++) {
        if (fsr_[i]) CurrentFrame().garbage.push_back(fsr_[i]);
        fsr_[i].Reset();
        if (fsr_rtv_[i] == UINT32_MAX) {
            if (free_rtv_.empty()) return false;
            fsr_rtv_[i] = free_rtv_.back();
            free_rtv_.pop_back();
        }
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC td = Texture2DDesc(kBgra, w, h);
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        fsr_state_[i] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, fsr_state_[i], nullptr,
                                                 IID_PPV_ARGS(&fsr_[i])))) {
            LOG_FIRST(1, "d3d12: no %ux%u targets for FSR", w, h);
            return false;
        }
        dev_->CreateRenderTargetView(fsr_[i].Get(), nullptr, Cpu(rtv_heap_.Get(), fsr_rtv_[i], rtv_inc_));
    }
    fsr_w_ = w;
    fsr_h_ = h;
    return true;
}

ID3D12Resource* D3D12Backend::Upscale(ID3D12Resource* frame, DXGI_FORMAT fmt) {
    const app::Settings& s = app::Get();
    if (s.upscaler != 1 || !frame) return nullptr;
    D3D12_RESOURCE_DESC d = frame->GetDesc();
    float vw, vh;
    PictureSize(vw, vh);
    uint32_t w = uint32_t(vw + 0.5f), h = uint32_t(vh + 0.5f);
    // only when the picture is shown larger than it was rendered; a larger render is averaged down instead
    if (!w || !h || h <= d.Height + d.Height / 50 || !EnsureFsrTargets(w, h)) return nullptr;
    if (!EnsurePassPipeline(kEasuHlsl, "psmain", kBgra, -1) || !EnsurePassPipeline(kRcasHlsl, "psmain", kBgra, -1)) {
        LOG_FIRST(1, "d3d12: FSR shaders did not compile, upscaling bilinear");
        return nullptr;
    }
    LOG_FIRST(1, "d3d12: FSR 1 upscaling %ux%u to %ux%u", uint32_t(d.Width), d.Height, w, h);
    ID3D12Resource* src[3] = {frame, nullptr, nullptr};
    DXGI_FORMAT f[3] = {fmt, kBgra, kBgra};
    float p[8] = {float(d.Width), float(d.Height), float(w), float(h), 0, 0, 0, 0};
    Transition(fsr_[0].Get(), fsr_state_[0], D3D12_RESOURCE_STATE_RENDER_TARGET);
    Pass(kEasuHlsl, "psmain", kBgra, Cpu(rtv_heap_.Get(), fsr_rtv_[0], rtv_inc_), w, h, src, f, p, -1);
    Transition(fsr_[0].Get(), fsr_state_[0], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    // sharpness setting: 0 (none) .. 20, in tenths of FSR's stops below the strongest (0 stops)
    float stops = 2.0f - std::min(s.fsr_sharpness, 20u) / 10.0f;
    float r[8] = {s.fsr_sharpness ? std::exp2(-stops) : 0.0f, float(w), float(h), 0, 0, 0, 0, 0};
    src[0] = fsr_[0].Get();
    f[0] = kBgra;
    Transition(fsr_[1].Get(), fsr_state_[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
    Pass(kRcasHlsl, "psmain", kBgra, Cpu(rtv_heap_.Get(), fsr_rtv_[1], rtv_inc_), w, h, src, f, r, -1);
    Transition(fsr_[1].Get(), fsr_state_[1], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return fsr_[1].Get();
}

// mechassault-recomp patch: RCAS alone at the frame's own size (Settings::sharpen), when FSR is not upscaling
ID3D12Resource* D3D12Backend::Sharpen(ID3D12Resource* frame, DXGI_FORMAT fmt) {
    const app::Settings& s = app::Get();
    if (!s.sharpen || !frame) return nullptr;
    D3D12_RESOURCE_DESC d = frame->GetDesc();
    uint32_t w = uint32_t(d.Width), h = d.Height;
    if (!w || !h || !EnsureFsrTargets(w, h) || !EnsurePassPipeline(kRcasHlsl, "psmain", kBgra, -1)) return nullptr;
    float stops = 2.0f - std::min(s.sharpen, 20u) / 10.0f;
    float r[8] = {std::exp2(-stops), float(w), float(h), 0, 0, 0, 0, 0};
    ID3D12Resource* src[3] = {frame, nullptr, nullptr};
    DXGI_FORMAT f[3] = {fmt, kBgra, kBgra};
    Transition(fsr_[1].Get(), fsr_state_[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
    Pass(kRcasHlsl, "psmain", kBgra, Cpu(rtv_heap_.Get(), fsr_rtv_[1], rtv_inc_), w, h, src, f, r, -1);
    Transition(fsr_[1].Get(), fsr_state_[1], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return fsr_[1].Get();
}

void D3D12Backend::RenderUi() {
    std::lock_guard lock(app::UiLock());
    ImGui_ImplDX12_NewFrame();
#ifdef _WIN32
    ImGui_ImplWin32_NewFrame();
#else
    ImGui_ImplSDL3_NewFrame();
#endif
    ImGui::NewFrame();
    app::DrawOverlay();  // breakdown-recomp patch: FPS counter, diagnostics, settings menu
    if (app::kGame.ui) app::kGame.ui(fps_);
    ImGui::Render();
    ID3D12DescriptorHeap* uh[] = {ui_heap_.Get()};
    cl_->SetDescriptorHeaps(1, uh);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cl_.Get());
}

void D3D12Backend::DrawFrame(Target* t, uint32_t bi) {
    ID3D12Resource* frame = nullptr;
    DXGI_FORMAT frame_fmt = kBgra;
    if (t) {
        frame = AntiAlias(*t);  // before the back buffer is bound: it draws to its own target
        if (!frame) {
            Transition(t->res.Get(), t->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            frame = t->res.Get();
            frame_fmt = t->fmt;
        }
        // mechassault-recomp patch: FSR 1 when the picture is shown larger than it was rendered (also before the
        // back buffer is bound)
        if (ID3D12Resource* up = Upscale(frame, frame_fmt)) {
            frame = up;
            frame_fmt = kBgra;
        } else if (ID3D12Resource* sharp = Sharpen(frame, frame_fmt)) {
            frame = sharp;
            frame_fmt = kBgra;
        }
        // mechassault-recomp patch: an F8 bug mark's picture, the game's frame at its render size (app/bug_mark.cpp)
        if (std::filesystem::path shot; !t->depth && app::BugShotDue(shot)) {
            uint32_t w = t->w ? t->w : t->gw, h = t->h ? t->h : t->gh;
            ComPtr<ID3D12Resource> down = Shrink(t->res.Get(), t->state, t->fmt, w, h, {.mul = t->range});
            std::vector<uint8_t> px;
            if (down && ReadBack(down.Get(), w, h, px)) app::SaveBugPicture(std::move(shot), std::move(px), w, h);
            Transition(t->res.Get(), t->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
    D3D12_RESOURCE_STATES bs = D3D12_RESOURCE_STATE_PRESENT;
    Transition(bb_[bi].Get(), bs, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), kRtvCount + bi, rtv_inc_);
    float black[4] = {0, 0, 0, 1};
    cl_->ClearRenderTargetView(rh, black, 0, nullptr);
    GpuMark("frame clear");  // mechassault-recomp patch (overnight audit)
    cl_->OMSetRenderTargets(1, &rh, FALSE, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    if (frame) BlitFrame(frame, frame_fmt, frame->GetDesc().Height);
    RenderUi();
    Transition(bb_[bi].Get(), bs, D3D12_RESOURCE_STATE_PRESENT);
}

void D3D12Backend::ReleaseOldTextures() {
    constexpr uint64_t kSweepEvery = 60;    // presents between sweeps
    constexpr size_t kTexturesKept = 2048;  // no sweep below this many
    constexpr uint64_t kIdleFrames = 600;
    // textures unused for ten seconds go, levels stream theirs in and out
    if (presents_ % kSweepEvery != 0 || textures_.size() <= kTexturesKept) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->second.frame + kIdleFrames < presents_) {
            CurrentFrame().garbage.push_back(it->second.res);
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }
}

void D3D12Backend::ResetFrame() {
    Frame& f = CurrentFrame();
    if (f.fence && fence_->GetCompletedValue() < f.fence) {
        auto perf_wait = PerfClock::now();
        WaitFence(f.fence);
        g_perf.wait += PerfMs(perf_wait);
    }
    ReadTimeStamps(f);  // mechassault-recomp patch (overnight audit)
    f.alloc->Reset();
    f.garbage.clear();
    f.used = 0;
    f.srv = 0;
    cl_->Reset(f.alloc.Get(), nullptr);
    Begin();
    GpuMarkFrame();  // mechassault-recomp patch (overnight audit)
}

void D3D12Backend::CountFps() {
    fps_n_++;
    auto now = std::chrono::steady_clock::now();
    double el = std::chrono::duration<double>(now - fps_t_).count();
    if (el >= 0.5) {
        fps_ = fps_n_ / el;
        fps_n_ = 0;
        fps_t_ = now;
    }
}

// breakdown-recomp patch: Report level, so XBE_PERF works in release builds (Info is dropped there)
void LogPerf() {
    static PerfClock::time_point perf_start = PerfClock::now();
    static uint64_t perf_frames = 0;
    perf_frames++;
    // breakdown-recomp patch: a frame that took over 40 ms (XBE_LONG_FRAME_MS) is logged with the shaders and pipelines
    // made in it, to tell a pipeline or shader build (stutter on a first visit) from anything else
    {
        static const double long_ms = [] {
            const char* v = std::getenv("XBE_LONG_FRAME_MS");
            return v && *v ? std::atof(v) : 40.0;
        }();
        static PerfClock::time_point last = PerfClock::now();
        static uint64_t frame = 0, last_shaders = 0, last_cached = 0, last_psos = 0;
        static double last_compile = 0, last_pso = 0;
        frame++;
        double ms = PerfMs(last);
        last = PerfClock::now();
        const Perf& p = g_perf;
        if (ms > long_ms)
            LOGR("perf: long frame %llu: %.1f ms, %llu shaders compiled (%.1f ms), %llu from the disk cache, %llu psos "
                 "(%.1f ms)",
                 (unsigned long long)frame, ms, (unsigned long long)(p.shaders - last_shaders), p.compile - last_compile,
                 (unsigned long long)(p.shaders_cached - last_cached), (unsigned long long)(p.psos - last_psos),
                 p.pso - last_pso);
        bool reset = PerfMs(perf_start) >= 1000.0;  // g_perf starts again below
        last_shaders = reset ? 0 : p.shaders;
        last_cached = reset ? 0 : p.shaders_cached;
        last_psos = reset ? 0 : p.psos;
        last_compile = reset ? 0 : p.compile;
        last_pso = reset ? 0 : p.pso;
    }
    double el = PerfMs(perf_start);
    if (el >= 1000.0) {
        Perf& p = g_perf;
        double n = double(perf_frames);
        double host = p.draw + p.clear + p.copy + p.present + p.sync;
        LOGR("perf: %.1f fps %.2f ms/frame | host %.2f (draw %.2f: assemble %.2f bind %.2f [check %.2f, upload %.2f] "
             "compile %.2f; clear %.2f copy %.2f sync %.2f present %.2f [swap %.2f wait %.2f]) other %.2f",
             n * 1000.0 / el, el / n, host / n, p.draw / n, p.assemble / n, p.bind / n, p.sig / n, p.texup / n,
             p.compile / n, p.clear / n, p.copy / n, p.sync / n, p.present / n, p.swap / n, p.wait / n,
             (el - host) / n);
        // mechassault-recomp patch (overnight audit, from Breakdown's perf pass): the GPU's own time (time stamps
        // around each command list)
        if (p.gpu_frames)
            LOGR("perf: gpu %.2f ms/frame, max %.2f (%llu frames), lists waited in the queue %.2f ms, max %.2f | per "
                 "frame %.1f barriers, %.1f target changes",
                 p.gpu / double(p.gpu_frames), p.gpu_max, (unsigned long long)p.gpu_frames,
                 p.queued_n ? p.queued / double(p.queued_n) : 0.0, p.queued_max, p.barriers / n, p.rt_binds / n);
        LOGR("perf: title thread per frame: recording %.2f ms, waiting %.2f ms (%.1f waits: read-back %.2f "
             "resource %.2f fence %.2f flush %.2f copy %.2f, next frame %.2f) | read-backs waited for: %.1f lock, "
             "%.1f NOOVERWRITE",
             g_perf_capture_ns.exchange(0) / n / 1e6, g_perf_wait_ns.exchange(0) / n / 1e6,
             g_perf_waits.exchange(0) / n, g_perf_wait_kind_ns[0].exchange(0) / n / 1e6,
             g_perf_wait_kind_ns[1].exchange(0) / n / 1e6, g_perf_wait_kind_ns[2].exchange(0) / n / 1e6,
             g_perf_wait_kind_ns[3].exchange(0) / n / 1e6, g_perf_wait_kind_ns[4].exchange(0) / n / 1e6,
             g_perf_wait_kind_ns[5].exchange(0) / n / 1e6, g_perf_sync_block.exchange(0) / n,
             g_perf_sync_late.exchange(0) / n);
        LOGR("perf: per frame %.0f draws (%.0f raw) %.0fk verts %.1f MB upload %.1f overflow | %.0f checks %.2f MB "
             "hashed | %.1f tex uploads %.2f MB, %.1f new tex, %.1f new targets, %.1f target uploads, %.1f shrinks, "
             "%.1f read-backs %.1f late | %llu shaders compiled, %llu from the disk cache, %llu psos (%.1f ms) this second",
             p.draws / n, p.raw / n, p.verts / n / 1000.0, p.upload / n / 1048576.0, p.overflow / n, p.sigs / n,
             p.sig_bytes / n / 1048576.0, p.texups / n, p.texup_bytes / n / 1048576.0, p.newtex / n,
             p.targets / n, p.rtups / n, p.shrinks / n, p.syncs / n, p.lates / n,
             (unsigned long long)p.shaders, (unsigned long long)p.shaders_cached, (unsigned long long)p.psos, p.pso);
        g_perf = Perf{};
        perf_start = PerfClock::now();
        perf_frames = 0;
    }
}

void D3D12Backend::Present(const Surface& front) {
    PerfScope perf_present{g_perf.present};
    if (cap_) {
        FinishCapture(front);
    } else if (g_capture.exchange(false) && CaptureOn()) {
        StartCapture();
    }
    FxFrameEnd();
    ResizeSwap();
    gpu::wide::SetView(app::WideView());  // breakdown-recomp patch: the next frame's draws
    g_shape_pixels = scale_ / wide::View();  // mechassault-recomp patch (gpu/shapes.h)
    hud_tex_last_.swap(hud_tex_now_);  // mechassault-recomp patch: HudShift's frame
    hud_rects_last_.swap(hud_rects_now_);
    hud_box_last_ = hud_box_now_;
    if (hud_split_now_) {
        hud_split_game_ = true;
        hud_split_misses_ = 0;
    } else if (hud_split_game_ && ++hud_split_misses_ >= 30) {
        hud_split_game_ = false;
    }
    hud_split_now_ = false;
    if (wide::g_title_shown != hud_title_now_) LOGR("title screen %s", hud_title_now_ ? "shown" : "left");
    wide::g_title_shown = hud_title_now_;
    hud_title_now_ = false;
    hud_box_now_ = false;
    hud_rects_now_.clear();
    hud_tex_now_.clear();
    hud_sides_last_.swap(hud_sides_now_);
    hud_sides_now_.clear();
    // a paused game's popup keeps the HUD where it was. mechassault-recomp patch (issue #10): play ends only after a few
    // frames in a row without a 3D scene or a moved HUD piece, so one odd frame (a hitch, a frame with no draws) does
    // not put the whole HUD back in the 4:3 layout for a frame
    if (hud_3d_now_ >= 150 || (hud_play_ && hud_moved_)) {
        hud_play_ = true;
        hud_play_misses_ = 0;
    } else if (hud_play_ && ++hud_play_misses_ >= 4) {
        hud_play_ = false;
    }
    {
        float vw = 0, vh = 0;
        PictureSize(vw, vh);
        std::lock_guard l(g_prompts_lock);
        g_prompts.rects.swap(prompts_now_);
        g_prompts.w = vw, g_prompts.h = vh, g_prompts.bw = float(bb_w_), g_prompts.bh = float(bb_h_);
        g_prompts.x = (g_prompts.bw - vw) / 2, g_prompts.y = (g_prompts.bh - vh) / 2;
    }
    prompts_now_.clear();
    if (!hud_play_) hud_sticky_.clear();
    if (!hud_text_)
        for (uint32_t t : hud_learn_now_)
            if (!wide::NotHud(HudSignature(t)) && hud_sticky_.insert(t).second) {  // mechassault-recomp patch: NotHud
                 // mechassault-recomp patch: what the title can list (wide::SetKnownHud)
                static std::unordered_set<uint64_t> logged;
                if (uint64_t sig = HudSignature(t); logged.insert(sig).second) LOGR("hud: learned %016llX", (unsigned long long)sig);
            }
    hud_learn_now_.clear();
    hud_text_last_ = hud_text_;
    hud_3d_now_ = hud_moved_ = 0;
    hud_text_ = false;
    Target* t = EnsureTarget(front, false);
    // mechassault-recomp patch (overnight audit): XBE_PRESENTLOG=1 (tests) logs every change of the presented surface's
    // size and the window's, for "the window resizes for a split second on a level switch"
    if (static const bool plog = std::getenv("XBE_PRESENTLOG") != nullptr; plog) {
        static uint64_t last = 0;
        static int n = 0;
        uint64_t now = uint64_t(t ? t->gw : 0) << 48 | uint64_t(t ? t->gh : 0) << 32 | uint64_t(bb_w_) << 16 | bb_h_;
        if (now != last && n++ < 200)
            LOGR("present %llu: surface %08X %ux%u (drawn %ux%u) to a %ux%u window", (unsigned long long)presents_,
                 front.data, t ? t->gw : 0, t ? t->gh : 0, t ? t->w : 0, t ? t->h : 0, bb_w_, bb_h_);
        last = now;
    }
    if (t && LatchCpuWrite(*t)) UploadTarget(*t, front);
    if (t) Resolve(*t);
    if (uint32_t b = app::Get().brightness; b != brightness_applied_) {  // mechassault-recomp patch
        brightness_applied_ = b;
        ramp_dirty_ = true;
    }
    if (ramp_dirty_) UploadGammaRamp();
    Transition(lut_.Get(), lut_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    uint32_t bi = swap_->GetCurrentBackBufferIndex();
    DrawFrame(t, bi);
    Submit(false);
    present_fence_[presents_ % (kFrames + 1)].store(fence_value_);
    DeliverReports();
    bool vsync = app::SyncToDisplay();  // mechassault-recomp patch: an FPS limit above the display's rate wins over V-Sync
    auto perf_swap = PerfClock::now();
    HRESULT presented = swap_->Present(vsync ? 1 : 0, !vsync && tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
    // mechassault-recomp patch (from breakdown-recomp): a lost device (a driver reset, a hung GPU) is logged once with
    // its reason
    if (FAILED(presented)) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            HRESULT why = dev_->GetDeviceRemovedReason();
            LOGE("d3d12: present failed %08X, device removed reason %08X%s", unsigned(presented), unsigned(why),
                 why == DXGI_ERROR_DEVICE_HUNG    ? " (GPU hung)"
                 : why == DXGI_ERROR_DEVICE_RESET ? " (device reset)"
                 : why == DXGI_ERROR_DRIVER_INTERNAL_ERROR ? " (driver internal error)"
                 : why == DXGI_ERROR_DEVICE_REMOVED ? " (device removed)"
                                                    : "");
            logx::Flush();
        }
    }
    g_perf.swap += PerfMs(perf_swap);

    presents_++;
    presents_seen_.store(presents_);
    frame_++;
    ReleaseOldTextures();
    ResetFrame();
    pack_upload_ = 0;
    CountFps();
    if (diag::Perf()) LogPerf();
    ApplySettings();
}

// the slot is not reused before the caller's wait: the title runs at most one present ahead
void D3D12Backend::WaitGpuFrame(uint64_t n) {
    uint64_t fence = present_fence_[n % (kFrames + 1)].load();
    if (fence > fence_->GetCompletedValue()) fence_->SetEventOnCompletion(fence, nullptr);
}

void D3D12Backend::ApplySettings() {
    if (texturedumper::Update()) ReleasePackTextures();
    float want = app::RenderScale(guest_h_);
    bool remake = ext_ && ext_->Settings();
    if (std::fabs(want - scale_) > 1e-4f || remake) {
        Flush();
        for (auto& [key, tg] : targets_) (tg.depth ? free_dsv_ : free_rtv_).push_back(tg.view);
        targets_.clear();
        for (auto& [key, c] : subs_) CurrentFrame().garbage.push_back(c.res);  // breakdown-recomp patch
        subs_.clear();
        for (auto& [key, tg] : aside_) {
            (tg.depth ? free_dsv_ : free_rtv_).push_back(tg.view);
            CurrentFrame().garbage.push_back(tg.res);
            if (tg.fb) CurrentFrame().garbage.push_back(tg.fb);
        }
        aside_.clear();
        scale_ = want;
        if (ext_) ext_->Reset(*this);
        bound_rt_ = bound_ds_ = nullptr;
    }
}

// the target resolved, then shrunk with o when it is not guest sized BGRA; res null on failure
D3D12Backend::CopySource D3D12Backend::PrepareCopySource(Target& t, const ShrinkOptions& o) {
    Resolve(t);
    CopySource out{t.res.Get(), nullptr};
    if (t.w != t.gw || t.h != t.gh || t.fmt != kBgra) {
        out.down = Shrink(t.res.Get(), t.state, t.fmt, t.gw, t.gh, o);
        out.res = out.down.Get();
    } else {
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    return out;
}

// long unused: the title freed it and other data is at this address now
bool D3D12Backend::TargetStale(uint32_t data) const {
    auto it = target_used_.find(data);
    uint64_t used = it == target_used_.end() ? 0 : it->second;
    return frame_ - used > kStaleFrames;
}

// the CPU reads a surface the GPU drew: bring the pixels back
void D3D12Backend::Sync(uint32_t data, uint32_t) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || !it->second.drawn || TargetStale(data)) return;
    PerfScope perf_sync{g_perf.sync};
    g_perf.syncs++;
    if (diag::Perf()) {
        LOG_FIRST(16, "perf: read-back of %08X (%ux%u guest, %ux%u host)", data, it->second.gw, it->second.gh,
                  it->second.w, it->second.h);
    }
    Target& t = it->second;
    // src.down, when there is one, stays alive until ReadBack is done
    CopySource src = PrepareCopySource(t, {});
    if (!src.res) return;
    std::vector<uint8_t> px;
    if (!ReadBack(src.res, t.gw, t.gh, px)) return;
    // color targets are 32 bit linear in guest memory, the pitch rounds to 64 bytes
    uint32_t pitch = GuestPitch(t.gw);
    uint8_t* guest = static_cast<uint8_t*>(kernel::HostPtr(data));
    for (uint32_t y = 0; y < t.gh; y++) std::memcpy(guest + size_t(y) * pitch, &px[size_t(y) * t.gw * 4], t.gw * 4);
    t.read = std::move(px);
    t.drawn = false;
    t.sig = MemSig(t.data, t.bytes);
}

// A NOOVERWRITE lock: the console reads whatever the GPU has finished, so a surface locked every frame gets the newest
// finished copy (a frame or two old) and the CPU never waits on the GPU; one locked now and then still waits in Sync
void D3D12Backend::SyncLate(uint32_t data) {
    if (!DeliverLate(data)) Sync(data, 0);
    RecordLate(data);
}

bool D3D12Backend::DeliverLate(uint32_t data) {
    std::lock_guard lock(late_lock_);
    auto it = late_.find(data);
    if (it == late_.end()) return false;
    Late& l = it->second;
    uint64_t done = fence_->GetCompletedValue();
    uint64_t now = presents_seen_.load();
    int best = -1;
    for (int i = 0; i < kFrames; i++) {
        bool finished = l.fence[i] && l.fence[i] <= done;
        bool recent = now - l.frame[i] <= uint64_t(kFrames) + 1;
        bool newest = best < 0 || l.fence[i] > l.fence[best];
        if (finished && recent && newest) best = i;
    }
    if (best < 0) {
        if (diag::Perf()) {
            LOG_FIRST(16, "perf: late %08X nothing finished: done %llu now %llu, slots %llu/%llu %llu/%llu %llu/%llu",
                      data, (unsigned long long)done, (unsigned long long)now, (unsigned long long)l.fence[0],
                      (unsigned long long)l.frame[0], (unsigned long long)l.fence[1], (unsigned long long)l.frame[1],
                      (unsigned long long)l.fence[2], (unsigned long long)l.frame[2]);
        }
        return false;
    }
    if (l.fence[best] > l.delivered) {
        uint8_t* p = nullptr;
        // the last row is not padded to the pitch: a range to the end of the pitch fails to map
        D3D12_RANGE rr{0, size_t(l.row_pitch) * (l.gh - 1) + l.gw * 4};
        if (FAILED(l.rb[best]->Map(0, &rr, reinterpret_cast<void**>(&p)))) return false;
        uint32_t pitch = GuestPitch(l.gw);
        uint8_t* dst = static_cast<uint8_t*>(kernel::HostPtr(data));
        for (uint32_t y = 0; y < l.gh; y++) std::memcpy(dst + size_t(y) * pitch, p + size_t(y) * l.row_pitch, l.gw * 4);
        D3D12_RANGE none{0, 0};
        l.rb[best]->Unmap(0, &none);
        l.delivered = l.fence[best];
    }
    return true;
}

// a slot set for another size: its buffers go with the frame
void D3D12Backend::ResetLate(Late& l, const Target& t) {
    auto& garbage = CurrentFrame().garbage;
    for (auto& r : l.rb) {
        if (r) garbage.push_back(r);
    }
    if (l.down) garbage.push_back(l.down);
    l = Late{};
    l.gw = t.gw;
    l.gh = t.gh;
}

// the target as a guest sized BGRA copy source, shrunk into l.down when it is not one already
ID3D12Resource* D3D12Backend::PrepareLateSource(Target& t, Late& l) {
    ShrinkOptions reuse{.into = l.down.Get(), .into_state = l.down_state};
    CopySource src = PrepareCopySource(t, reuse);
    if (src.down) {
        l.down = src.down;
        l.down_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    }
    return src.res;
}

// src into the readback buffer of the slot, made on first use
void D3D12Backend::RecordLateCopy(Late& l, uint32_t slot, ID3D12Resource* src) {
    D3D12_RESOURCE_DESC rd = src->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size;
    UINT64 bytes;
    dev_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &bytes);
    if (!l.rb[slot]) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd = BufferDesc(bytes);
        if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&l.rb[slot])))) {
            return;
        }
    }
    D3D12_TEXTURE_COPY_LOCATION dl{l.rb[slot].Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dl.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION sl{src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    GpuMark("late copy");  // mechassault-recomp patch (overnight audit)
    l.row_pitch = fp.Footprint.RowPitch;
    l.fence[slot] = fence_value_ + 1;  // the next Submit carries it
    l.frame[slot] = presents_;
    l.next = (slot + 1) % kFrames;
}

void D3D12Backend::RecordLate(uint32_t data) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || TargetStale(data)) return;
    Target& t = it->second;
    PerfScope perf_sync{g_perf.sync};
    g_perf.lates++;
    // what DeliverLate or Sync left in guest memory is no CPU write to upload back
    t.sig = MemSig(t.data, t.bytes);
    t.read.clear();
    std::lock_guard lock(late_lock_);
    Late& l = late_[data];
    if (l.gw != t.gw || l.gh != t.gh) {
        if (diag::Perf()) LOG_FIRST(16, "perf: late %08X ring reset, %ux%u -> %ux%u", data, l.gw, l.gh, t.gw, t.gh);
        ResetLate(l, t);
    }
    // a copy for a later lock, unless the GPU is a whole ring behind
    uint32_t slot = l.next;
    if (l.fence[slot] > fence_->GetCompletedValue()) return;
    ID3D12Resource* src = PrepareLateSource(t, l);
    if (!src) return;
    RecordLateCopy(l, slot, src);
}

// filters src into a new w x h target, left as a copy source
ComPtr<ID3D12Resource> D3D12Backend::Shrink(ID3D12Resource* src, D3D12_RESOURCE_STATES& st, DXGI_FORMAT fmt,
                                            uint32_t w, uint32_t h, const ShrinkOptions& o) {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC td = Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, w, h);
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = td.Format;
    ComPtr<ID3D12Resource> down = o.into;
    D3D12_RESOURCE_STATES down_state = o.into ? o.into_state : D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_perf.shrinks++;
    if (free_rtv_.empty()) return nullptr;
    if (down) {
        Transition(down.Get(), down_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    } else if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td,
                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&down)))) {
        return nullptr;
    }
    // borrows the next free view without taking it, only for this recording
    D3D12_CPU_DESCRIPTOR_HANDLE rh = Cpu(rtv_heap_.Get(), free_rtv_.back(), rtv_inc_);
    dev_->CreateRenderTargetView(down.Get(), nullptr, rh);
    Transition(src, st, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    SetBlitTarget(rh, w, h);
    float uv[4] = {0, 0, 1, 1};
    Blit(src, fmt, uv, {.alpha = true, .taps = o.taps, .mul = o.mul});
    Transition(down.Get(), down_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    return down;
}

// a BGRA copy source to the CPU, rows packed; waits for the GPU
bool D3D12Backend::ReadBack(ID3D12Resource* res, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    D3D12_RESOURCE_DESC rd = res->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size;
    UINT64 bytes;
    dev_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &bytes);
    ComPtr<ID3D12Resource> rb;
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd = BufferDesc(bytes);
    if (FAILED(dev_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&rb)))) {
        return false;
    }
    D3D12_TEXTURE_COPY_LOCATION dl{rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dl.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION sl{res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    cl_->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    GpuMark("readback");  // mechassault-recomp patch (overnight audit)
    Flush();
    uint8_t* p = nullptr;
    rb->Map(0, nullptr, reinterpret_cast<void**>(&p));
    out.resize(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++) std::memcpy(&out[size_t(y) * w * 4], p + size_t(y) * fp.Footprint.RowPitch, w * 4);
    rb->Unmap(0, nullptr);
    return true;
}

// BMP file and info header: byte offsets of the fields CapSave writes
constexpr int kBmpHeaderBytes = 54;
constexpr int kBmpFileSize = 2;
constexpr int kBmpPixelOffset = 10;
constexpr int kBmpInfoSize = 14;
constexpr int kBmpWidth = 18;
constexpr int kBmpHeight = 22;  // negative: rows top down
constexpr int kBmpPlanes = 26;
constexpr int kBmpBitCount = 28;
constexpr int kBmpImageSize = 34;
constexpr uint32_t kBmpInfoBytes = 40;

void D3D12Backend::CapSave(const CapImage& img, const char* name) {
    ComPtr<ID3D12Resource> down = Shrink(img.res, *img.state, img.fmt, img.w, img.h, {.mul = img.mul});
    std::vector<uint8_t> px;
    if (!down || !ReadBack(down.Get(), img.w, img.h, px)) return;
    FILE* f = _wfopen((cap_dir_ / (std::string(name) + ".bmp")).c_str(), L"wb");
    if (!f) return;
    uint8_t hd[kBmpHeaderBytes] = {'B', 'M'};  // BITMAPFILEHEADER and BITMAPINFOHEADER, top down 32 bit
    auto put = [&](int o, uint32_t v) { std::memcpy(hd + o, &v, 4); };
    put(kBmpFileSize, kBmpHeaderBytes + uint32_t(px.size()));
    put(kBmpPixelOffset, kBmpHeaderBytes);
    put(kBmpInfoSize, kBmpInfoBytes);
    put(kBmpWidth, img.w);
    put(kBmpHeight, uint32_t(-int32_t(img.h)));
    hd[kBmpPlanes] = 1;
    hd[kBmpBitCount] = 32;
    put(kBmpImageSize, uint32_t(px.size()));
    fwrite(hd, 1, kBmpHeaderBytes, f);
    fwrite(px.data(), 1, px.size(), f);
    fclose(f);
}

void D3D12Backend::CapSave(Target& t, const char* name) {
    DXGI_FORMAT fmt = t.depth ? kDepthRead : t.fmt;
    float mul = t.depth ? 1 : t.range;
    CapSave({.res = t.res.Get(), .state = &t.state, .fmt = fmt, .w = t.gw, .h = t.gh, .mul = mul}, name);
}

// the frame moves to another target: save the one it leaves
void D3D12Backend::CapStep(const Surface& rt) {
    uint32_t d = rt.header ? mem::VirtualFromPhysical(rt.data) : 0;
    if (d == cap_rt_) return;
    auto it = targets_.find(TargetMapKey(cap_rt_, false));
    if (cap_rt_ && it != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X", cap_i_, cap_rt_);
        CapSave(it->second, name);
    }
    auto z = targets_.find(TargetMapKey(cap_rt_, true));
    if (cap_rt_ && z != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X_z", cap_i_, cap_rt_);
        CapSave(z->second, name);
    }
    cap_rt_ = d;
}

void D3D12Backend::Capture(Target& t, const char* tag, float mul) {
    if (!cap_) return;
    char name[32];
    snprintf(name, sizeof(name), "%04u_%s_%08X", cap_i_, tag, t.data);
    CapSave({.res = t.res.Get(), .state = &t.state, .fmt = t.fmt, .w = t.gw, .h = t.gh, .mul = mul}, name);
}

void D3D12Backend::SetGamma(const uint8_t* ramp) {
    std::memcpy(ramp_, ramp, sizeof(ramp_));
    ramp_set_ = true;
    ramp_dirty_ = true;
}

}  // namespace

void CaptureFrameTo(const std::filesystem::path& dir) {
    {
        std::lock_guard l(g_capture_to_lock);
        g_capture_to = dir;
    }
    g_capture = true;
}

std::unique_ptr<Backend> CreateBackend() { return std::make_unique<D3D12Backend>(); }
void PrecompileVertexProgram(const VertexShader& vs) { PrecompileVertexProgramNow(vs); }  // breakdown-recomp patch
void SetPipelineStage(const std::string& name) { pipes::SetStage(name); }                // breakdown-recomp patch

}  // namespace gpu
