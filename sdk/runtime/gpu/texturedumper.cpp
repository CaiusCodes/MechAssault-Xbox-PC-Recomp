#include "gpu/texturedumper.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef _WIN32
#include <wincodec.h>
#include <wrl/client.h>
#else
// breakdown-recomp patch (native Linux build): PNG through SDL, the pack folder watched with inotify
#include <SDL3/SDL.h>
#include <sys/inotify.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "app/app.h"
#include "core/log.h"
#include "gpu/ai_upscale.h"  // mechassault-recomp patch (from Breakdown)
#include "gpu/shaders.h"

// mechassault-recomp patch (from Breakdown): the AI textures' block compression (sdk/third_party/stb, public domain)
#define STB_DXT_IMPLEMENTATION
#define STB_DXT_STATIC
#include "../../third_party/stb/stb_dxt.h"

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
#endif

namespace gpu::texturedumper {

namespace {

namespace fs = std::filesystem;

constexpr size_t kKeyDigits = 16;
constexpr uint32_t kMaxSide = 16384;  // D3D12's 2D texture limit
constexpr uint32_t kDumpDds = 1;      // texture_dump_format
constexpr size_t kPaletteBytes = 256 * 4;
constexpr auto kSettle = std::chrono::milliseconds(500);  // files still being copied in
constexpr uint32_t kWatchRetry = 120;  // presents between tries while the pack folder is missing
#ifdef _WIN32
constexpr DWORD kPackChanges = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                               FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
#endif

using Clock = std::chrono::steady_clock;

// the settings as Update latched them, the render thread's
struct Latched {
    bool replacing = false;
    bool dumping = false;
    uint32_t format = 0;
    uint32_t ai = 0;  // mechassault-recomp patch (from Breakdown): AI textures, 0 off, 2 or 4 times each way
    std::string pack;  // mechassault-recomp patch (from Breakdown): the texture pack's folder in textures\replacement, empty: all of it
    bool operator==(const Latched&) const = default;
};

struct Pack {
    Latched set;
    uint32_t generation = 1;
    fs::path pack_dir;
    fs::path dump_dir;
    std::unordered_map<uint64_t, fs::path> files;  // by the key in their names; written by Update alone
    // mechassault-recomp patch (2026-12-19): the pack is listed on the worker (ListPack); its result waits here, under
    // lock, for the next Update. pack_list is the listing asked for last: an older one's result is dropped
    std::optional<std::unordered_map<uint64_t, fs::path>> pack_found;
    uint32_t pack_list = 0;
#ifdef _WIN32
    HANDLE watch = INVALID_HANDLE_VALUE;           // changes under pack_dir
#else
    int watch = -1;                                // breakdown-recomp patch: an inotify on pack_dir
#endif
    uint32_t watch_tries = 0;
    std::optional<Clock::time_point> changed;      // the last change seen, not listed yet
    std::once_flag worker;
    std::mutex lock;                               // everything below
    uint32_t revision = 0;                         // a load started before the pack was listed again is dropped
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    std::unordered_set<uint64_t> asked;
    std::unordered_map<uint64_t, std::optional<Image>> loaded;  // empty: the file did not load
    std::unordered_set<uint64_t> dumped;
    // mechassault-recomp patch (from Breakdown, j 2026-12-17): AI textures (F1 > Textures). A known texture's key
    // (KnownForAi) becomes the AI key (AiKey), drawn from textures\ai\<2x|4x>\<key>.dds once that is made (on the AI
    // thread) or loaded
    fs::path ai_dir;
    std::unordered_set<uint64_t> ai_files;  // the AI keys with a file in ai_dir, listed on the worker
    std::unordered_set<uint64_t> ai_keep;   // bytes keys left as the console's (kAiKeepOriginal, keep-original.txt)
    bool ai_listed = false;                 // ai_files and ai_keep are this scale's: no AI key before that
    uint32_t ai_list = 0;                   // the listing asked for last; an older one's result is dropped
    std::unordered_set<uint64_t> ai_keys;   // every AI key Key handed out since the setting was latched
    std::unordered_map<uint64_t, uint64_t> ai_from;  // an AI key's console texture key, which Dump names it by
    std::unordered_map<uint64_t, Image> ai_src;  // the console's image (RGBA8) of an AI key with no file yet
    std::deque<std::function<void()>> ai_jobs;
    std::condition_variable ai_wake;
    std::once_flag ai_worker;
    bool ai_failed = false;
};

Pack g;

// Worker

void Work() {
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock l(g.lock);
            g.wake.wait(l, [] { return !g.jobs.empty(); });
            job = std::move(g.jobs.front());
            g.jobs.pop_front();
        }
        job();
    }
}

void Post(std::function<void()> job) {
    std::call_once(g.worker, [] { std::thread(Work).detach(); });
    {
        std::lock_guard l(g.lock);
        g.jobs.push_back(std::move(job));
    }
    g.wake.notify_one();
}

// mechassault-recomp patch (from Breakdown): the AI thread, upscales one texture at a time beside the pack's loading
void AiWork() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock l(g.lock);
            g.ai_wake.wait(l, [] { return !g.ai_jobs.empty(); });
            job = std::move(g.ai_jobs.front());
            g.ai_jobs.pop_front();
        }
        job();
    }
}

void PostAi(std::function<void()> job) {
    std::call_once(g.ai_worker, [] { std::thread(AiWork).detach(); });
    {
        std::lock_guard l(g.lock);
        g.ai_jobs.push_back(std::move(job));
    }
    g.ai_wake.notify_one();
}

// Formats

DXGI_FORMAT UploadFormat(Host h) {
    switch (h) {
        case Host::BGRA8: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case Host::BC1: return DXGI_FORMAT_BC1_UNORM;
        case Host::BC2: return DXGI_FORMAT_BC2_UNORM;
        case Host::BC3: return DXGI_FORMAT_BC3_UNORM;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

bool Uncompressed(DXGI_FORMAT f) { return f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM; }

struct LevelShape {
    uint32_t pitch;
    uint32_t rows;
};

// pitch 0: a format packs cannot use
LevelShape Shape(DXGI_FORMAT f, uint32_t w, uint32_t h) {
    uint32_t blocks_x = std::max(1u, (w + 3) / 4);
    uint32_t blocks_y = std::max(1u, (h + 3) / 4);
    switch (f) {
        case DXGI_FORMAT_BC1_UNORM: return {blocks_x * 8, blocks_y};
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC7_UNORM: return {blocks_x * 16, blocks_y};
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM: return {w * 4, h};
        default: return {0, 0};
    }
}

uint32_t FullChain(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    while ((std::max(w, h) >> n) > 0) n++;
    return n;
}

// Names

// the 16 hex digit part of a name such as 256x256_0123456789abcdef_DXT1, 0 without one
uint64_t KeyInName(const std::wstring& stem) {
    size_t start = 0;
    while (start < stem.size()) {
        size_t end = std::min(stem.find(L'_', start), stem.size());
        std::wstring part = stem.substr(start, end - start);
        if (part.size() == kKeyDigits && part.find_first_not_of(L"0123456789abcdefABCDEF") == std::wstring::npos) {
            return std::wcstoull(part.c_str(), nullptr, 16);
        }
        start = end + 1;
    }
    return 0;
}

std::string DumpName(uint64_t key, const TextureDesc& d, const char* extension) {
    char name[96];
    std::snprintf(name, sizeof(name), "%ux%u_%016llx_%s.%s", d.width, d.height, static_cast<unsigned long long>(key),
                  Format(d.format).name, extension);
    return name;
}

std::string Utf8(const fs::path& p) {
    std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// breakdown-recomp patch: the file's extension is ext (".dds"), any case, on either system
bool ExtIs(const fs::path& p, const char* ext) {
    std::string e = Utf8(p.extension());
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == ext;
}

// mechassault-recomp patch (2026-12-19): listed on the worker, as textures\ai is (ListAi): listing a folder can wait
// on the disk, once 52 s, and on the render thread the game froze that long. The list is taken in at the next Update
void ListPack(const fs::path& dir) {
    uint32_t list;
    {
        std::lock_guard l(g.lock);
        list = ++g.pack_list;
        g.pack_found.reset();
    }
    Post([dir, list] {
        auto t0 = Clock::now();
        std::unordered_map<uint64_t, fs::path> files;
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, ec);
        for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const fs::path& p = it->path();
            bool image = ExtIs(p, ".dds") || ExtIs(p, ".png");
            uint64_t key = image ? KeyInName(p.stem().wstring()) : 0;
            if (key) files.emplace(key, p);
        }
        LOGR("texture pack: %zu images in %s (listed in %.0f ms)", files.size(), Utf8(dir).c_str(),
             std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        std::lock_guard l(g.lock);
        if (list == g.pack_list) g.pack_found = std::move(files);
    });
}

// DDS files

constexpr uint32_t FourCC(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 |
           uint32_t(uint8_t(s[3])) << 24;
}

// "DDS " then DDS_HEADER, byte offsets from the file start; DDS_HEADER_DXT10 follows when the FourCC is DX10
constexpr uint32_t kDdsMagic = FourCC("DDS ");
constexpr size_t kDdsSize = 4;
constexpr size_t kDdsFlags = 8;
constexpr size_t kDdsHeight = 12;
constexpr size_t kDdsWidth = 16;
constexpr size_t kDdsPitch = 20;
constexpr size_t kDdsMipCount = 28;
constexpr size_t kDdsPixelSize = 76;
constexpr size_t kDdsPixelFlags = 80;
constexpr size_t kDdsFourCC = 84;
constexpr size_t kDdsBitCount = 88;
constexpr size_t kDdsRedMask = 92;
constexpr size_t kDdsGreenMask = 96;
constexpr size_t kDdsBlueMask = 100;
constexpr size_t kDdsAlphaMask = 104;
constexpr size_t kDdsCaps = 108;
constexpr size_t kDdsHeaderBytes = 128;
constexpr size_t kDx10Format = 128;
constexpr size_t kDx10HeaderBytes = 148;

// DDS_HEADER field values
constexpr uint32_t kDdsHeaderSize = 124;
constexpr uint32_t kDdsPixelFormatSize = 32;
constexpr uint32_t kDdsdRequired = 0x1007;  // caps, height, width, pixel format
constexpr uint32_t kDdsdPitch = 0x8;
constexpr uint32_t kDdsdMipCount = 0x20000;
constexpr uint32_t kDdsdLinearSize = 0x80000;
constexpr uint32_t kDdpfAlphaPixels = 0x1;
constexpr uint32_t kDdpfFourCC = 0x4;
constexpr uint32_t kDdpfRgb = 0x40;
constexpr uint32_t kCapsComplex = 0x8;
constexpr uint32_t kCapsTexture = 0x1000;
constexpr uint32_t kCapsMipmap = 0x400000;
constexpr uint32_t kRedOfBgra = 0x00FF0000;
constexpr uint32_t kGreenMask = 0x0000FF00;
constexpr uint32_t kBlueOfBgra = 0x000000FF;
constexpr uint32_t kRedOfRgba = 0x000000FF;
constexpr uint32_t kAlphaMask = 0xFF000000;

uint32_t Read32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v;
    std::memcpy(&v, &b[at], 4);
    return v;
}

void Write32(std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); }

// data: where level 0 starts
DXGI_FORMAT DdsFormat(const std::vector<uint8_t>& f, size_t& data) {
    data = kDdsHeaderBytes;
    uint32_t flags = Read32(f, kDdsPixelFlags);
    uint32_t cc = Read32(f, kDdsFourCC);
    if (flags & kDdpfFourCC) {
        if (cc == FourCC("DXT1")) return DXGI_FORMAT_BC1_UNORM;
        if (cc == FourCC("DXT3")) return DXGI_FORMAT_BC2_UNORM;
        if (cc == FourCC("DXT5")) return DXGI_FORMAT_BC3_UNORM;
        if (cc != FourCC("DX10") || f.size() < kDx10HeaderBytes) return DXGI_FORMAT_UNKNOWN;
        data = kDx10HeaderBytes;
        auto dx10 = DXGI_FORMAT(Read32(f, kDx10Format));
        return Shape(dx10, 1, 1).pitch ? dx10 : DXGI_FORMAT_UNKNOWN;
    }
    if (!(flags & kDdpfRgb) || Read32(f, kDdsBitCount) != 32) return DXGI_FORMAT_UNKNOWN;
    uint32_t red = Read32(f, kDdsRedMask);
    if (red == kRedOfBgra) return DXGI_FORMAT_B8G8R8A8_UNORM;
    return red == kRedOfRgba ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_UNKNOWN;
}

// X8R8G8B8 and the like: alpha bytes left undefined
void MakeOpaque(Image& img) {
    for (Level& l : img.levels) {
        for (size_t i = 3; i < l.px.size(); i += 4) l.px[i] = 0xFF;
    }
}

bool ReadDds(const fs::path& path, Image& img) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> f{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (f.size() < kDdsHeaderBytes || Read32(f, 0) != kDdsMagic) return false;
    size_t at = 0;
    img.format = DdsFormat(f, at);
    img.width = Read32(f, kDdsWidth);
    img.height = Read32(f, kDdsHeight);
    if (img.format == DXGI_FORMAT_UNKNOWN || !img.width || !img.height) return false;
    if (img.width > kMaxSide || img.height > kMaxSide) return false;
    uint32_t mips = Read32(f, kDdsFlags) & kDdsdMipCount ? Read32(f, kDdsMipCount) : 1;
    uint32_t levels = std::clamp(mips, 1u, FullChain(img.width, img.height));
    for (uint32_t l = 0; l < levels; l++) {
        LevelShape s = Shape(img.format, std::max(img.width >> l, 1u), std::max(img.height >> l, 1u));
        size_t bytes = size_t(s.pitch) * s.rows;
        if (at + bytes > f.size()) break;  // short file: the levels it holds
        img.levels.push_back({std::vector<uint8_t>(f.begin() + at, f.begin() + at + bytes), s.pitch});
        at += bytes;
    }
    uint32_t flags = Read32(f, kDdsPixelFlags);
    if (!(flags & kDdpfFourCC) && !(flags & kDdpfAlphaPixels)) MakeOpaque(img);
    return !img.levels.empty();
}

std::vector<uint8_t> DdsHeader(const Image& img) {
    std::vector<uint8_t> h(kDdsHeaderBytes);
    bool bc = !Uncompressed(img.format);
    uint32_t levels = uint32_t(img.levels.size());
    const Level& top = img.levels[0];
    Write32(h, 0, kDdsMagic);
    Write32(h, kDdsSize, kDdsHeaderSize);
    Write32(h, kDdsFlags, kDdsdRequired | kDdsdMipCount | (bc ? kDdsdLinearSize : kDdsdPitch));
    Write32(h, kDdsHeight, img.height);
    Write32(h, kDdsWidth, img.width);
    Write32(h, kDdsPitch, bc ? uint32_t(top.px.size()) : top.pitch);
    Write32(h, kDdsMipCount, levels);
    Write32(h, kDdsPixelSize, kDdsPixelFormatSize);
    Write32(h, kDdsCaps, kCapsTexture | (levels > 1 ? kCapsComplex | kCapsMipmap : 0));
    if (bc) {
        uint32_t cc = FourCC("DXT1");
        if (img.format == DXGI_FORMAT_BC2_UNORM) cc = FourCC("DXT3");
        if (img.format == DXGI_FORMAT_BC3_UNORM) cc = FourCC("DXT5");
        Write32(h, kDdsPixelFlags, kDdpfFourCC);
        Write32(h, kDdsFourCC, cc);
        return h;
    }
    Write32(h, kDdsPixelFlags, kDdpfRgb | kDdpfAlphaPixels);
    Write32(h, kDdsBitCount, 32);
    Write32(h, kDdsRedMask, kRedOfBgra);
    Write32(h, kDdsGreenMask, kGreenMask);
    Write32(h, kDdsBlueMask, kBlueOfBgra);
    Write32(h, kDdsAlphaMask, kAlphaMask);
    return h;
}

void WriteDds(const fs::path& path, const Image& img) {
    std::error_code ec;
    if (fs::exists(path, ec)) return;
    std::ofstream out(path, std::ios::binary);
    std::vector<uint8_t> header = DdsHeader(img);
    out.write(reinterpret_cast<const char*>(header.data()), std::streamsize(header.size()));
    for (const Level& l : img.levels) {
        out.write(reinterpret_cast<const char*>(l.px.data()), std::streamsize(l.px.size()));
    }
    if (!out) LOGE("texture dump: %s not written", Utf8(path).c_str());
}

#ifndef _WIN32
// breakdown-recomp patch (native Linux build): PNG files through SDL (level 0 as BGRA; a block compressed texture is
// dumped as DDS only)
void WritePng(const fs::path& path, const Image& img) {
    std::error_code ec;
    if (fs::exists(path, ec)) return;
    if (!Uncompressed(img.format)) {
        static bool told = false;
        if (!told) LOGI("texture dump: block compressed textures are dumped as DDS only on Linux");
        told = true;
        return;
    }
    const Level& top = img.levels[0];
    SDL_PixelFormat f = img.format == DXGI_FORMAT_B8G8R8A8_UNORM ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_ABGR8888;
    SDL_Surface* surface = SDL_CreateSurfaceFrom(int(img.width), int(img.height), f, const_cast<uint8_t*>(top.px.data()),
                                                 int(top.pitch));
    if (!surface || !SDL_SavePNG(surface, Utf8(path).c_str()))
        LOGE("texture dump: %s not written (%s)", Utf8(path).c_str(), SDL_GetError());
    if (surface) SDL_DestroySurface(surface);
}

bool ReadPng(const fs::path& path, Image& img) {
    SDL_Surface* loaded = SDL_LoadPNG(Utf8(path).c_str());
    if (!loaded) return false;
    SDL_Surface* bgra = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(loaded);
    if (!bgra) return false;
    uint32_t w = uint32_t(bgra->w), h = uint32_t(bgra->h);
    bool ok = w && h && w <= kMaxSide && h <= kMaxSide;
    if (ok) {
        Level top{std::vector<uint8_t>(size_t(w) * h * 4), w * 4};
        for (uint32_t y = 0; y < h; y++)
            std::memcpy(top.px.data() + size_t(y) * top.pitch, static_cast<const uint8_t*>(bgra->pixels) + size_t(y) * bgra->pitch,
                        top.pitch);
        img.format = DXGI_FORMAT_B8G8R8A8_UNORM;
        img.width = w;
        img.height = h;
        img.levels.push_back(std::move(top));
    }
    SDL_DestroySurface(bgra);
    return ok;
}
#else
// PNG and other WIC files

IWICImagingFactory* Wic() {
    static ComPtr<IWICImagingFactory> wic;  // the worker's
    if (!wic) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    return wic.Get();
}

// level 0 as BGRA: WIC's DDS decoder unpacks the BC formats
HRESULT LevelZeroBitmap(IWICImagingFactory* wic, const Image& img, std::vector<uint8_t>& dds,
                        ComPtr<IWICBitmapSource>& out) {
    const Level& top = img.levels[0];
    if (Uncompressed(img.format)) {
        ComPtr<IWICBitmap> bitmap;
        HRESULT hr = wic->CreateBitmapFromMemory(img.width, img.height, GUID_WICPixelFormat32bppBGRA, top.pitch,
                                                 UINT(top.px.size()), const_cast<BYTE*>(top.px.data()), &bitmap);
        out = bitmap;
        return hr;
    }
    Image first{img.format, img.width, img.height, {top}};
    dds = DdsHeader(first);
    dds.insert(dds.end(), top.px.begin(), top.px.end());
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    HRESULT hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromMemory(dds.data(), DWORD(dds.size()));
    if (SUCCEEDED(hr)) {
        hr = wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    }
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, frame.Get(), &out);
    return hr;
}

void WritePng(const fs::path& path, const Image& img) {
    std::error_code ec;
    if (fs::exists(path, ec)) return;
    IWICImagingFactory* wic = Wic();
    std::vector<uint8_t> dds;  // the source reads it until the frame is written
    ComPtr<IWICBitmapSource> bgra;
    ComPtr<IWICStream> file;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    HRESULT hr = wic ? LevelZeroBitmap(wic, img, dds, bgra) : E_FAIL;
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&file);
    if (SUCCEEDED(hr)) hr = file->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(file.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(img.width, img.height);
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
    if (SUCCEEDED(hr)) hr = frame->WriteSource(bgra.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (FAILED(hr)) LOGE("texture dump: %s not written (0x%08lx)", Utf8(path).c_str(), static_cast<unsigned long>(hr));
}

bool ReadPng(const fs::path& path, Image& img) {
    IWICImagingFactory* wic = Wic();
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapSource> bgra;
    HRESULT hr = wic ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) {
        hr = wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                            &decoder);
    }
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, frame.Get(), &bgra);
    UINT w = 0;
    UINT h = 0;
    if (SUCCEEDED(hr)) hr = bgra->GetSize(&w, &h);
    if (FAILED(hr) || !w || !h || w > kMaxSide || h > kMaxSide) return false;
    Level top{std::vector<uint8_t>(size_t(w) * h * 4), w * 4};
    if (FAILED(bgra->CopyPixels(nullptr, top.pitch, UINT(top.px.size()), top.px.data()))) return false;
    img.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    img.width = w;
    img.height = h;
    img.levels.push_back(std::move(top));
    return true;
}
#endif

// Mipmaps

// one 2x2 box of src, its far row and column clamped to the level's edge
void AverageBox(const Level& src, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint8_t* out) {
    const uint8_t* row0 = &src.px[size_t(y * 2) * src.pitch];
    const uint8_t* row1 = &src.px[size_t(std::min(y * 2 + 1, h - 1)) * src.pitch];
    uint32_t x0 = x * 2 * 4;
    uint32_t x1 = std::min(x * 2 + 1, w - 1) * 4;
    for (uint32_t c = 0; c < 4; c++) {
        uint32_t sum = row0[x0 + c] + row0[x1 + c] + row1[x0 + c] + row1[x1 + c];
        out[c] = uint8_t((sum + 2) / 4);
    }
}

// a level with only level 0 gets a box filtered chain, so a bigger image does not shimmer at a distance
void AddMipmaps(Image& img) {
    if (img.levels.size() > 1 || !Uncompressed(img.format)) return;
    uint32_t w = img.width;
    uint32_t h = img.height;
    while (w > 1 || h > 1) {
        uint32_t half_w = std::max(w / 2, 1u);
        uint32_t half_h = std::max(h / 2, 1u);
        Level next{std::vector<uint8_t>(size_t(half_w) * half_h * 4), half_w * 4};
        for (uint32_t y = 0; y < half_h; y++) {
            uint8_t* row = &next.px[size_t(y) * next.pitch];
            for (uint32_t x = 0; x < half_w; x++) AverageBox(img.levels.back(), w, h, x, y, row + x * 4);
        }
        img.levels.push_back(std::move(next));
        w = half_w;
        h = half_h;
    }
}

// Loading

void Load(uint64_t key, const fs::path& path, uint32_t revision) {
    Image img;
    bool dds = ExtIs(path, ".dds");
    bool ok = dds ? ReadDds(path, img) : ReadPng(path, img);
    // a BC texture's top level is whole blocks
    if (ok && !Uncompressed(img.format) && ((img.width | img.height) & 3)) ok = false;
    if (ok) {
        AddMipmaps(img);
    } else {
        LOGE("texture pack: %s did not load", Utf8(path).c_str());
    }
    std::lock_guard l(g.lock);
    if (revision != g.revision) return;
    if (ok) {
        g.loaded[key] = std::move(img);
    } else {
        g.loaded[key] = std::nullopt;
    }
}

Image Decode(const TextureDesc& d, const uint8_t* guest, const uint32_t* palette) {
    Image img;
    img.format = UploadFormat(Format(d.format).host);
    img.width = d.width;
    img.height = d.height;
    img.levels.resize(d.levels);
    for (uint32_t l = 0; l < d.levels; l++) {
        Level& level = img.levels[l];
        DecodeLevel(d, l, 0, guest, palette, level.px, level.pitch);
    }
    return img;
}

// mechassault-recomp patch (from Breakdown's, j 2026-12-17): AI textures

// the game's own textures, by their level 0 bytes without the palette (the key's first part), sorted: only these
// are upscaled. Made from the game files by tools/ai_textures/ai_textures_scan.py (1,955 textures, 219 of them linear)
constexpr uint64_t kAiKnown[] = {
#include "gpu/ai_textures.inc"
};
// textures to leave as the console's. j reviewed every texture (2026-12-17) and chose to keep none, fonts and HUD
// included: players who prefer the originals turn AI textures off. Players can still list their own in
// textures\ai\keep-original.txt, one key in hex a line. A key is the texture's bytes key or, for a P8 texture, the
// key with its palette (its dump's name).
constexpr uint64_t kAiKeepOriginal[] = {
    0,  // none
};
constexpr uint32_t kAiMinSide = 32;

// key: with a P8 texture's palette (the name its dump has), which the list may give instead of the bytes key
bool KnownForAi(const TextureDesc& d, uint64_t bytes, uint64_t key) {
    if (d.width < kAiMinSide || d.height < kAiMinSide) return false;
    // XBE_AI_ANY=1 (development, before the list is made): every texture of the size, render targets aside
    static const bool any = std::getenv("XBE_AI_ANY") != nullptr;
    if (!any && !std::binary_search(std::begin(kAiKnown), std::end(kAiKnown), bytes)) return false;
    std::lock_guard l(g.lock);
    return g.ai_listed && !g.ai_keep.count(bytes) && !g.ai_keep.count(key);
}

// the key a known texture's AI image goes by: its own key (palette and all) and the scale
uint64_t AiKey(uint64_t key) {
    // "AIT3": black kept black (2: grain added; older caches are not reused)
    uint32_t tag[] = {0x41495433u, g.set.ai};
    uint64_t k = Hash(tag, sizeof(tag), key);
    return k ? k : 2;
}

fs::path AiPath(uint64_t key) {
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.dds", static_cast<unsigned long long>(key));
    return g.ai_dir / name;
}

uint32_t Rgb565(uint16_t c, int shift, int bits) {
    uint32_t v = (c >> shift) & ((1u << bits) - 1);
    return bits == 5 ? (v << 3 | v >> 2) : (v << 2 | v >> 4);
}

// one BC1 colour block into a 4x4 RGBA8 tile; three colour mode only for BC1 itself
void ColourBlock(const uint8_t* b, bool bc1, uint8_t out[16][4]) {
    uint16_t c0 = uint16_t(b[0] | b[1] << 8), c1 = uint16_t(b[2] | b[3] << 8);
    uint32_t pal[4][4];
    for (int i = 0; i < 2; i++) {
        uint16_t c = i ? c1 : c0;
        pal[i][0] = Rgb565(c, 11, 5), pal[i][1] = Rgb565(c, 5, 6), pal[i][2] = Rgb565(c, 0, 5), pal[i][3] = 255;
    }
    for (int k = 0; k < 3; k++) {
        if (!bc1 || c0 > c1) {
            pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3;
            pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3;
        } else {
            pal[2][k] = (pal[0][k] + pal[1][k]) / 2;
            pal[3][k] = 0;
        }
    }
    pal[2][3] = 255;
    pal[3][3] = bc1 && c0 <= c1 ? 0 : 255;
    uint32_t bits = uint32_t(b[4] | b[5] << 8 | b[6] << 16 | uint32_t(b[7]) << 24);
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 4; k++) out[i][k] = uint8_t(pal[(bits >> (2 * i)) & 3][k]);
}

// BC3's alpha block over a tile's alpha
void AlphaBlock(const uint8_t* b, uint8_t out[16][4]) {
    uint32_t a[8] = {b[0], b[1]};
    for (int i = 2; i < 8; i++) {
        if (a[0] > a[1]) a[i] = ((8 - i) * a[0] + (i - 1) * a[1]) / 7;
        else if (i < 6) a[i] = ((6 - i) * a[0] + (i - 1) * a[1]) / 5;
        else a[i] = i == 6 ? 0 : 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= uint64_t(b[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) out[i][3] = uint8_t(a[(bits >> (3 * i)) & 7]);
}

// level 0 of a texture as RGBA8, tightly packed (format R8G8B8A8); width 0 when its format is not one handled
Image DecodeRgba(const TextureDesc& d, const uint8_t* guest, const uint32_t* palette) {
    TextureDesc top = d;
    top.levels = 1;
    Image src = Decode(top, guest, palette), out;
    if (src.levels.empty()) return out;
    const Level& l = src.levels[0];
    uint32_t w = d.width, h = d.height;
    std::vector<uint8_t> px(size_t(w) * h * 4);
    if (src.format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t* p = &l.px[size_t(y) * l.pitch + x * 4];
                uint8_t* o = &px[(size_t(y) * w + x) * 4];
                o[0] = p[2], o[1] = p[1], o[2] = p[0], o[3] = p[3];
            }
    } else if (src.format == DXGI_FORMAT_BC1_UNORM || src.format == DXGI_FORMAT_BC2_UNORM ||
               src.format == DXGI_FORMAT_BC3_UNORM) {
        uint32_t step = src.format == DXGI_FORMAT_BC1_UNORM ? 8 : 16;
        for (uint32_t by = 0; by < (h + 3) / 4; by++)
            for (uint32_t bx = 0; bx < (w + 3) / 4; bx++) {
                const uint8_t* b = &l.px[size_t(by) * l.pitch + bx * step];
                uint8_t tile[16][4];
                if (src.format == DXGI_FORMAT_BC1_UNORM) {
                    ColourBlock(b, true, tile);
                } else {
                    ColourBlock(b + 8, false, tile);
                    if (src.format == DXGI_FORMAT_BC3_UNORM) AlphaBlock(b, tile);
                    else
                        for (int i = 0; i < 16; i++) tile[i][3] = uint8_t(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
                }
                for (uint32_t i = 0; i < 16; i++) {
                    uint32_t x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x < w && y < h) std::memcpy(&px[(size_t(y) * w + x) * 4], tile[i], 4);
                }
            }
    } else {
        return out;
    }
    out.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    out.width = w;
    out.height = h;
    out.levels.push_back({std::move(px), w * 4});
    return out;
}

// half each way, a box of four
std::vector<uint8_t> HalveRgba(const std::vector<uint8_t>& px, uint32_t w, uint32_t h) {
    uint32_t hw = std::max(w / 2, 1u), hh = std::max(h / 2, 1u);
    std::vector<uint8_t> out(size_t(hw) * hh * 4);
    for (uint32_t y = 0; y < hh; y++)
        for (uint32_t x = 0; x < hw; x++)
            for (uint32_t c = 0; c < 4; c++) {
                uint32_t x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                uint32_t y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                uint32_t sum = px[(size_t(y0) * w + x0) * 4 + c] + px[(size_t(y0) * w + x1) * 4 + c] +
                               px[(size_t(y1) * w + x0) * 4 + c] + px[(size_t(y1) * w + x1) * 4 + c];
                out[(size_t(y) * hw + x) * 4 + c] = uint8_t((sum + 2) / 4);
            }
    return out;
}

// RGBA8 into BC1 (opaque) or BC3 blocks, edge blocks filled with their last row and column
Level CompressRgba(const std::vector<uint8_t>& px, uint32_t w, uint32_t h, bool alpha) {
    uint32_t bw = std::max(1u, (w + 3) / 4), bh = std::max(1u, (h + 3) / 4), step = alpha ? 16 : 8;
    Level l{std::vector<uint8_t>(size_t(bw) * bh * step), bw * step};
    for (uint32_t by = 0; by < bh; by++)
        for (uint32_t bx = 0; bx < bw; bx++) {
            uint8_t tile[64];
            for (uint32_t i = 0; i < 16; i++) {
                uint32_t x = std::min(bx * 4 + i % 4, w - 1), y = std::min(by * 4 + i / 4, h - 1);
                std::memcpy(&tile[i * 4], &px[(size_t(y) * w + x) * 4], 4);
            }
            stb_compress_dxt_block(&l.px[size_t(by) * l.pitch + bx * step], tile, alpha ? 1 : 0, STB_DXT_HIGHQUAL);
        }
    return l;
}

// RGB of the console's image (sw x sh) at w x h, Catmull-Rom, edges clamped
std::vector<float> ResizeRgbCubic(const uint8_t* src, uint32_t sw, uint32_t sh, uint32_t w, uint32_t h) {
    auto taps = [](uint32_t n, uint32_t sn, std::vector<int>& idx, std::vector<float>& wt) {
        idx.resize(size_t(n) * 4), wt.resize(size_t(n) * 4);
        for (uint32_t i = 0; i < n; i++) {
            float f = (i + 0.5f) * sn / n - 0.5f, b = std::floor(f), t = f - b;
            float k[4] = {((-0.5f * t + 1.0f) * t - 0.5f) * t, (1.5f * t - 2.5f) * t * t + 1.0f,
                          ((-1.5f * t + 2.0f) * t + 0.5f) * t, (0.5f * t - 0.5f) * t * t};
            for (int j = 0; j < 4; j++) {
                idx[i * 4 + j] = std::clamp(int(b) - 1 + j, 0, int(sn) - 1);
                wt[i * 4 + j] = k[j];
            }
        }
    };
    std::vector<int> xi, yi;
    std::vector<float> xw, yw;
    taps(w, sw, xi, xw);
    taps(h, sh, yi, yw);
    std::vector<float> row(size_t(w) * sh * 3), out(size_t(w) * h * 3);
    for (uint32_t y = 0; y < sh; y++)
        for (uint32_t x = 0; x < w; x++)
            for (uint32_t c = 0; c < 3; c++) {
                float v = 0;
                for (int j = 0; j < 4; j++) v += xw[x * 4 + j] * src[(size_t(y) * sw + xi[x * 4 + j]) * 4 + c];
                row[(size_t(y) * w + x) * 3 + c] = v;
            }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            for (uint32_t c = 0; c < 3; c++) {
                float v = 0;
                for (int j = 0; j < 4; j++) v += yw[y * 4 + j] * row[(size_t(yi[y * 4 + j]) * w + x) * 3 + c];
                out[(size_t(y) * w + x) * 3 + c] = v;
            }
    return out;
}

// the AI smooths away the console's fine grain: the original's fine detail (its cubic upscale less a blur of it)
// is added back, softened where it is strong so hard edges and bold patterns do not get harsh
void AddGrain(std::vector<uint8_t>& px, uint32_t w, uint32_t h, const uint8_t* src, uint32_t sw, uint32_t sh) {
    std::vector<float> up = ResizeRgbCubic(src, sw, sh, w, h), tmp(up.size()), blur(up.size());
    float sigma = float(w) / sw;  // 2 pixels at 2x, 4 at 4x
    int r = int(std::ceil(sigma * 3));
    std::vector<float> k(size_t(r) * 2 + 1);
    float sum = 0;
    for (int i = -r; i <= r; i++) sum += k[i + r] = std::exp(-0.5f * i * i / (sigma * sigma));
    for (float& v : k) v /= sum;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            for (uint32_t c = 0; c < 3; c++) {
                float v = 0;
                for (int i = -r; i <= r; i++)
                    v += k[i + r] * up[(size_t(y) * w + std::clamp(int(x) + i, 0, int(w) - 1)) * 3 + c];
                tmp[(size_t(y) * w + x) * 3 + c] = v;
            }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            for (uint32_t c = 0; c < 3; c++) {
                float v = 0;
                for (int i = -r; i <= r; i++)
                    v += k[i + r] * tmp[(size_t(std::clamp(int(y) + i, 0, int(h) - 1)) * w + x) * 3 + c];
                blur[(size_t(y) * w + x) * 3 + c] = v;
            }
    constexpr float kStrength = 0.7f, kSoft = 24.0f;
    for (size_t i = 0, n = size_t(w) * h; i < n; i++)
        for (uint32_t c = 0; c < 3; c++) {
            float g = up[i * 3 + c] - blur[i * 3 + c];
            g *= kStrength * kSoft / (kSoft + std::fabs(g));
            px[i * 4 + c] = uint8_t(std::clamp(px[i * 4 + c] + g + 0.5f, 0.0f, 255.0f));
        }
}

// mechassault-recomp patch (j, 2026-12-30): the AI and the grain lift the console's black and near black a little (3 to
// 12 of 255) and leave it hazy. The game's glows, flashes and sparks are added onto the picture, black adding nothing,
// so every one of them drew as a faint square, and the autocannon's quick flashes piled up into plain squares. Where
// the console's image is dark all around (the texel and its neighbours), the upscaled image is the console's own,
// stretched, so black stays black; it fades back to the AI's between kDark and kLit
void KeepDark(std::vector<uint8_t>& px, uint32_t w, uint32_t h, const uint8_t* src, uint32_t sw, uint32_t sh) {
    constexpr float kDark = 4.0f, kLit = 24.0f;
    std::vector<float> up = ResizeRgbCubic(src, sw, sh, w, h), lit(size_t(sw) * sh);
    for (uint32_t y = 0; y < sh; y++)
        for (uint32_t x = 0; x < sw; x++) {
            int m = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    const uint8_t* p = &src[(size_t(std::clamp(int(y) + dy, 0, int(sh) - 1)) * sw +
                                             std::clamp(int(x) + dx, 0, int(sw) - 1)) * 4];
                    m = std::max({m, int(p[0]), int(p[1]), int(p[2])});
                }
            lit[size_t(y) * sw + x] = std::clamp((m - kDark) / (kLit - kDark), 0.0f, 1.0f);
        }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            float t = lit[size_t(y * sh / h) * sw + x * sw / w];
            if (t >= 1) continue;
            size_t i = size_t(y) * w + x;
            for (uint32_t c = 0; c < 3; c++) {
                float v = up[i * 3 + c] + (px[i * 4 + c] - up[i * 3 + c]) * t;
                px[i * 4 + c] = uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f));
            }
        }
}

// on the AI thread: the console's image upscaled (scale 2 or 4), block compressed with its whole mip chain, saved to
// path, then handed to Take
void MakeAiImage(uint64_t key, Image src, uint32_t scale, fs::path path, uint32_t revision) {
    const Level& top = src.levels[0];
    std::vector<uint8_t> px;
    bool ok = ai::Upscale4x(top.px.data(), src.width, src.height, px);
    std::optional<Image> made;
    if (ok) {
        uint32_t w = src.width * 4, h = src.height * 4;
        if (scale == 2) px = HalveRgba(px, w, h), w /= 2, h /= 2;
        AddGrain(px, w, h, top.px.data(), src.width, src.height);
        KeepDark(px, w, h, top.px.data(), src.width, src.height);
        bool alpha = false;
        for (size_t i = 3; i < px.size() && !alpha; i += 4) alpha = px[i] != 255;
        // mechassault-recomp patch: a block compressed texture's size must be a multiple of 4; the linear pictures
        // that are not (a 571x223 logo at 2x, 35x35 icons) stay uncompressed, as BGRA, the order the .dds holds
        bool bc = w % 4 == 0 && h % 4 == 0;
        Image img;
        img.format = !bc ? DXGI_FORMAT_B8G8R8A8_UNORM : alpha ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_BC1_UNORM;
        img.width = w;
        img.height = h;
        auto bgra = [](std::vector<uint8_t> v) {
            for (size_t i = 0; i + 3 < v.size(); i += 4) std::swap(v[i], v[i + 2]);
            return v;
        };
        for (;;) {
            img.levels.push_back(bc ? CompressRgba(px, w, h, alpha) : Level{bgra(px), w * 4});
            if (w == 1 && h == 1) break;
            px = HalveRgba(px, w, h);
            w = std::max(w / 2, 1u), h = std::max(h / 2, 1u);
        }
        // a file part written (the game closed) would load as a broken image: written aside, then named
        fs::path part = path;
        part += ".part";
        std::error_code ec;
        fs::remove(part, ec);
        WriteDds(part, img);
        fs::rename(part, path, ec);
        made = std::move(img);
    }
    std::lock_guard l(g.lock);
    if (!ok && !g.ai_failed) {
        g.ai_failed = true;
        LOGE("ai textures: the upscaler did not run; textures stay the console's");
    }
    if (revision != g.revision) return;
    g.loaded[key] = std::move(made);  // the renderer asks each draw while it loads
}

// textures\ai\<scale>x: the files made before, and the keys players asked to keep
// mechassault-recomp patch (j, 2026-12-19): textures\ai\<scale>x is listed on the worker, never on the render thread.
// Listing a folder (and making it) can wait on the disk: once 52 s on a live switch to AI 2x, and the game froze that
// long; 3.4 s has been seen on the worker since. The console's textures show until the list is in, then every
// texture asks for its AI image again (Invalidate)
void ListAi(const fs::path& root) {
    uint32_t list;
    {
        std::lock_guard l(g.lock);
        g.ai_files.clear();
        g.ai_keep.clear();
        g.ai_listed = false;
        list = ++g.ai_list;
    }
    if (!g.set.ai) return;
    g.ai_dir = root / "ai" / (g.set.ai == 4 ? "4x" : "2x");
    Post([root, dir = g.ai_dir, scale = g.set.ai, list] {
        auto t0 = Clock::now();
        std::error_code ec;
        fs::create_directories(dir, ec);
        std::unordered_set<uint64_t> files;
        for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const fs::path& p = it->path();
            if (!ExtIs(p, ".dds")) continue;
            if (uint64_t key = KeyInName(p.stem().wstring())) files.insert(key);
        }
        std::unordered_set<uint64_t> keep(std::begin(kAiKeepOriginal), std::end(kAiKeepOriginal));
        keep.erase(0);  // the list's placeholder, no key
        std::ifstream in(root / "ai" / "keep-original.txt");
        for (std::string line; std::getline(in, line);) {
            uint64_t k = std::strtoull(line.c_str(), nullptr, 16);
            if (k) keep.insert(k);
        }
        LOGR("ai textures: %ux, %zu made before in %s, %zu kept original (listed in %.0f ms)", scale, files.size(),
             Utf8(dir).c_str(), keep.size(), std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        {
            std::lock_guard l(g.lock);
            if (list != g.ai_list) return;  // the scale changed again meanwhile
            g.ai_files = std::move(files);
            g.ai_keep = std::move(keep);
            g.ai_listed = true;
        }
        Invalidate();
    });
}

// the settings into g.set; false when none changed
bool LatchSettings() {
    const app::Settings& s = app::Get();
    Latched now{s.custom_textures, s.dump_textures, s.texture_dump_format,
                s.ai_textures == 2 || s.ai_textures == 4 ? s.ai_textures : 0u, s.custom_textures ? s.texture_pack : ""};
    if (now == g.set) return false;
    bool ai_changed = now.ai != g.set.ai;
    // mechassault-recomp patch (from Breakdown): pack images already on the GPU go when packs are turned on or off or another is picked
    // (the same texture has the same name in every pack)
    if (now.replacing != g.set.replacing || now.pack != g.set.pack) Invalidate();
    g.set = now;
    fs::path root = app::Paths().textures;  // breakdown-recomp patch: Paths()
    // mechassault-recomp patch (from Breakdown) (j, 2026-12-10): one pack's folder, or all of textures\replacement
    fs::path pack_dir = root / "replacement";
    if (!now.pack.empty()) pack_dir /= fs::path(std::u8string(now.pack.begin(), now.pack.end()));
    if (pack_dir != g.pack_dir) {
        g.pack_dir = pack_dir;
        // the old folder's watch goes; the new one is watched (and listed) at the next Update, at once
#ifdef _WIN32
        if (g.watch != INVALID_HANDLE_VALUE) FindCloseChangeNotification(g.watch);
        g.watch = INVALID_HANDLE_VALUE;
#else
        if (g.watch >= 0) close(g.watch);
        g.watch = -1;
#endif
        g.watch_tries = 0;
        g.changed.reset();
        g.files.clear();  // nothing from the old pack, also while the new folder is missing
        LOGR("texture pack: %s", now.pack.empty() ? "all of textures\\replacement" : now.pack.c_str());
        std::lock_guard l(g.lock);
        g.pack_list++;  // a listing of the old folder still on the worker is dropped
        g.pack_found.reset();
        g.revision++;
        g.asked.clear();
        g.loaded.clear();
    }
    if (ai_changed) {  // mechassault-recomp patch (from Breakdown): AI textures
        ListAi(root);
        std::lock_guard l(g.lock);
        g.ai_keys.clear();
        g.ai_from.clear();
        g.ai_src.clear();
        g.revision++;  // an image made for the old scale is dropped
        g.asked.clear();
        g.loaded.clear();
        Invalidate();  // the GPU copies of the old scale go
    }
    if (now.dumping) {
        g.dump_dir = root / "dumps";
        std::error_code ec;
        fs::create_directories(g.dump_dir, ec);
        fs::create_directories(root / "replacement", ec);  // ready for the edited images
        LOGR("texture dump: %s into %s", now.format == kDumpDds ? "DDS" : "PNG", Utf8(g.dump_dir).c_str());
    }
    // a texture dumped in the other format is dumped again
    std::lock_guard l(g.lock);
    g.dumped.clear();
    return true;
}

// the pack folder's change handle, tried again now and then while the folder is missing; once made the pack is
// listed at once
#ifndef _WIN32
// breakdown-recomp patch (native Linux build): an inotify on the pack folder's top level
void EnsureWatch() {
    if (g.watch >= 0 || g.watch_tries++ % kWatchRetry) return;
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return;
    uint32_t mask = IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF;
    if (inotify_add_watch(fd, g.pack_dir.c_str(), mask) < 0) {
        close(fd);
        return;
    }
    g.watch = fd;
    g.changed = Clock::time_point{};
}

void NoteFolderChange(Clock::time_point now) {
    if (g.watch < 0) return;
    alignas(inotify_event) char buf[4096];
    bool any = false, gone = false;
    for (ssize_t n; (n = read(g.watch, buf, sizeof buf)) > 0;) {
        any = true;
        for (char* p = buf; p < buf + n;) {
            auto* e = reinterpret_cast<inotify_event*>(p);
            if (e->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) gone = true;
            p += sizeof(inotify_event) + e->len;
        }
    }
    if (any) g.changed = now;
    if (gone) {  // the folder went away
        close(g.watch);
        g.watch = -1;
    }
}
#else
void EnsureWatch() {
    if (g.watch != INVALID_HANDLE_VALUE || g.watch_tries++ % kWatchRetry) return;
    g.watch = FindFirstChangeNotificationW(g.pack_dir.c_str(), TRUE, kPackChanges);
    if (g.watch != INVALID_HANDLE_VALUE) g.changed = Clock::time_point{};
}

void NoteFolderChange(Clock::time_point now) {
    if (g.watch == INVALID_HANDLE_VALUE || WaitForSingleObject(g.watch, 0) != WAIT_OBJECT_0) return;
    g.changed = now;
    if (FindNextChangeNotification(g.watch)) return;
    FindCloseChangeNotification(g.watch);  // the folder went away
    g.watch = INVALID_HANDLE_VALUE;
}
#endif

// lists the pack once its folder is watched, then again once its files changed and settled (on the worker); true
// when a listing came in
bool UpdatePackFiles() {
    Clock::time_point now = Clock::now();
    EnsureWatch();
    NoteFolderChange(now);
    if (g.changed && now - *g.changed >= kSettle) {
        g.changed.reset();
        ListPack(g.pack_dir);
    }
    std::lock_guard l(g.lock);
    if (!g.pack_found) return false;
    g.files = std::move(*g.pack_found);
    g.pack_found.reset();
    g.revision++;
    g.asked.clear();
    g.loaded.clear();
    return true;
}

}  // namespace

// mechassault-recomp patch: the game layer's images (SetProvider); a static, so it may be set before anything here
std::atomic<Provider>& ProviderSlot() {
    static std::atomic<Provider> slot{nullptr};
    return slot;
}
std::atomic<bool>& ProviderChanged() {
    static std::atomic<bool> changed{false};
    return changed;
}

void SetProvider(Provider p) {
    ProviderSlot() = p;
    ProviderChanged() = true;
}
void Invalidate() { ProviderChanged() = true; }

std::mutex& ProvidedLock() {
    static std::mutex m;
    return m;
}
std::unordered_set<uint64_t>& ProvidedKeys() {
    static std::unordered_set<uint64_t> keys;
    return keys;
}
bool IsProvided(uint64_t key) {
    std::lock_guard l(ProvidedLock());
    return ProvidedKeys().count(key) != 0;
}

bool Update() {
    Clock::time_point t0 = Clock::now();
    uint32_t ai_was = g.set.ai;
    bool changed = LatchSettings();
    // mechassault-recomp patch: how long the render thread spent on an AI textures switch (j asked, 2026-12-19)
    if (g.set.ai != ai_was)
        LOGR("ai textures: switched %ux -> %ux in %.1f ms", ai_was, g.set.ai,
             std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    bool reloaded = g.set.replacing && UpdatePackFiles();
    // the provider's answers changed: the images made from them go, as after the pack's files changed
    reloaded |= ProviderChanged().exchange(false);
    if (changed || reloaded) g.generation++;
    return reloaded;
}

uint32_t Generation() { return g.generation; }

// mechassault-recomp patch: and AI textures
bool Replacing() { return (g.set.replacing && !g.files.empty()) || ProviderSlot().load() || g.set.ai != 0; }

uint64_t Key(const TextureDesc& d, const FormatInfo& fi, const uint8_t* guest, const uint32_t* palette) {
    if (!Replacing() && !g.set.dumping) return 0;
    // cube maps, volumes and depth stay the console's
    if (d.cube || d.depth > 1 || UploadFormat(fi.host) == DXGI_FORMAT_UNKNOWN) return 0;
    // mechassault-recomp patch: XBE_KEYLOG=1 logs each texture's key once with its address and size, to find a
    // texture's key from a frame capture's address
    static const bool keylog = std::getenv("XBE_KEYLOG") != nullptr;
    // linear textures are mostly movie frames and the game's own copies, which packs and dumps leave alone. AI
    // textures take the ones the game loads from its files (loading screens, menu cards, the title art: j chose to
    // upscale those too, 2026-12-17), by the known list below
    if (d.linear && !g.set.ai && !keylog) return 0;
    uint32_t shape[] = {d.format, d.width, d.height};
    uint64_t key = Hash(guest, LevelSize(d, 0), Hash(shape, sizeof(shape)));
    uint64_t bytes = key;  // mechassault-recomp patch: the key without the palette (AI textures' list)
    if (palette) key = Hash(palette, kPaletteBytes, key);
    if (keylog) {
        static std::mutex m;
        static std::unordered_set<uint64_t> seen;
        std::lock_guard l(m);
        if (seen.insert(key).second)
            LOGR("texture key %016llx at %08X %ux%u format %02X bytes %016llx pitch %u", (unsigned long long)key,
                 d.data, d.width, d.height, d.format, (unsigned long long)(bytes ? bytes : 1),
                 d.linear ? d.pitch : 0);  // bytes: AI textures' list; pitch: linear ones
    }
    key = key ? key : 1;
    if (d.linear && !(g.set.ai && KnownForAi(d, bytes, key))) return 0;
    // mechassault-recomp patch (from Breakdown, j 2026-12-17): AI textures, for the game's own textures that neither
    // the game layer's images (the keyboard and mouse prompts, which win over AI as they do over packs) nor a pack
    // image replace
    if (g.set.ai && !(g.set.replacing && g.files.count(key)) && KnownForAi(d, bytes, key)) {
        if (Provider p = ProviderSlot().load()) {
            Image mine;
            if (p(key, mine)) return key;
        }
        uint64_t ai_key = AiKey(key);
        bool made;
        {
            std::lock_guard l(g.lock);
            if (g.ai_keys.count(ai_key)) return ai_key;
            made = g.ai_files.count(ai_key) != 0;
        }
        Image src = made ? Image{} : DecodeRgba(d, guest, palette);
        if (made || !src.levels.empty()) {
            std::lock_guard l(g.lock);
            g.ai_keys.insert(ai_key);
            g.ai_from[ai_key] = key;
            if (!src.levels.empty()) g.ai_src[ai_key] = std::move(src);
            return ai_key;
        }
    }
    return key;
}

void Dump(uint64_t key, const TextureDesc& d, const uint8_t* guest, const uint32_t* palette) {
    if (!key || !g.set.dumping || d.linear) return;  // linear: only AI textures key them, dumps stay as they were
    {
        std::lock_guard l(g.lock);
        // mechassault-recomp patch (from Breakdown): a texture drawn AI upscaled is dumped as the console's, by its own name
        if (auto it = g.ai_from.find(key); it != g.ai_from.end()) key = it->second;
        else if (g.ai_keys.count(key)) return;
        if (g.files.count(key)) return;
        if (!g.dumped.insert(key).second) return;
    }
    bool dds = g.set.format == kDumpDds;
    fs::path path = g.dump_dir / DumpName(key, d, dds ? "dds" : "png");
    Post([path, dds, img = Decode(d, guest, palette)] {
        if (dds) {
            WriteDds(path, img);
        } else {
            WritePng(path, img);
        }
    });
}

Lookup Take(uint64_t key, Image& out) {
    if (Provider p = ProviderSlot().load()) {
        bool made = p(key, out);
        std::lock_guard l(ProvidedLock());
        if (made) {
            ProvidedKeys().insert(key);
            return Lookup::Ready;
        }
        ProvidedKeys().erase(key);
    }
    // mechassault-recomp patch (from Breakdown): an AI key: its file, or made on the AI thread, the console's till then
    if (g.set.ai) {
        std::unique_lock l(g.lock);
        if (g.ai_keys.count(key)) {
            auto it = g.loaded.find(key);
            if (it != g.loaded.end()) {
                if (!it->second) return Lookup::None;
                out = std::move(*it->second);
                g.loaded.erase(it);
                return Lookup::Ready;
            }
            if (!g.asked.insert(key).second) return Lookup::Loading;
            uint32_t revision = g.revision;
            auto src = g.ai_src.find(key);
            if (src == g.ai_src.end()) {  // made before
                l.unlock();
                Post([key, path = AiPath(key), revision] { Load(key, path, revision); });
            } else {
                Image img = std::move(src->second);
                g.ai_src.erase(src);
                l.unlock();
                PostAi([key, img = std::move(img), scale = g.set.ai, path = AiPath(key), revision]() mutable {
                    MakeAiImage(key, std::move(img), scale, std::move(path), revision);
                });
            }
            return Lookup::Loading;
        }
    }
    auto file = g.files.find(key);
    if (!g.set.replacing || file == g.files.end()) return Lookup::None;
    uint32_t revision = 0;
    {
        std::lock_guard l(g.lock);
        auto it = g.loaded.find(key);
        if (it != g.loaded.end()) {
            if (!it->second) return Lookup::None;
            out = std::move(*it->second);
            g.loaded.erase(it);
            return Lookup::Ready;
        }
        if (!g.asked.insert(key).second) return Lookup::Loading;
        revision = g.revision;
    }
    Post([key, path = file->second, revision] { Load(key, path, revision); });
    return Lookup::Loading;
}

}  // namespace gpu::texturedumper
