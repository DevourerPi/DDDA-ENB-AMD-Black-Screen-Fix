#pragma once

#include "bridge/common.h"
#include "d3d9_wrapper/unwrap_iid.h"

#include <d3d9.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace bridge {

class WrappedDevice9;

struct DirtyBufferRange {
    UINT offset = 0;
    UINT size = 0;
};

struct ActiveBufferLock {
    DWORD tid = 0;
    UINT offset = 0;
    UINT size = 0;
    bool write = false;
};

struct IManagedTextureParent {
    virtual ~IManagedTextureParent() = default;
    virtual void MarkDirtyAndSync() noexcept = 0;
    virtual void SyncToGpuIfDirty() noexcept = 0;
    virtual void OnChildLock() noexcept = 0;
    virtual void OnChildUnlock(bool wrote) noexcept = 0;
    virtual IUnknown* AsUnknown() noexcept = 0;
};

class WrappedSurface9 final : public IDirect3DSurface9, public IWrappedD3D9Object {
public:
    WrappedSurface9(
        IDirect3DSurface9* sysSurf,
        IDirect3DSurface9* gpuSurf,
        WrappedDevice9* device,
        IManagedTextureParent* parent,
        DWORD origUsage,
        D3DPOOL origPool);
    ~WrappedSurface9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD PriorityNew) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override;
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override;

    // IDirect3DSurface9
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppContainer) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect() override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC* phdc) override;
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hdc) override;

    // IWrappedD3D9Object
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuSurf_.Get()); }
    IUnknown* GetSysMemObject() const noexcept override { return static_cast<IUnknown*>(sysSurf_.Get()); }
    void SyncToGpuIfDirty() noexcept override;
    void MarkDirtyFromSysMem() noexcept override;

private:
    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DSurface9> sysSurf_;
    ComPtr<IDirect3DSurface9> gpuSurf_;
    WrappedDevice9* device_ = nullptr;
    IManagedTextureParent* parent_ = nullptr;
    ComPtr<IUnknown> parentKeepAlive_;
    DWORD origUsage_ = 0;
    D3DPOOL origPool_ = D3DPOOL_MANAGED;
    bool lockedWrite_ = false;
};

class WrappedVolume9 final : public IDirect3DVolume9, public IWrappedD3D9Object {
public:
    WrappedVolume9(
        IDirect3DVolume9* sysVol,
        IDirect3DVolume9* gpuVol,
        WrappedDevice9* device,
        IManagedTextureParent* parent,
        DWORD origUsage,
        D3DPOOL origPool);
    ~WrappedVolume9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DVolume9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** ppContainer) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* pLockedVolume, CONST D3DBOX* pBox, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox() override;

    // IWrappedD3D9Object
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuVol_.Get()); }
    IUnknown* GetSysMemObject() const noexcept override { return static_cast<IUnknown*>(sysVol_.Get()); }
    void SyncToGpuIfDirty() noexcept override;

private:
    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DVolume9> sysVol_;
    ComPtr<IDirect3DVolume9> gpuVol_;
    WrappedDevice9* device_ = nullptr;
    IManagedTextureParent* parent_ = nullptr;
    ComPtr<IUnknown> parentKeepAlive_;
    DWORD origUsage_ = 0;
    D3DPOOL origPool_ = D3DPOOL_MANAGED;
    bool lockedWrite_ = false;
};

class WrappedTexture9 final : public IDirect3DTexture9, public IWrappedD3D9Object, public IManagedTextureParent {
public:
    WrappedTexture9(
        IDirect3DDevice9Ex* realDevice,
        WrappedDevice9* device,
        IDirect3DTexture9* sysMem,
        IDirect3DTexture9* gpuDefault,
        DWORD origUsage);
    ~WrappedTexture9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD PriorityNew) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override;
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override;

    // IDirect3DBaseTexture9
    DWORD STDMETHODCALLTYPE SetLOD(DWORD LODNew) override;
    DWORD STDMETHODCALLTYPE GetLOD() override;
    DWORD STDMETHODCALLTYPE GetLevelCount() override;
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE FilterType) override;
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override;
    void STDMETHODCALLTYPE GenerateMipSubLevels() override;

    // IDirect3DTexture9
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, D3DSURFACE_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT Level, IDirect3DSurface9** ppSurfaceLevel) override;
    HRESULT STDMETHODCALLTYPE LockRect(UINT Level, D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(UINT Level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(CONST RECT* pDirtyRect) override;

    // IWrappedD3D9Object & IManagedTextureParent
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuDefault_.Get()); }
    IUnknown* GetSysMemObject() const noexcept override { return static_cast<IUnknown*>(sysMem_.Get()); }
    void MarkDirtyAndSync() noexcept override;
    void SyncToGpuIfDirty() noexcept override;
    void MarkDirtyFromSysMem() noexcept override { MarkDirtyAndSync(); }
    void OnChildLock() noexcept override;
    void OnChildUnlock(bool wrote) noexcept override;
    IUnknown* AsUnknown() noexcept override { return static_cast<IDirect3DTexture9*>(this); }

private:
    void MarkDirtyLocked(bool fullDirty) noexcept;
    void MarkCleanLocked() noexcept;
    void SyncToGpuIfDirtyLocked() noexcept;

    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DDevice9Ex> realDevice_;
    WrappedDevice9* device_ = nullptr;
    ComPtr<IDirect3DTexture9> sysMem_;
    ComPtr<IDirect3DTexture9> gpuDefault_;
    DWORD origUsage_ = 0;
    uint32_t writeLockMask_ = 0;
    uint32_t writeFullDirtyMask_ = 0;
    uint32_t anyLockMask_ = 0;
    uint32_t childLockCount_ = 0;
    bool needsFullDirty_ = false;
    bool deviceDirtyNotified_ = false;
    std::atomic<bool> dirty_{false};
};

class WrappedCubeTexture9 final : public IDirect3DCubeTexture9, public IWrappedD3D9Object, public IManagedTextureParent {
public:
    WrappedCubeTexture9(
        IDirect3DDevice9Ex* realDevice,
        WrappedDevice9* device,
        IDirect3DCubeTexture9* sysMem,
        IDirect3DCubeTexture9* gpuDefault,
        DWORD origUsage);
    ~WrappedCubeTexture9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD PriorityNew) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override;
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override;

    // IDirect3DBaseTexture9
    DWORD STDMETHODCALLTYPE SetLOD(DWORD LODNew) override;
    DWORD STDMETHODCALLTYPE GetLOD() override;
    DWORD STDMETHODCALLTYPE GetLevelCount() override;
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE FilterType) override;
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override;
    void STDMETHODCALLTYPE GenerateMipSubLevels() override;

    // IDirect3DCubeTexture9
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, D3DSURFACE_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES FaceType, UINT Level, IDirect3DSurface9** ppCubeMapSurface) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES FaceType, UINT Level, D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES FaceType, UINT Level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES FaceType, CONST RECT* pDirtyRect) override;

    // IWrappedD3D9Object & IManagedTextureParent
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuDefault_.Get()); }
    IUnknown* GetSysMemObject() const noexcept override { return static_cast<IUnknown*>(sysMem_.Get()); }
    void MarkDirtyAndSync() noexcept override;
    void SyncToGpuIfDirty() noexcept override;
    void MarkDirtyFromSysMem() noexcept override { MarkDirtyAndSync(); }
    void OnChildLock() noexcept override;
    void OnChildUnlock(bool wrote) noexcept override;
    IUnknown* AsUnknown() noexcept override { return static_cast<IDirect3DCubeTexture9*>(this); }

private:
    void MarkDirtyLocked() noexcept;
    void MarkCleanLocked() noexcept;
    void SyncToGpuIfDirtyLocked() noexcept;

    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DDevice9Ex> realDevice_;
    WrappedDevice9* device_ = nullptr;
    ComPtr<IDirect3DCubeTexture9> sysMem_;
    ComPtr<IDirect3DCubeTexture9> gpuDefault_;
    DWORD origUsage_ = 0;
    uint32_t writeLockMask_[6]{};
    uint32_t writeFullDirtyMask_[6]{};
    uint32_t anyLockMask_[6]{};
    uint32_t childLockCount_ = 0;
    uint8_t dirtyFaceMask_ = 0;
    uint8_t fullDirtyFaceMask_ = 0;
    bool deviceDirtyNotified_ = false;
    std::atomic<bool> dirty_{false};
};

class WrappedVolumeTexture9 final : public IDirect3DVolumeTexture9, public IWrappedD3D9Object, public IManagedTextureParent {
public:
    WrappedVolumeTexture9(
        IDirect3DDevice9Ex* realDevice,
        WrappedDevice9* device,
        IDirect3DVolumeTexture9* sysMem,
        IDirect3DVolumeTexture9* gpuDefault,
        DWORD origUsage);
    ~WrappedVolumeTexture9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD PriorityNew) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override;
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override;

    // IDirect3DBaseTexture9
    DWORD STDMETHODCALLTYPE SetLOD(DWORD LODNew) override;
    DWORD STDMETHODCALLTYPE GetLOD() override;
    DWORD STDMETHODCALLTYPE GetLevelCount() override;
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE FilterType) override;
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override;
    void STDMETHODCALLTYPE GenerateMipSubLevels() override;

    // IDirect3DVolumeTexture9
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, D3DVOLUME_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT Level, IDirect3DVolume9** ppVolumeLevel) override;
    HRESULT STDMETHODCALLTYPE LockBox(UINT Level, D3DLOCKED_BOX* pLockedVolume, CONST D3DBOX* pBox, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox(UINT Level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyBox(CONST D3DBOX* pDirtyBox) override;

    // IWrappedD3D9Object & IManagedTextureParent
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuDefault_.Get()); }
    IUnknown* GetSysMemObject() const noexcept override { return static_cast<IUnknown*>(sysMem_.Get()); }
    void MarkDirtyAndSync() noexcept override;
    void SyncToGpuIfDirty() noexcept override;
    void MarkDirtyFromSysMem() noexcept override { MarkDirtyAndSync(); }
    void OnChildLock() noexcept override;
    void OnChildUnlock(bool wrote) noexcept override;
    IUnknown* AsUnknown() noexcept override { return static_cast<IDirect3DVolumeTexture9*>(this); }

private:
    void MarkDirtyLocked(bool fullDirty) noexcept;
    void MarkCleanLocked() noexcept;
    void SyncToGpuIfDirtyLocked() noexcept;

    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DDevice9Ex> realDevice_;
    WrappedDevice9* device_ = nullptr;
    ComPtr<IDirect3DVolumeTexture9> sysMem_;
    ComPtr<IDirect3DVolumeTexture9> gpuDefault_;
    DWORD origUsage_ = 0;
    uint32_t writeLockMask_ = 0;
    uint32_t writeFullDirtyMask_ = 0;
    uint32_t anyLockMask_ = 0;
    uint32_t childLockCount_ = 0;
    bool needsFullDirty_ = false;
    bool deviceDirtyNotified_ = false;
    std::atomic<bool> dirty_{false};
};

class WrappedVertexBuffer9 final : public IDirect3DVertexBuffer9, public IWrappedD3D9Object {
public:
    WrappedVertexBuffer9(
        IDirect3DDevice9Ex* realDevice,
        WrappedDevice9* device,
        IDirect3DVertexBuffer9* gpuBuf,
        UINT length,
        DWORD origUsage,
        DWORD fvf,
        bool isDynamicGpuBuf,
        bool canPromote);
    ~WrappedVertexBuffer9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD PriorityNew) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override;
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override;

    // IDirect3DVertexBuffer9
    HRESULT STDMETHODCALLTYPE Lock(UINT OffsetToLock, UINT SizeToLock, void** ppbData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC* pDesc) override;

    // IWrappedD3D9Object
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuBuf_.Get()); }
    void SyncToGpuIfDirty() noexcept override;

private:
    HRESULT SyncToGpuIfDirtyLocked();
    void AddDirtyRangeLocked(UINT offset, UINT size) noexcept;

    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DDevice9Ex> realDevice_;
    WrappedDevice9* device_ = nullptr;
    ComPtr<IDirect3DVertexBuffer9> gpuBuf_;
    std::vector<uint8_t> shadowCpu_;
    UINT length_ = 0;
    DWORD origUsage_ = 0;
    DWORD fvf_ = 0;
    bool isDynamicGpuBuf_ = false;
    bool canPromote_ = false;
    bool deviceDirtyNotified_ = false;
    uint32_t uploadCount_ = 0;
    ActiveBufferLock activeLocks_[16]{};
    uint32_t activeLockCount_ = 0;
    uint32_t overflowLockCount_ = 0;
    DirtyBufferRange dirtyRanges_[16]{};
    uint32_t dirtyRangeCount_ = 0;
    std::atomic<bool> dirty_{false};
};

class WrappedIndexBuffer9 final : public IDirect3DIndexBuffer9, public IWrappedD3D9Object {
public:
    WrappedIndexBuffer9(
        IDirect3DDevice9Ex* realDevice,
        WrappedDevice9* device,
        IDirect3DIndexBuffer9* gpuBuf,
        UINT length,
        DWORD origUsage,
        D3DFORMAT format,
        bool isDynamicGpuBuf,
        bool canPromote);
    ~WrappedIndexBuffer9();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID refguid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD PriorityNew) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override;
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override;

    // IDirect3DIndexBuffer9
    HRESULT STDMETHODCALLTYPE Lock(UINT OffsetToLock, UINT SizeToLock, void** ppbData, DWORD Flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC* pDesc) override;

    // IWrappedD3D9Object
    IUnknown* GetRealObject() const noexcept override { return static_cast<IUnknown*>(gpuBuf_.Get()); }
    void SyncToGpuIfDirty() noexcept override;

private:
    HRESULT SyncToGpuIfDirtyLocked();
    void AddDirtyRangeLocked(UINT offset, UINT size) noexcept;

    std::atomic<ULONG> refCount_{1};
    mutable std::mutex mutex_;
    ComPtr<IDirect3DDevice9Ex> realDevice_;
    WrappedDevice9* device_ = nullptr;
    ComPtr<IDirect3DIndexBuffer9> gpuBuf_;
    std::vector<uint8_t> shadowCpu_;
    UINT length_ = 0;
    DWORD origUsage_ = 0;
    D3DFORMAT format_ = D3DFMT_INDEX16;
    bool isDynamicGpuBuf_ = false;
    bool canPromote_ = false;
    bool deviceDirtyNotified_ = false;
    uint32_t uploadCount_ = 0;
    ActiveBufferLock activeLocks_[16]{};
    uint32_t activeLockCount_ = 0;
    uint32_t overflowLockCount_ = 0;
    DirtyBufferRange dirtyRanges_[16]{};
    uint32_t dirtyRangeCount_ = 0;
    std::atomic<bool> dirty_{false};
};

HRESULT CreateManagedTexture(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format,
    IDirect3DTexture9** ppTexture, HANDLE* pSharedHandle);

HRESULT CreateManagedCubeTexture(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format,
    IDirect3DCubeTexture9** ppCubeTexture, HANDLE* pSharedHandle);

HRESULT CreateManagedVolumeTexture(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format,
    IDirect3DVolumeTexture9** ppVolumeTexture, HANDLE* pSharedHandle);

HRESULT CreateManagedVertexBuffer(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Length, DWORD Usage, DWORD FVF,
    IDirect3DVertexBuffer9** ppVertexBuffer, HANDLE* pSharedHandle);

HRESULT CreateManagedIndexBuffer(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Length, DWORD Usage, D3DFORMAT Format,
    IDirect3DIndexBuffer9** ppIndexBuffer, HANDLE* pSharedHandle);

uint32_t ConsumeDynamicPartialDiscardCount() noexcept;

} // namespace bridge
