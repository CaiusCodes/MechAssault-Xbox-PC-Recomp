// breakdown-recomp patch (native Linux build): the part of WRL's ComPtr the runtime uses, over the COM interfaces
// vkd3d-proton's headers declare (IUnknown with QueryInterface, AddRef, Release)
#pragma once
#include <cstddef>
#include <memory>
#include <utility>

#include "windows.h"

namespace Microsoft {
namespace WRL {

template <class T>
class ComPtr {
public:
    using InterfaceType = T;
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    ComPtr(T* p) : p_(p) { AddRef(); }
    ComPtr(const ComPtr& o) : p_(o.p_) { AddRef(); }
    template <class U>
    ComPtr(const ComPtr<U>& o) : p_(o.Get()) { AddRef(); }
    ComPtr(ComPtr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    ~ComPtr() { Release(); }
    ComPtr& operator=(std::nullptr_t) {
        Release();
        return *this;
    }
    ComPtr& operator=(T* p) {
        if (p_ != p) {
            ComPtr(p).Swap(*this);
        }
        return *this;
    }
    ComPtr& operator=(const ComPtr& o) {
        if (p_ != o.p_) ComPtr(o).Swap(*this);
        return *this;
    }
    ComPtr& operator=(ComPtr&& o) noexcept {
        if (this != std::addressof(o)) {
            Release();
            p_ = o.p_;
            o.p_ = nullptr;
        }
        return *this;
    }
    void Swap(ComPtr& o) { std::swap(p_, o.p_); }
    T* Get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    T** GetAddressOf() { return &p_; }
    T* const* GetAddressOf() const { return &p_; }
    T** ReleaseAndGetAddressOf() {
        Release();
        return &p_;
    }
    // &ptr as WRL gives it: the address for an out parameter, the old pointer released
    T** operator&() { return ReleaseAndGetAddressOf(); }
    T* Detach() {
        T* p = p_;
        p_ = nullptr;
        return p;
    }
    void Attach(T* p) {
        Release();
        p_ = p;
    }
    void Reset() { Release(); }
    template <class U>
    HRESULT As(ComPtr<U>* out) const {
        if (!p_) return E_POINTER;
        return p_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out->ReleaseAndGetAddressOf()));
    }
    HRESULT CopyTo(T** out) const {
        AddRef();
        *out = p_;
        return S_OK;
    }

private:
    void AddRef() const {
        if (p_) p_->AddRef();
    }
    void Release() {
        if (T* p = p_) {
            p_ = nullptr;
            p->Release();
        }
    }
    T* p_ = nullptr;
};

template <class T, class U>
bool operator==(const ComPtr<T>& a, const ComPtr<U>& b) {
    return a.Get() == b.Get();
}
template <class T>
bool operator==(const ComPtr<T>& a, std::nullptr_t) {
    return a.Get() == nullptr;
}
template <class T>
bool operator!=(const ComPtr<T>& a, std::nullptr_t) {
    return a.Get() != nullptr;
}

}  // namespace WRL
}  // namespace Microsoft
