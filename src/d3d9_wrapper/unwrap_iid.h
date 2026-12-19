#pragma once

#include <unknwn.h>
#include <atomic>
#include <cstddef>

// {8E4A6F1C-3D2B-4B9E-9A71-5C8D2E1F0A93}
static constexpr GUID IID_IWrappedD3D9Object =
    { 0x8e4a6f1c, 0x3d2b, 0x4b9e, { 0x9a, 0x71, 0x5c, 0x8d, 0x2e, 0x1f, 0x0a, 0x93 } };

struct IWrappedD3D9Object : public IUnknown {
    virtual IUnknown* GetRealObject() const noexcept = 0;
    virtual IUnknown* GetSysMemObject() const noexcept { return GetRealObject(); }
    virtual void SyncToGpuIfDirty() noexcept {}
    virtual void MarkDirtyFromSysMem() noexcept {}
};

namespace bridge::detail {

enum class WrapperKind : size_t {
    Surface = 0,
    Volume,
    Texture,
    CubeTexture,
    VolumeTexture,
    VertexBuffer,
    IndexBuffer,
    Count
};

using CastWrappedFn = IWrappedD3D9Object* (*)(void*) noexcept;

struct WrapperVtableEntry {
    std::atomic<const void*> vtable{nullptr};
    std::atomic<CastWrappedFn> castFn{nullptr};
};

inline WrapperVtableEntry g_wrapperVtables[static_cast<size_t>(WrapperKind::Count)]{};
inline constexpr size_t kMaxNativeVtables = 24;
inline std::atomic<const void*> g_nativeD3D9Vtables[kMaxNativeVtables]{};

inline IWrappedD3D9Object* FindWrappedFast(void* ptr) noexcept {
    const void* vt = *reinterpret_cast<const void* const*>(ptr);
    for (size_t i = 0; i < static_cast<size_t>(WrapperKind::Count); ++i) {
        if (g_wrapperVtables[i].vtable.load(std::memory_order_acquire) == vt) {
            const CastWrappedFn fn = g_wrapperVtables[i].castFn.load(std::memory_order_acquire);
            return fn ? fn(ptr) : nullptr;
        }
    }
    return nullptr;
}

template <WrapperKind Kind>
inline IWrappedD3D9Object* FindWrappedExact(void* ptr) noexcept {
    const void* vt = *reinterpret_cast<const void* const*>(ptr);
    const auto& entry = g_wrapperVtables[static_cast<size_t>(Kind)];
    if (entry.vtable.load(std::memory_order_acquire) == vt) {
        const CastWrappedFn fn = entry.castFn.load(std::memory_order_acquire);
        return fn ? fn(ptr) : nullptr;
    }
    return nullptr;
}

inline IWrappedD3D9Object* FindWrappedTextureFast(void* ptr) noexcept {
    const void* vt = *reinterpret_cast<const void* const*>(ptr);
    const auto& tex = g_wrapperVtables[static_cast<size_t>(WrapperKind::Texture)];
    if (tex.vtable.load(std::memory_order_acquire) == vt) {
        const CastWrappedFn fn = tex.castFn.load(std::memory_order_acquire);
        return fn ? fn(ptr) : nullptr;
    }
    const auto& cube = g_wrapperVtables[static_cast<size_t>(WrapperKind::CubeTexture)];
    if (cube.vtable.load(std::memory_order_acquire) == vt) {
        const CastWrappedFn fn = cube.castFn.load(std::memory_order_acquire);
        return fn ? fn(ptr) : nullptr;
    }
    const auto& vol = g_wrapperVtables[static_cast<size_t>(WrapperKind::VolumeTexture)];
    if (vol.vtable.load(std::memory_order_acquire) == vt) {
        const CastWrappedFn fn = vol.castFn.load(std::memory_order_acquire);
        return fn ? fn(ptr) : nullptr;
    }
    return nullptr;
}

inline bool IsKnownNativeVtable(const void* ptr) noexcept {
    const void* vt = *reinterpret_cast<const void* const*>(ptr);
    for (size_t i = 0; i < kMaxNativeVtables; ++i) {
        const void* entry = g_nativeD3D9Vtables[i].load(std::memory_order_acquire);
        if (entry == vt) {
            return true;
        }
        if (entry == nullptr) {
            return false;
        }
    }
    return false;
}

} // namespace bridge::detail

template <typename ConcreteT, typename InterfaceT>
inline void RegisterWrapperVtable(bridge::detail::WrapperKind kind, ConcreteT* instance) noexcept {
    if (!instance) {
        return;
    }
    auto& slot = bridge::detail::g_wrapperVtables[static_cast<size_t>(kind)];
    if (slot.vtable.load(std::memory_order_acquire) != nullptr) {
        return;
    }
    const void* vt = *reinterpret_cast<const void* const*>(static_cast<InterfaceT*>(instance));
    slot.castFn.store(
        [](void* p) noexcept -> IWrappedD3D9Object* {
            return static_cast<IWrappedD3D9Object*>(static_cast<ConcreteT*>(static_cast<InterfaceT*>(p)));
        },
        std::memory_order_release);
    slot.vtable.store(vt, std::memory_order_release);
}

inline void RegisterNativeD3D9Vtable(const void* obj) noexcept {
    if (!obj) {
        return;
    }
    const void* vt = *reinterpret_cast<const void* const*>(obj);
    for (size_t i = 0; i < bridge::detail::kMaxNativeVtables; ++i) {
        const void* cur = bridge::detail::g_nativeD3D9Vtables[i].load(std::memory_order_acquire);
        if (cur == vt) {
            return;
        }
        if (cur == nullptr) {
            const void* expected = nullptr;
            if (bridge::detail::g_nativeD3D9Vtables[i].compare_exchange_strong(
                    expected, vt, std::memory_order_release, std::memory_order_acquire) ||
                expected == vt) {
                return;
            }
        }
    }
}

template <bridge::detail::WrapperKind Kind, typename T>
inline T* UnwrapD3D9Exact(T* maybeWrapped, bool syncDirty = true) noexcept {
    if (!maybeWrapped) return nullptr;
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedExact<Kind>(maybeWrapped)) {
        if (syncDirty) fast->SyncToGpuIfDirty();
        return static_cast<T*>(fast->GetRealObject());
    }
    if (bridge::detail::IsKnownNativeVtable(maybeWrapped)) {
        return maybeWrapped;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(maybeWrapped->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        if (syncDirty) wrapped->SyncToGpuIfDirty();
        T* realObj = static_cast<T*>(wrapped->GetRealObject());
        wrapped->Release();
        return realObj;
    }
    return maybeWrapped;
}

template <bridge::detail::WrapperKind Kind, typename T>
inline T* UnwrapD3D9SysMemExact(T* maybeWrapped) noexcept {
    if (!maybeWrapped) return nullptr;
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedExact<Kind>(maybeWrapped)) {
        return static_cast<T*>(fast->GetSysMemObject());
    }
    if (bridge::detail::IsKnownNativeVtable(maybeWrapped)) {
        return maybeWrapped;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(maybeWrapped->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        T* sysObj = static_cast<T*>(wrapped->GetSysMemObject());
        wrapped->Release();
        return sysObj;
    }
    return maybeWrapped;
}

template <typename T>
inline T* UnwrapD3D9(T* maybeWrapped, bool syncDirty = true) noexcept {
    if (!maybeWrapped) return nullptr;
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedFast(maybeWrapped)) {
        if (syncDirty) fast->SyncToGpuIfDirty();
        return static_cast<T*>(fast->GetRealObject());
    }
    if (bridge::detail::IsKnownNativeVtable(maybeWrapped)) {
        return maybeWrapped;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(maybeWrapped->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        if (syncDirty) wrapped->SyncToGpuIfDirty();
        T* realObj = static_cast<T*>(wrapped->GetRealObject());
        wrapped->Release();
        return realObj;
    }
    return maybeWrapped;
}

template <typename T>
inline T* UnwrapD3D9SysMem(T* maybeWrapped) noexcept {
    if (!maybeWrapped) return nullptr;
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedFast(maybeWrapped)) {
        return static_cast<T*>(fast->GetSysMemObject());
    }
    if (bridge::detail::IsKnownNativeVtable(maybeWrapped)) {
        return maybeWrapped;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(maybeWrapped->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        T* sysObj = static_cast<T*>(wrapped->GetSysMemObject());
        wrapped->Release();
        return sysObj;
    }
    return maybeWrapped;
}

template <typename T>
inline void NotifySysMemWritten(T* maybeWrapped) noexcept {
    if (!maybeWrapped) return;
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedFast(maybeWrapped)) {
        fast->MarkDirtyFromSysMem();
        return;
    }
    if (bridge::detail::IsKnownNativeVtable(maybeWrapped)) {
        return;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(maybeWrapped->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        wrapped->MarkDirtyFromSysMem();
        wrapped->Release();
    }
}
