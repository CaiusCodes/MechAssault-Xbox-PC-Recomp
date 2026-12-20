// breakdown-recomp patch (j, 2026-12-08): F1 > Graphics > AI textures' upscaler (ai_upscale.h)
#include "gpu/ai_upscale.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "core/log.h"
#include "gpu/ai_model.h"
#include "gpu.h"  // ncnn
#include "net.h"  // ncnn

namespace gpu::ai {

namespace {

std::mutex g_lock;  // one upscale at a time, and the exit's clean up
bool g_tried = false;
bool g_ready = false;
bool g_vulkan = false;
std::string g_device;
ncnn::Net* g_net = nullptr;

// at exit: a Vulkan instance left alive can crash some drivers' own clean up; skipped while an upscale still runs
void Shutdown() {
    std::unique_lock l(g_lock, std::try_to_lock);
    if (!l.owns_lock()) return;
    delete g_net;
    g_net = nullptr;
    if (g_vulkan) ncnn::destroy_gpu_instance();
    g_ready = false;
}

bool Start() {
    if (g_tried) return g_ready;
    g_tried = true;
    ncnn::create_gpu_instance();
    int gpus = ncnn::get_gpu_count();
    g_vulkan = gpus > 0;
    g_net = new ncnn::Net;
    ncnn::Option& o = g_net->opt;
    o.use_vulkan_compute = g_vulkan;
    o.num_threads = int(std::max(1u, std::thread::hardware_concurrency() / 2));  // the game keeps the rest
    o.use_fp16_packed = true;
    o.use_fp16_storage = true;
    o.use_fp16_arithmetic = false;  // fp16 sums drift on some GPUs
    if (g_vulkan) {
        int index = ncnn::get_default_gpu_index();
        g_net->set_vulkan_device(index);
        g_device = ncnn::get_gpu_info(index).device_name();
    } else {
        ncnn::destroy_gpu_instance();
        g_device = "CPU";
    }
    bool ok = g_net->load_param_mem(kAiModelParam) == 0;
    // the weights stay in the executable's array: ncnn reads them in place
    ok = ok && g_net->load_model(kAiModelBin) == int(sizeof(kAiModelBin));
    if (!ok) {
        LOGE("ai textures: the upscaler's model did not load");
        delete g_net;
        g_net = nullptr;
        if (g_vulkan) ncnn::destroy_gpu_instance();
        g_vulkan = false;
        return false;
    }
    LOGR("ai textures: PBRify SPAN 4x on %s", g_device.c_str());
    std::atexit(Shutdown);
    g_ready = true;
    return true;
}

}  // namespace

// mechassault-recomp patch (j, 2026-12-19): a big picture is upscaled in tiles. One pass over a 640x480 loading
// screen kept the GPU busy for a few hundred ms, and the game's frames waited behind it (hitches while textures were
// made). Each tile reads kTilePad more texels each side, so the model sees the same neighbours and no seams show
constexpr uint32_t kTile = 128, kTilePad = 16;

// one tile: texels [x0, x1) x [y0, y1) of the picture, read with pad, written 4x into out (W wide)
bool UpscaleTile(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                 std::vector<uint8_t>& out) {
    uint32_t px0 = x0 > kTilePad ? x0 - kTilePad : 0, py0 = y0 > kTilePad ? y0 - kTilePad : 0;
    uint32_t px1 = std::min(w, x1 + kTilePad), py1 = std::min(h, y1 + kTilePad);
    uint32_t tw = px1 - px0, th = py1 - py0;
    ncnn::Mat in(int(tw), int(th), 3);
    for (int c = 0; c < 3; c++) {
        float* p = in.channel(c);
        for (uint32_t y = 0; y < th; y++)
            for (uint32_t x = 0; x < tw; x++) p[y * tw + x] = rgba[(size_t(py0 + y) * w + px0 + x) * 4 + c] * (1.0f / 255);
    }
    ncnn::Mat up;
    {
        ncnn::Extractor ex = g_net->create_extractor();
        if (ex.input("in0", in) != 0 || ex.extract("out0", up) != 0) return false;
    }
    if (uint32_t(up.w) != tw * 4 || uint32_t(up.h) != th * 4 || up.c != 3) return false;
    uint32_t W = w * 4;
    for (int c = 0; c < 3; c++) {
        const float* p = up.channel(c);
        for (uint32_t y = y0 * 4; y < y1 * 4; y++)
            for (uint32_t x = x0 * 4; x < x1 * 4; x++) {
                float v = p[(y - py0 * 4) * (tw * 4) + (x - px0 * 4)] * 255.0f + 0.5f;
                out[(size_t(y) * W + x) * 4 + c] = uint8_t(v <= 0 ? 0 : v >= 255 ? 255 : v);
            }
    }
    return true;
}

bool Upscale4x(const uint8_t* rgba, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    std::lock_guard l(g_lock);
    if (!Start() || !g_net) return false;
    uint32_t W = w * 4, H = h * 4;
    out.assign(size_t(W) * H * 4, 255);
    for (uint32_t y = 0; y < h; y += kTile)
        for (uint32_t x = 0; x < w; x += kTile) {
            if (!UpscaleTile(rgba, w, h, x, y, std::min(w, x + kTile), std::min(h, y + kTile), out)) return false;
            if (w > kTile || h > kTile) std::this_thread::yield();
        }
    // alpha: stretched (bilinear, texel centres), the model only knows colour
    bool opaque = true;
    for (size_t i = 0, n = size_t(w) * h; i < n && opaque; i++) opaque = rgba[i * 4 + 3] == 255;
    if (!opaque) {
        for (uint32_t y = 0; y < H; y++) {
            float fy = std::clamp((y + 0.5f) / 4 - 0.5f, 0.0f, float(h - 1));
            uint32_t y0 = uint32_t(fy), y1 = std::min(y0 + 1, h - 1);
            float ty = fy - y0;
            for (uint32_t x = 0; x < W; x++) {
                float fx = std::clamp((x + 0.5f) / 4 - 0.5f, 0.0f, float(w - 1));
                uint32_t x0 = uint32_t(fx), x1 = std::min(x0 + 1, w - 1);
                float tx = fx - x0;
                auto a = [&](uint32_t xx, uint32_t yy) { return float(rgba[(size_t(yy) * w + xx) * 4 + 3]); };
                float v = (a(x0, y0) * (1 - tx) + a(x1, y0) * tx) * (1 - ty) + (a(x0, y1) * (1 - tx) + a(x1, y1) * tx) * ty;
                out[(size_t(y) * W + x) * 4 + 3] = uint8_t(v + 0.5f);
            }
        }
    }
    return true;
}

const char* Device() { return g_device.c_str(); }

}  // namespace gpu::ai
