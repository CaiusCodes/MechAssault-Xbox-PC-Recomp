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

bool Upscale4x(const uint8_t* rgba, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    std::lock_guard l(g_lock);
    if (!Start() || !g_net) return false;
    ncnn::Mat in(int(w), int(h), 3);
    for (int c = 0; c < 3; c++) {
        float* p = in.channel(c);
        for (size_t i = 0, n = size_t(w) * h; i < n; i++) p[i] = rgba[i * 4 + c] * (1.0f / 255);
    }
    ncnn::Mat up;
    {
        ncnn::Extractor ex = g_net->create_extractor();
        if (ex.input("in0", in) != 0 || ex.extract("out0", up) != 0) return false;
    }
    uint32_t W = w * 4, H = h * 4;
    if (uint32_t(up.w) != W || uint32_t(up.h) != H || up.c != 3) return false;
    out.assign(size_t(W) * H * 4, 255);
    for (int c = 0; c < 3; c++) {
        const float* p = up.channel(c);
        for (size_t i = 0, n = size_t(W) * H; i < n; i++) {
            float v = p[i] * 255.0f + 0.5f;
            out[i * 4 + c] = uint8_t(v <= 0 ? 0 : v >= 255 ? 255 : v);
        }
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
