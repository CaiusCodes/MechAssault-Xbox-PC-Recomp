// breakdown-recomp patch (native Linux build): D3DCompile and D3DCreateBlob for the renderer and ImGui's D3D12
// backend, the HLSL compiled by vkd3d-shader (hlsl_vkd3d.cpp), the bytes kept in a blob of our own
#include <d3dcompiler.h>

#include <atomic>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "platform/linux/hlsl_vkd3d.h"

namespace {

class Blob final : public ID3D10Blob {
public:
    explicit Blob(size_t size) : data_(size) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (IsEqualGUID(iid, __uuidof(IUnknown)) || IsEqualGUID(iid, __uuidof(ID3D10Blob))) {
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
    void* STDMETHODCALLTYPE GetBufferPointer() override { return data_.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return data_.size(); }

private:
    std::atomic<ULONG> refs_{1};
    std::vector<uint8_t> data_;
};

ID3DBlob* MakeBlob(const void* p, size_t size) {
    Blob* b = new (std::nothrow) Blob(size);
    if (b && size) std::memcpy(b->GetBufferPointer(), p, size);
    return b;
}

}  // namespace

HRESULT D3DCreateBlob(SIZE_T size, ID3DBlob** blob) {
    if (!blob) return E_POINTER;
    *blob = new (std::nothrow) Blob(size);
    return *blob ? S_OK : E_OUTOFMEMORY;
}

HRESULT D3DCompile(const void* src, SIZE_T size, const char* name, const D3D_SHADER_MACRO* defines, ID3DInclude*,
                   const char* entry, const char* target, UINT flags1, UINT, ID3DBlob** code, ID3DBlob** errors) {
    if (code) *code = nullptr;
    if (errors) *errors = nullptr;
    // macros are written ahead of the source (the runtime passes none today)
    std::string text;
    for (const D3D_SHADER_MACRO* d = defines; d && d->Name; d++)
        text += std::string("#define ") + d->Name + " " + (d->Definition ? d->Definition : "1") + "\n";
    const void* body = src;
    size_t body_size = size;
    if (!text.empty()) {
        text.append(static_cast<const char*>(src), size);
        body = text.data();
        body_size = text.size();
    }
    std::vector<uint8_t> out;
    std::string messages;
    bool ok = linuxhost::CompileHlsl(body, body_size, name, entry, target, flags1, out, messages);
    if (errors && !messages.empty()) *errors = MakeBlob(messages.c_str(), messages.size() + 1);
    if (!ok) return E_FAIL;
    if (code) *code = MakeBlob(out.data(), out.size());
    return S_OK;
}
