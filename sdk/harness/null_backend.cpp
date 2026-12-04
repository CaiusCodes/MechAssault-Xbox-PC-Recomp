// headless renderer: counts frames and draws, logs draw lists, draws chosen frames with the reference renderer
// REF=N: every Nth frame drawn on the CPU into guest memory and saved as cap/ref_<frame>.tga
// CAP=N: every Nth frame's draws listed in cap/draws_<frame>.txt
// snap in the run folder: the next two frames drawn and saved as snap_1.tga and snap_2.tga, then snap is removed
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <cstring>
#include <filesystem>
#include <string>

#include "app/app.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/texture.h"
#include "harness.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "reference_renderer.h"

namespace gpu {

namespace {

// breakdown-recomp patch: MEMDUMP=f1,f2,... writes the guest's committed memory at those frames to cap/mem_<f>.bin
// as records of (u32 guest address, u32 size, bytes), for finding game variables by comparing runs
void DumpMemory(uint64_t frame) {
    static const std::vector<uint64_t> at = [] {
        std::vector<uint64_t> v;
        if (const char* e = std::getenv("MEMDUMP"))
            for (const char* p = e; *p;) {
                v.push_back(std::strtoull(p, const_cast<char**>(&p), 10));
                if (*p == ',') p++;
                else break;
            }
        return v;
    }();
    if (std::find(at.begin(), at.end(), frame) == at.end()) return;
    uint64_t base = uint64_t(reinterpret_cast<uintptr_t>(mem::Base())), top = base + (1ull << 32);
    std::FILE* maps = std::fopen("/proc/self/maps", "r");
    std::FILE* out = std::fopen((app::ExeDir() / ("cap/mem_" + std::to_string(frame) + ".bin")).string().c_str(), "wb");
    if (!maps || !out) return;
    char line[512];
    uint64_t total = 0;
    while (std::fgets(line, sizeof line, maps)) {
        unsigned long long lo, hi;
        char perms[8];
        if (std::sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) != 3 || perms[0] != 'r') continue;
        if (hi <= base || lo >= top) continue;
        lo = std::max<unsigned long long>(lo, base);
        hi = std::min<unsigned long long>(hi, top);
        uint32_t va = uint32_t(lo - base), size = uint32_t(hi - lo);
        if (va >= 0xF0000000u) continue;  // the write combined view repeats physical memory
        std::fwrite(&va, 4, 1, out);
        std::fwrite(&size, 4, 1, out);
        std::fwrite(reinterpret_cast<const void*>(uintptr_t(lo)), 1, size, out);
        total += size;
    }
    std::fclose(maps);
    std::fclose(out);
    LOGI("harness: frame %llu, %llu MB of guest memory dumped", (unsigned long long)frame, (unsigned long long)(total >> 20));
}


class NullBackend final : public Backend {
public:
    bool Init(uint32_t w, uint32_t h) override {
        LOGI("renderer: headless %ux%u", w, h);
        std::filesystem::create_directories(app::ExeDir() / "cap");
        return true;
    }
    void Clear(const State& s, uint32_t n, const uint8_t* rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) override {
        if (drawing_) reference::Clear(s, n, rects, flags, color, z, stencil);
    }
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override {
        draws_++;
        if (drawing_) reference::Draw(s, prim, start, count, indices);
        if (list_) List(s, prim, start, count);
    }
    void Copy(const Surface& src, const Surface& dst, uint32_t n, uint32_t rects, uint32_t points) override {
        if (drawing_) reference::Copy(src, dst, n, rects, points);
        else CopySurfaceMemory(src, dst, n, rects, points);
    }
    void Present(const Surface& front) override {
        if (list_) {
            std::fclose(list_);
            list_ = nullptr;
        }
        if (draws_ == last_draws_) empty_++;
        last_draws_ = draws_;
        // breakdown-recomp patch: REF_FROM=F draws every frame from F (for effects that read the last frame), still saving every REF
        static const long every_save = harness::Env("REF");
        if (drawing_ && !snap_ && every_save && frames_ % every_save == 0 && long(frames_) >= harness::Env("REF_AFTER"))
            reference::WriteTga(front, File("cap/ref_%05llu.tga", frames_).c_str());
        // snap asks for the next two frames drawn
        std::string snap = (app::ExeDir() / "snap").string();
        if (snap_ == 2) {
            reference::WriteTga(front, (app::ExeDir() / "snap_2.tga").string().c_str());
            std::remove(snap.c_str());
            snap_ = 0;
        } else if (snap_ == 1) {
            reference::WriteTga(front, (app::ExeDir() / "snap_1.tga").string().c_str());
            snap_ = 2;
        } else if (FILE* f = std::fopen(snap.c_str(), "r")) {
            std::fclose(f);
            snap_ = 1;
        }
        static const long every = harness::Env("REF"), cap = harness::Env("CAP");
        static const long from = harness::Env("REF_FROM");
        // breakdown-recomp patch: REF_AFTER=F saves the REF frames only from frame F on
        static const long after = harness::Env("REF_AFTER");
        drawing_ = snap_ || (every && long(frames_ + 1) >= after && (frames_ + 1) % every == 0) ||
                   (from && long(frames_ + 1) >= from);
        if (drawing_) reference::BeginFrame();
        harness::g_frames = frames_ + 1;
        DumpMemory(frames_);
        // breakdown-recomp patch: FRAMELOG=1 logs each frame's draw count, for lining runs up by their scene cuts
        static const bool framelog = harness::Env("FRAMELOG") != 0;
        if (framelog) LOGI("framelog %llu %llu", frames_ + 1, draws_ - framelog_draws_);
        framelog_draws_ = draws_;
        if (++frames_ % 60 == 0) LOGI("renderer: frame %llu, %llu draws, %llu empty frames", frames_, draws_, empty_);
        if (cap && frames_ % cap == 0) list_ = std::fopen(File("cap/draws_%05llu.txt", frames_).c_str(), "w");
    }
    void Sync(uint32_t, uint32_t) override {}
    void SyncLate(uint32_t) override {}
    void Flush() override {}
    void SetGamma(const uint8_t*) override {}

private:
    unsigned long long framelog_draws_ = 0;
    static std::string File(const char* fmt, unsigned long long n) {
        char name[64];
        std::snprintf(name, sizeof name, fmt, n);
        return (app::ExeDir() / name).string();
    }

    // one draw's state, textures, transforms, declaration and first vertex
    void List(const State& s, uint32_t prim, uint32_t start, uint32_t count) {
        FILE* f = list_;
        std::fprintf(f, "DRAW prim=%u n=%u vs=%X ps=%X rt=%08X tex0=%08X light=%u blend=%u %X %X cw=%X at=%u z=%u\n", prim, count,
                     s.vs_handle, s.ps ? s.ps->handle : 0, s.rt.data, s.textures[0], s.rs[kRsLighting], s.simple[kMBlendEnable >> 2],
                     s.simple[kMSrcBlend >> 2], s.simple[kMDestBlend >> 2], s.simple[kMColorWriteEnable >> 2],
                     s.simple[kMAlphaTestEnable >> 2], s.rs[kRsZEnable]);
        const auto& t0 = s.tss[0];
        TextureDesc d;
        if (s.textures[0] && Describe(s.textures[0], d))
            std::fprintf(f, "  tex %ux%u fmt %X cop %u %X %X aop %u %X %X\n", d.width, d.height, d.format, t0[kTssColorOp],
                         t0[kTssColorArg1], t0[kTssColorArg2], t0[kTssAlphaOp], t0[kTssAlphaArg1], t0[kTssAlphaArg2]);
        std::fprintf(f, "  ttf %X tci %X addr %u %u t16", t0[kTssTextureTransformFlags], t0[kTssTexCoordIndex], t0[kTssAddressU],
                     t0[kTssAddressV]);
        auto matrix = [&](const char* name, uint32_t which) {
            std::fprintf(f, "%s", name);
            for (float v : s.transforms[which]) std::fprintf(f, " %g", v);
        };
        matrix("", 16);
        matrix("\n  world", 256);
        matrix("\n  view", 2);
        matrix("\n  proj", 3);
        std::fprintf(f, "\n");
        if (s.vs) {
            std::fprintf(f, "  decl");
            for (int r = 0; r < 16; r++) {
                const auto& in = s.vs->inputs[size_t(r)];
                if (in.stream >= 0) std::fprintf(f, " v%d:%d+%u/%X", r, in.stream, in.offset, in.type);
            }
            std::fprintf(f, "\n");
        }
        if (s.streams[0].vb) {
            // the vertex buffer's Data at +4 is a physical address
            uint32_t data = mem::VirtualFromPhysical(kernel::R32(s.streams[0].vb + 4)) + start * s.streams[0].stride;
            std::fprintf(f, "  v0 stride %u:", s.streams[0].stride);
            for (uint32_t i = 0; i < s.streams[0].stride / 4 && i < 10; i++) {
                uint32_t v = kernel::R32(data + i * 4);
                float x;
                std::memcpy(&x, &v, 4);
                std::fprintf(f, " %g(%08X)", x, v);
            }
            std::fprintf(f, "\n");
        }
    }

    unsigned long long frames_ = 0, draws_ = 0, last_draws_ = 0, empty_ = 0;
    bool drawing_ = false;
    int snap_ = 0;
    FILE* list_ = nullptr;
};

}  // namespace

std::unique_ptr<Backend> CreateBackend() { return std::make_unique<NullBackend>(); }
void PrecompileVertexProgram(const VertexShader&) {}  // breakdown-recomp patch: no shaders to build here
void SetPipelineStage(const std::string&) {}             // breakdown-recomp patch

}  // namespace gpu
