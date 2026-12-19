#include "d3d9_wrapper/managed_pool.h"
#include "d3d9_wrapper/wrapped_device.h"
#include "bridge/logger.h"

#include <algorithm>
#include <cstring>

namespace bridge {

namespace {

std::atomic<uint32_t> g_managedErrCount{0};
std::atomic<uint32_t> g_dynPartialDiscardCount{0};
constexpr UINT kMaxDynamicFullDiscardBytes = 1024u * 1024u;

void LogManagedFailure(const char* method, HRESULT hr) {
    if (FAILED(hr) && g_managedErrCount.fetch_add(1, std::memory_order_relaxed) < 128) {
        Logger::Error("%s failed: HRESULT=0x%08X", method, static_cast<unsigned int>(hr));
    }
}

DWORD StripSysMemLockFlags(DWORD flags) noexcept {
    return flags & ~(D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE);
}

DWORD SysMemUsageFromManaged(DWORD origUsage) noexcept {
    return origUsage & ~(D3DUSAGE_AUTOGENMIPMAP | D3DUSAGE_DYNAMIC | D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL);
}

DWORD GpuDefaultUsageFromManaged(DWORD origUsage) noexcept {
    return origUsage & ~D3DUSAGE_DYNAMIC;
}

template <typename BufferT>
HRESULT UploadBufferShadow(BufferT* gpuBuf, const std::vector<uint8_t>& shadowCpu, UINT length, UINT offset, UINT size, bool isDynamicGpuBuf) {
    if (!gpuBuf) {
        return E_FAIL;
    }
    const bool fullLock = (offset == 0 && size == length);
    const DWORD lockFlags = (isDynamicGpuBuf && fullLock) ? D3DLOCK_DISCARD : 0u;
    void* dst = nullptr;
    HRESULT hr = gpuBuf->Lock(
        fullLock ? 0 : offset,
        fullLock ? 0 : size,
        &dst,
        lockFlags);
    if (FAILED(hr) || !dst) {
        LogManagedFailure("UploadBufferShadow::Lock", FAILED(hr) ? hr : E_FAIL);
        return FAILED(hr) ? hr : E_FAIL;
    }
    std::memcpy(dst, shadowCpu.data() + offset, size);
    hr = gpuBuf->Unlock();
    if (FAILED(hr)) {
        LogManagedFailure("UploadBufferShadow::Unlock", hr);
    }
    return hr;
}

void CoalesceDirtyRange(DirtyBufferRange (&ranges)[16], uint32_t& count, UINT offset, UINT size) noexcept {
    if (size == 0) {
        return;
    }
    UINT newStart = offset;
    UINT newEnd = offset + size;

    for (uint32_t i = 0; i < count; ) {
        const UINT rStart = ranges[i].offset;
        const UINT rEnd = rStart + ranges[i].size;
        if (newStart <= rEnd && newEnd >= rStart) {
            newStart = (std::min)(newStart, rStart);
            newEnd = (std::max)(newEnd, rEnd);
            ranges[i] = ranges[count - 1];
            --count;
            i = 0;
        } else {
            ++i;
        }
    }

    if (count < 16) {
        ranges[count++] = DirtyBufferRange{ newStart, newEnd - newStart };
        return;
    }

    UINT minOff = newStart;
    UINT maxEnd = newEnd;
    for (uint32_t i = 0; i < count; ++i) {
        minOff = (std::min)(minOff, ranges[i].offset);
        maxEnd = (std::max)(maxEnd, ranges[i].offset + ranges[i].size);
    }
    ranges[0] = DirtyBufferRange{ minOff, maxEnd - minOff };
    count = 1;
}

bool PopBufferLock(
    ActiveBufferLock (&activeLocks)[16],
    uint32_t& activeLockCount,
    uint32_t& overflowLockCount,
    ActiveBufferLock& outEntry) noexcept {
    const DWORD tid = GetCurrentThreadId();
    for (uint32_t i = activeLockCount; i > 0; --i) {
        const uint32_t idx = i - 1;
        if (activeLocks[idx].tid == tid) {
            outEntry = activeLocks[idx];
            for (uint32_t j = idx; j + 1 < activeLockCount; ++j) {
                activeLocks[j] = activeLocks[j + 1];
            }
            --activeLockCount;
            return true;
        }
    }
    if (activeLockCount > 0) {
        outEntry = activeLocks[--activeLockCount];
        return true;
    }
    if (overflowLockCount > 0) {
        --overflowLockCount;
    }
    return false;
}

} // namespace

// ============================================================================
// WrappedSurface9
// ============================================================================

WrappedSurface9::WrappedSurface9(
    IDirect3DSurface9* sysSurf,
    IDirect3DSurface9* gpuSurf,
    WrappedDevice9* device,
    IManagedTextureParent* parent,
    DWORD origUsage,
    D3DPOOL origPool)
    : sysSurf_(sysSurf),
      gpuSurf_(gpuSurf),
      device_(device),
      parent_(parent),
      parentKeepAlive_(parent ? parent->AsUnknown() : nullptr),
      origUsage_(origUsage),
      origPool_(origPool) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedSurface9, IDirect3DSurface9>(detail::WrapperKind::Surface, this);
}

WrappedSurface9::~WrappedSurface9() {
    gpuSurf_.Reset();
    sysSurf_.Reset();
    parentKeepAlive_.Reset();
    parent_ = nullptr;
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) || riid == __uuidof(IDirect3DSurface9)) {
        *ppvObj = static_cast<IDirect3DSurface9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedSurface9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedSurface9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice) return D3DERR_INVALIDCALL;
    if (!device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuSurf_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuSurf_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::FreePrivateData(REFGUID refguid) {
    return gpuSurf_->FreePrivateData(refguid);
}

DWORD STDMETHODCALLTYPE WrappedSurface9::SetPriority(DWORD PriorityNew) {
    return gpuSurf_->SetPriority(PriorityNew);
}

DWORD STDMETHODCALLTYPE WrappedSurface9::GetPriority() {
    return gpuSurf_->GetPriority();
}

void STDMETHODCALLTYPE WrappedSurface9::PreLoad() {
    SyncToGpuIfDirty();
    gpuSurf_->PreLoad();
}

D3DRESOURCETYPE STDMETHODCALLTYPE WrappedSurface9::GetType() {
    return D3DRTYPE_SURFACE;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::GetContainer(REFIID riid, void** ppContainer) {
    if (!ppContainer) return D3DERR_INVALIDCALL;
    if (parentKeepAlive_) {
        return parentKeepAlive_->QueryInterface(riid, ppContainer);
    }
    return gpuSurf_->GetContainer(riid, ppContainer);
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::GetDesc(D3DSURFACE_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = sysSurf_->GetDesc(pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = origPool_;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::LockRect(D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags) {
    if (parent_) {
        parent_->OnChildLock();
    }
    HRESULT hr = S_OK;
    bool lockedOk = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hr = sysSurf_->LockRect(pLockedRect, pRect, StripSysMemLockFlags(Flags));
        if (SUCCEEDED(hr)) {
            lockedOk = true;
            lockedWrite_ = lockedWrite_ || ((Flags & D3DLOCK_READONLY) == 0);
        } else {
            LogManagedFailure("WrappedSurface9::LockRect", hr);
        }
    }
    if (!lockedOk && parent_) {
        parent_->OnChildUnlock(false);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::UnlockRect() {
    bool notifyParent = false;
    bool wrote = false;
    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hr = sysSurf_->UnlockRect();
        if (SUCCEEDED(hr)) {
            wrote = lockedWrite_;
            lockedWrite_ = false;
            notifyParent = (parent_ != nullptr);
        } else {
            LogManagedFailure("WrappedSurface9::UnlockRect", hr);
        }
    }
    if (notifyParent) {
        parent_->OnChildUnlock(wrote);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::GetDC(HDC* phdc) {
    if (parent_) {
        parent_->OnChildLock();
    }
    const HRESULT hr = sysSurf_->GetDC(phdc);
    if (FAILED(hr)) {
        if (parent_) {
            parent_->OnChildUnlock(false);
        }
        LogManagedFailure("WrappedSurface9::GetDC", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSurface9::ReleaseDC(HDC hdc) {
    const HRESULT hr = sysSurf_->ReleaseDC(hdc);
    if (parent_) {
        parent_->OnChildUnlock(SUCCEEDED(hr));
    }
    if (FAILED(hr)) {
        LogManagedFailure("WrappedSurface9::ReleaseDC", hr);
    }
    return hr;
}

void WrappedSurface9::SyncToGpuIfDirty() noexcept {
    if (parent_) {
        parent_->SyncToGpuIfDirty();
    }
}

void WrappedSurface9::MarkDirtyFromSysMem() noexcept {
    if (parent_) {
        parent_->MarkDirtyAndSync();
    }
}

// ============================================================================
// WrappedVolume9
// ============================================================================

WrappedVolume9::WrappedVolume9(
    IDirect3DVolume9* sysVol,
    IDirect3DVolume9* gpuVol,
    WrappedDevice9* device,
    IManagedTextureParent* parent,
    DWORD origUsage,
    D3DPOOL origPool)
    : sysVol_(sysVol),
      gpuVol_(gpuVol),
      device_(device),
      parent_(parent),
      parentKeepAlive_(parent ? parent->AsUnknown() : nullptr),
      origUsage_(origUsage),
      origPool_(origPool) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedVolume9, IDirect3DVolume9>(detail::WrapperKind::Volume, this);
}

WrappedVolume9::~WrappedVolume9() {
    gpuVol_.Reset();
    sysVol_.Reset();
    parentKeepAlive_.Reset();
    parent_ = nullptr;
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DVolume9)) {
        *ppvObj = static_cast<IDirect3DVolume9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedVolume9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedVolume9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice) return D3DERR_INVALIDCALL;
    if (!device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuVol_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuVol_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::FreePrivateData(REFGUID refguid) {
    return gpuVol_->FreePrivateData(refguid);
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::GetContainer(REFIID riid, void** ppContainer) {
    if (!ppContainer) return D3DERR_INVALIDCALL;
    if (parentKeepAlive_) {
        return parentKeepAlive_->QueryInterface(riid, ppContainer);
    }
    return gpuVol_->GetContainer(riid, ppContainer);
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::GetDesc(D3DVOLUME_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = sysVol_->GetDesc(pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = origPool_;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::LockBox(D3DLOCKED_BOX* pLockedVolume, CONST D3DBOX* pBox, DWORD Flags) {
    if (parent_) {
        parent_->OnChildLock();
    }
    HRESULT hr = S_OK;
    bool lockedOk = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hr = sysVol_->LockBox(pLockedVolume, pBox, StripSysMemLockFlags(Flags));
        if (SUCCEEDED(hr)) {
            lockedOk = true;
            lockedWrite_ = lockedWrite_ || ((Flags & D3DLOCK_READONLY) == 0);
        } else {
            LogManagedFailure("WrappedVolume9::LockBox", hr);
        }
    }
    if (!lockedOk && parent_) {
        parent_->OnChildUnlock(false);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedVolume9::UnlockBox() {
    bool notifyParent = false;
    bool wrote = false;
    HRESULT hr = S_OK;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hr = sysVol_->UnlockBox();
        if (SUCCEEDED(hr)) {
            wrote = lockedWrite_;
            lockedWrite_ = false;
            notifyParent = (parent_ != nullptr);
        } else {
            LogManagedFailure("WrappedVolume9::UnlockBox", hr);
        }
    }
    if (notifyParent) {
        parent_->OnChildUnlock(wrote);
    }
    return hr;
}

void WrappedVolume9::SyncToGpuIfDirty() noexcept {
    if (parent_) {
        parent_->SyncToGpuIfDirty();
    }
}

// ============================================================================
// WrappedTexture9
// ============================================================================

WrappedTexture9::WrappedTexture9(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* device,
    IDirect3DTexture9* sysMem,
    IDirect3DTexture9* gpuDefault,
    DWORD origUsage)
    : realDevice_(realDevice),
      device_(device),
      sysMem_(sysMem),
      gpuDefault_(gpuDefault),
      origUsage_(origUsage) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedTexture9, IDirect3DTexture9>(detail::WrapperKind::Texture, this);
}

WrappedTexture9::~WrappedTexture9() {
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    gpuDefault_.Reset();
    sysMem_.Reset();
    realDevice_.Reset();
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) ||
        riid == __uuidof(IDirect3DBaseTexture9) || riid == __uuidof(IDirect3DTexture9)) {
        *ppvObj = static_cast<IDirect3DTexture9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedTexture9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedTexture9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice || !device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuDefault_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuDefault_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::FreePrivateData(REFGUID refguid) {
    return gpuDefault_->FreePrivateData(refguid);
}

DWORD STDMETHODCALLTYPE WrappedTexture9::SetPriority(DWORD PriorityNew) {
    return gpuDefault_->SetPriority(PriorityNew);
}

DWORD STDMETHODCALLTYPE WrappedTexture9::GetPriority() {
    return gpuDefault_->GetPriority();
}

void STDMETHODCALLTYPE WrappedTexture9::PreLoad() {
    SyncToGpuIfDirty();
    gpuDefault_->PreLoad();
}

D3DRESOURCETYPE STDMETHODCALLTYPE WrappedTexture9::GetType() {
    return D3DRTYPE_TEXTURE;
}

DWORD STDMETHODCALLTYPE WrappedTexture9::SetLOD(DWORD LODNew) {
    return gpuDefault_->SetLOD(LODNew);
}

DWORD STDMETHODCALLTYPE WrappedTexture9::GetLOD() {
    return gpuDefault_->GetLOD();
}

DWORD STDMETHODCALLTYPE WrappedTexture9::GetLevelCount() {
    return gpuDefault_->GetLevelCount();
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::SetAutoGenFilterType(D3DTEXTUREFILTERTYPE FilterType) {
    return gpuDefault_->SetAutoGenFilterType(FilterType);
}

D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE WrappedTexture9::GetAutoGenFilterType() {
    return gpuDefault_->GetAutoGenFilterType();
}

void STDMETHODCALLTYPE WrappedTexture9::GenerateMipSubLevels() {
    SyncToGpuIfDirty();
    gpuDefault_->GenerateMipSubLevels();
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::GetLevelDesc(UINT Level, D3DSURFACE_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = gpuDefault_->GetLevelDesc(Level, pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = D3DPOOL_MANAGED;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::GetSurfaceLevel(UINT Level, IDirect3DSurface9** ppSurfaceLevel) {
    if (!ppSurfaceLevel) return D3DERR_INVALIDCALL;
    *ppSurfaceLevel = nullptr;

    ComPtr<IDirect3DSurface9> sysSurf;
    HRESULT hr = sysMem_->GetSurfaceLevel(Level, &sysSurf);
    if (FAILED(hr)) return hr;

    ComPtr<IDirect3DSurface9> gpuSurf;
    hr = gpuDefault_->GetSurfaceLevel(Level, &gpuSurf);
    if (FAILED(hr)) return hr;

    *ppSurfaceLevel = new WrappedSurface9(sysSurf.Get(), gpuSurf.Get(), device_, this, origUsage_, D3DPOOL_MANAGED);
    return S_OK;
}

void WrappedTexture9::MarkDirtyLocked(bool fullDirty) noexcept {
    if (fullDirty) {
        needsFullDirty_ = true;
    }
    dirty_.store(true, std::memory_order_release);
    if (!deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = true;
        device_->NotifyManagedDirty();
    }
}

void WrappedTexture9::MarkCleanLocked() noexcept {
    dirty_.store(false, std::memory_order_release);
    needsFullDirty_ = false;
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::LockRect(UINT Level, D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->LockRect(Level, pLockedRect, pRect, StripSysMemLockFlags(Flags));
    if (SUCCEEDED(hr)) {
        if (Level < 32) {
            anyLockMask_ |= (1u << Level);
            if ((Flags & D3DLOCK_READONLY) == 0) {
                writeLockMask_ |= (1u << Level);
                if (Level > 0 || (Flags & D3DLOCK_NO_DIRTY_UPDATE) != 0) {
                    writeFullDirtyMask_ |= (1u << Level);
                }
            }
        }
    } else {
        LogManagedFailure("WrappedTexture9::LockRect", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::UnlockRect(UINT Level) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->UnlockRect(Level);
    if (SUCCEEDED(hr)) {
        if (Level < 32) {
            const uint32_t bit = 1u << Level;
            anyLockMask_ &= ~bit;
            if ((writeLockMask_ & bit) != 0) {
                writeLockMask_ &= ~bit;
                const bool fullDirty = (writeFullDirtyMask_ & bit) != 0;
                writeFullDirtyMask_ &= ~bit;
                MarkDirtyLocked(fullDirty);
            }
        }
    } else {
        LogManagedFailure("WrappedTexture9::UnlockRect", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedTexture9::AddDirtyRect(CONST RECT* pDirtyRect) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->AddDirtyRect(pDirtyRect);
    if (SUCCEEDED(hr)) {
        MarkDirtyLocked(pDirtyRect == nullptr);
    } else {
        LogManagedFailure("WrappedTexture9::AddDirtyRect", hr);
    }
    return hr;
}

void WrappedTexture9::MarkDirtyAndSync() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    MarkDirtyLocked(true);
}

void WrappedTexture9::OnChildLock() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    ++childLockCount_;
}

void WrappedTexture9::OnChildUnlock(bool wrote) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (childLockCount_ > 0) {
        --childLockCount_;
    }
    if (wrote) {
        MarkDirtyLocked(true);
    }
}

void WrappedTexture9::SyncToGpuIfDirty() noexcept {
    if (!dirty_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    SyncToGpuIfDirtyLocked();
}

void WrappedTexture9::SyncToGpuIfDirtyLocked() noexcept {
    if (dirty_.load(std::memory_order_relaxed) && anyLockMask_ == 0 && childLockCount_ == 0 &&
        realDevice_ && sysMem_ && gpuDefault_) {
        if (needsFullDirty_) {
            sysMem_->AddDirtyRect(nullptr);
        }
        const HRESULT hr = realDevice_->UpdateTexture(sysMem_.Get(), gpuDefault_.Get());
        if (SUCCEEDED(hr)) {
            MarkCleanLocked();
        } else {
            LogManagedFailure("WrappedTexture9::UpdateTexture", hr);
        }
    }
}

// ============================================================================
// WrappedCubeTexture9
// ============================================================================

WrappedCubeTexture9::WrappedCubeTexture9(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* device,
    IDirect3DCubeTexture9* sysMem,
    IDirect3DCubeTexture9* gpuDefault,
    DWORD origUsage)
    : realDevice_(realDevice),
      device_(device),
      sysMem_(sysMem),
      gpuDefault_(gpuDefault),
      origUsage_(origUsage) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedCubeTexture9, IDirect3DCubeTexture9>(detail::WrapperKind::CubeTexture, this);
}

WrappedCubeTexture9::~WrappedCubeTexture9() {
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    gpuDefault_.Reset();
    sysMem_.Reset();
    realDevice_.Reset();
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) ||
        riid == __uuidof(IDirect3DBaseTexture9) || riid == __uuidof(IDirect3DCubeTexture9)) {
        *ppvObj = static_cast<IDirect3DCubeTexture9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedCubeTexture9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedCubeTexture9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice || !device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuDefault_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuDefault_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::FreePrivateData(REFGUID refguid) {
    return gpuDefault_->FreePrivateData(refguid);
}

DWORD STDMETHODCALLTYPE WrappedCubeTexture9::SetPriority(DWORD PriorityNew) {
    return gpuDefault_->SetPriority(PriorityNew);
}

DWORD STDMETHODCALLTYPE WrappedCubeTexture9::GetPriority() {
    return gpuDefault_->GetPriority();
}

void STDMETHODCALLTYPE WrappedCubeTexture9::PreLoad() {
    SyncToGpuIfDirty();
    gpuDefault_->PreLoad();
}

D3DRESOURCETYPE STDMETHODCALLTYPE WrappedCubeTexture9::GetType() {
    return D3DRTYPE_CUBETEXTURE;
}

DWORD STDMETHODCALLTYPE WrappedCubeTexture9::SetLOD(DWORD LODNew) {
    return gpuDefault_->SetLOD(LODNew);
}

DWORD STDMETHODCALLTYPE WrappedCubeTexture9::GetLOD() {
    return gpuDefault_->GetLOD();
}

DWORD STDMETHODCALLTYPE WrappedCubeTexture9::GetLevelCount() {
    return gpuDefault_->GetLevelCount();
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::SetAutoGenFilterType(D3DTEXTUREFILTERTYPE FilterType) {
    return gpuDefault_->SetAutoGenFilterType(FilterType);
}

D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE WrappedCubeTexture9::GetAutoGenFilterType() {
    return gpuDefault_->GetAutoGenFilterType();
}

void STDMETHODCALLTYPE WrappedCubeTexture9::GenerateMipSubLevels() {
    SyncToGpuIfDirty();
    gpuDefault_->GenerateMipSubLevels();
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::GetLevelDesc(UINT Level, D3DSURFACE_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = gpuDefault_->GetLevelDesc(Level, pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = D3DPOOL_MANAGED;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::GetCubeMapSurface(D3DCUBEMAP_FACES FaceType, UINT Level, IDirect3DSurface9** ppCubeMapSurface) {
    if (!ppCubeMapSurface) return D3DERR_INVALIDCALL;
    *ppCubeMapSurface = nullptr;

    ComPtr<IDirect3DSurface9> sysSurf;
    HRESULT hr = sysMem_->GetCubeMapSurface(FaceType, Level, &sysSurf);
    if (FAILED(hr)) return hr;

    ComPtr<IDirect3DSurface9> gpuSurf;
    hr = gpuDefault_->GetCubeMapSurface(FaceType, Level, &gpuSurf);
    if (FAILED(hr)) return hr;

    *ppCubeMapSurface = new WrappedSurface9(sysSurf.Get(), gpuSurf.Get(), device_, this, origUsage_, D3DPOOL_MANAGED);
    return S_OK;
}

void WrappedCubeTexture9::MarkDirtyLocked() noexcept {
    dirty_.store(true, std::memory_order_release);
    if (!deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = true;
        device_->NotifyManagedDirty();
    }
}

void WrappedCubeTexture9::MarkCleanLocked() noexcept {
    dirtyFaceMask_ = 0;
    fullDirtyFaceMask_ = 0;
    dirty_.store(false, std::memory_order_release);
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::LockRect(D3DCUBEMAP_FACES FaceType, UINT Level, D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->LockRect(FaceType, Level, pLockedRect, pRect, StripSysMemLockFlags(Flags));
    const UINT face = static_cast<UINT>(FaceType);
    if (SUCCEEDED(hr)) {
        if (face < 6 && Level < 32) {
            const uint32_t bit = 1u << Level;
            anyLockMask_[face] |= bit;
            if ((Flags & D3DLOCK_READONLY) == 0) {
                writeLockMask_[face] |= bit;
                if (Level > 0 || (Flags & D3DLOCK_NO_DIRTY_UPDATE) != 0) {
                    writeFullDirtyMask_[face] |= bit;
                }
            }
        }
    } else {
        LogManagedFailure("WrappedCubeTexture9::LockRect", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::UnlockRect(D3DCUBEMAP_FACES FaceType, UINT Level) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->UnlockRect(FaceType, Level);
    const UINT face = static_cast<UINT>(FaceType);
    if (SUCCEEDED(hr)) {
        if (face < 6 && Level < 32) {
            const uint32_t bit = 1u << Level;
            anyLockMask_[face] &= ~bit;
            if ((writeLockMask_[face] & bit) != 0) {
                writeLockMask_[face] &= ~bit;
                dirtyFaceMask_ |= static_cast<uint8_t>(1u << face);
                if ((writeFullDirtyMask_[face] & bit) != 0) {
                    writeFullDirtyMask_[face] &= ~bit;
                    fullDirtyFaceMask_ |= static_cast<uint8_t>(1u << face);
                }
                MarkDirtyLocked();
            }
        }
    } else {
        LogManagedFailure("WrappedCubeTexture9::UnlockRect", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedCubeTexture9::AddDirtyRect(D3DCUBEMAP_FACES FaceType, CONST RECT* pDirtyRect) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->AddDirtyRect(FaceType, pDirtyRect);
    const UINT face = static_cast<UINT>(FaceType);
    if (SUCCEEDED(hr)) {
        if (face < 6) {
            const uint8_t faceBit = static_cast<uint8_t>(1u << face);
            dirtyFaceMask_ |= faceBit;
            if (!pDirtyRect) {
                fullDirtyFaceMask_ |= faceBit;
            }
        } else {
            dirtyFaceMask_ = 0x3F;
            if (!pDirtyRect) {
                fullDirtyFaceMask_ = 0x3F;
            }
        }
        MarkDirtyLocked();
    } else {
        LogManagedFailure("WrappedCubeTexture9::AddDirtyRect", hr);
    }
    return hr;
}

void WrappedCubeTexture9::MarkDirtyAndSync() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    dirtyFaceMask_ = 0x3F;
    fullDirtyFaceMask_ = 0x3F;
    MarkDirtyLocked();
}

void WrappedCubeTexture9::OnChildLock() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    ++childLockCount_;
}

void WrappedCubeTexture9::OnChildUnlock(bool wrote) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (childLockCount_ > 0) {
        --childLockCount_;
    }
    if (wrote) {
        dirtyFaceMask_ = 0x3F;
        fullDirtyFaceMask_ = 0x3F;
        MarkDirtyLocked();
    }
}

void WrappedCubeTexture9::SyncToGpuIfDirty() noexcept {
    if (!dirty_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    SyncToGpuIfDirtyLocked();
}

void WrappedCubeTexture9::SyncToGpuIfDirtyLocked() noexcept {
    uint32_t anyLocked = 0;
    for (uint32_t m : anyLockMask_) anyLocked |= m;
    if (dirty_.load(std::memory_order_relaxed) && anyLocked == 0 && childLockCount_ == 0 &&
        realDevice_ && sysMem_ && gpuDefault_) {
        if (fullDirtyFaceMask_ != 0) {
            for (UINT f = 0; f < 6; ++f) {
                if ((fullDirtyFaceMask_ & (1u << f)) != 0) {
                    sysMem_->AddDirtyRect(static_cast<D3DCUBEMAP_FACES>(f), nullptr);
                }
            }
        }
        const HRESULT hr = realDevice_->UpdateTexture(sysMem_.Get(), gpuDefault_.Get());
        if (SUCCEEDED(hr)) {
            MarkCleanLocked();
        } else {
            LogManagedFailure("WrappedCubeTexture9::UpdateTexture", hr);
        }
    }
}

// ============================================================================
// WrappedVolumeTexture9
// ============================================================================

WrappedVolumeTexture9::WrappedVolumeTexture9(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* device,
    IDirect3DVolumeTexture9* sysMem,
    IDirect3DVolumeTexture9* gpuDefault,
    DWORD origUsage)
    : realDevice_(realDevice),
      device_(device),
      sysMem_(sysMem),
      gpuDefault_(gpuDefault),
      origUsage_(origUsage) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedVolumeTexture9, IDirect3DVolumeTexture9>(detail::WrapperKind::VolumeTexture, this);
}

WrappedVolumeTexture9::~WrappedVolumeTexture9() {
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    gpuDefault_.Reset();
    sysMem_.Reset();
    realDevice_.Reset();
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) ||
        riid == __uuidof(IDirect3DBaseTexture9) || riid == __uuidof(IDirect3DVolumeTexture9)) {
        *ppvObj = static_cast<IDirect3DVolumeTexture9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedVolumeTexture9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedVolumeTexture9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice || !device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuDefault_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuDefault_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::FreePrivateData(REFGUID refguid) {
    return gpuDefault_->FreePrivateData(refguid);
}

DWORD STDMETHODCALLTYPE WrappedVolumeTexture9::SetPriority(DWORD PriorityNew) {
    return gpuDefault_->SetPriority(PriorityNew);
}

DWORD STDMETHODCALLTYPE WrappedVolumeTexture9::GetPriority() {
    return gpuDefault_->GetPriority();
}

void STDMETHODCALLTYPE WrappedVolumeTexture9::PreLoad() {
    SyncToGpuIfDirty();
    gpuDefault_->PreLoad();
}

D3DRESOURCETYPE STDMETHODCALLTYPE WrappedVolumeTexture9::GetType() {
    return D3DRTYPE_VOLUMETEXTURE;
}

DWORD STDMETHODCALLTYPE WrappedVolumeTexture9::SetLOD(DWORD LODNew) {
    return gpuDefault_->SetLOD(LODNew);
}

DWORD STDMETHODCALLTYPE WrappedVolumeTexture9::GetLOD() {
    return gpuDefault_->GetLOD();
}

DWORD STDMETHODCALLTYPE WrappedVolumeTexture9::GetLevelCount() {
    return gpuDefault_->GetLevelCount();
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::SetAutoGenFilterType(D3DTEXTUREFILTERTYPE FilterType) {
    return gpuDefault_->SetAutoGenFilterType(FilterType);
}

D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE WrappedVolumeTexture9::GetAutoGenFilterType() {
    return gpuDefault_->GetAutoGenFilterType();
}

void STDMETHODCALLTYPE WrappedVolumeTexture9::GenerateMipSubLevels() {
    SyncToGpuIfDirty();
    gpuDefault_->GenerateMipSubLevels();
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::GetLevelDesc(UINT Level, D3DVOLUME_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = gpuDefault_->GetLevelDesc(Level, pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = D3DPOOL_MANAGED;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::GetVolumeLevel(UINT Level, IDirect3DVolume9** ppVolumeLevel) {
    if (!ppVolumeLevel) return D3DERR_INVALIDCALL;
    *ppVolumeLevel = nullptr;

    ComPtr<IDirect3DVolume9> sysVol;
    HRESULT hr = sysMem_->GetVolumeLevel(Level, &sysVol);
    if (FAILED(hr)) return hr;

    ComPtr<IDirect3DVolume9> gpuVol;
    hr = gpuDefault_->GetVolumeLevel(Level, &gpuVol);
    if (FAILED(hr)) return hr;

    *ppVolumeLevel = new WrappedVolume9(sysVol.Get(), gpuVol.Get(), device_, this, origUsage_, D3DPOOL_MANAGED);
    return S_OK;
}

void WrappedVolumeTexture9::MarkDirtyLocked(bool fullDirty) noexcept {
    if (fullDirty) {
        needsFullDirty_ = true;
    }
    dirty_.store(true, std::memory_order_release);
    if (!deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = true;
        device_->NotifyManagedDirty();
    }
}

void WrappedVolumeTexture9::MarkCleanLocked() noexcept {
    dirty_.store(false, std::memory_order_release);
    needsFullDirty_ = false;
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::LockBox(UINT Level, D3DLOCKED_BOX* pLockedVolume, CONST D3DBOX* pBox, DWORD Flags) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->LockBox(Level, pLockedVolume, pBox, StripSysMemLockFlags(Flags));
    if (SUCCEEDED(hr)) {
        if (Level < 32) {
            const uint32_t bit = 1u << Level;
            anyLockMask_ |= bit;
            if ((Flags & D3DLOCK_READONLY) == 0) {
                writeLockMask_ |= bit;
                if (Level > 0 || (Flags & D3DLOCK_NO_DIRTY_UPDATE) != 0) {
                    writeFullDirtyMask_ |= bit;
                }
            }
        }
    } else {
        LogManagedFailure("WrappedVolumeTexture9::LockBox", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::UnlockBox(UINT Level) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->UnlockBox(Level);
    if (SUCCEEDED(hr)) {
        if (Level < 32) {
            const uint32_t bit = 1u << Level;
            anyLockMask_ &= ~bit;
            if ((writeLockMask_ & bit) != 0) {
                writeLockMask_ &= ~bit;
                const bool fullDirty = (writeFullDirtyMask_ & bit) != 0;
                writeFullDirtyMask_ &= ~bit;
                MarkDirtyLocked(fullDirty);
            }
        }
    } else {
        LogManagedFailure("WrappedVolumeTexture9::UnlockBox", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedVolumeTexture9::AddDirtyBox(CONST D3DBOX* pDirtyBox) {
    std::lock_guard<std::mutex> lock(mutex_);
    const HRESULT hr = sysMem_->AddDirtyBox(pDirtyBox);
    if (SUCCEEDED(hr)) {
        MarkDirtyLocked(pDirtyBox == nullptr);
    } else {
        LogManagedFailure("WrappedVolumeTexture9::AddDirtyBox", hr);
    }
    return hr;
}

void WrappedVolumeTexture9::MarkDirtyAndSync() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    MarkDirtyLocked(true);
}

void WrappedVolumeTexture9::OnChildLock() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    ++childLockCount_;
}

void WrappedVolumeTexture9::OnChildUnlock(bool wrote) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (childLockCount_ > 0) {
        --childLockCount_;
    }
    if (wrote) {
        MarkDirtyLocked(true);
    }
}

void WrappedVolumeTexture9::SyncToGpuIfDirty() noexcept {
    if (!dirty_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    SyncToGpuIfDirtyLocked();
}

void WrappedVolumeTexture9::SyncToGpuIfDirtyLocked() noexcept {
    if (dirty_.load(std::memory_order_relaxed) && anyLockMask_ == 0 && childLockCount_ == 0 &&
        realDevice_ && sysMem_ && gpuDefault_) {
        if (needsFullDirty_) {
            sysMem_->AddDirtyBox(nullptr);
        }
        const HRESULT hr = realDevice_->UpdateTexture(sysMem_.Get(), gpuDefault_.Get());
        if (SUCCEEDED(hr)) {
            MarkCleanLocked();
        } else {
            LogManagedFailure("WrappedVolumeTexture9::UpdateTexture", hr);
        }
    }
}

// ============================================================================
// WrappedVertexBuffer9
// ============================================================================

WrappedVertexBuffer9::WrappedVertexBuffer9(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* device,
    IDirect3DVertexBuffer9* gpuBuf,
    UINT length,
    DWORD origUsage,
    DWORD fvf,
    bool isDynamicGpuBuf,
    bool canPromote)
    : realDevice_(realDevice),
      device_(device),
      gpuBuf_(gpuBuf),
      shadowCpu_(length, 0),
      length_(length),
      origUsage_(origUsage),
      fvf_(fvf),
      isDynamicGpuBuf_(isDynamicGpuBuf),
      canPromote_(canPromote) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedVertexBuffer9, IDirect3DVertexBuffer9>(detail::WrapperKind::VertexBuffer, this);
}

WrappedVertexBuffer9::~WrappedVertexBuffer9() {
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    gpuBuf_.Reset();
    realDevice_.Reset();
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) || riid == __uuidof(IDirect3DVertexBuffer9)) {
        *ppvObj = static_cast<IDirect3DVertexBuffer9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedVertexBuffer9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedVertexBuffer9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice || !device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuBuf_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuBuf_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::FreePrivateData(REFGUID refguid) {
    return gpuBuf_->FreePrivateData(refguid);
}

DWORD STDMETHODCALLTYPE WrappedVertexBuffer9::SetPriority(DWORD PriorityNew) {
    return gpuBuf_->SetPriority(PriorityNew);
}

DWORD STDMETHODCALLTYPE WrappedVertexBuffer9::GetPriority() {
    return gpuBuf_->GetPriority();
}

void STDMETHODCALLTYPE WrappedVertexBuffer9::PreLoad() {
    SyncToGpuIfDirty();
    gpuBuf_->PreLoad();
}

D3DRESOURCETYPE STDMETHODCALLTYPE WrappedVertexBuffer9::GetType() {
    return D3DRTYPE_VERTEXBUFFER;
}

void WrappedVertexBuffer9::AddDirtyRangeLocked(UINT offset, UINT size) noexcept {
    if (size == 0) {
        return;
    }
    CoalesceDirtyRange(dirtyRanges_, dirtyRangeCount_, offset, size);
    dirty_.store(true, std::memory_order_release);
    if (!deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = true;
        device_->NotifyManagedDirty();
    }
}

HRESULT WrappedVertexBuffer9::SyncToGpuIfDirtyLocked() {
    if (!dirty_.load(std::memory_order_relaxed) || dirtyRangeCount_ == 0) {
        if (dirty_.load(std::memory_order_relaxed) && dirtyRangeCount_ == 0) {
            dirty_.store(false, std::memory_order_release);
            if (deviceDirtyNotified_ && device_) {
                deviceDirtyNotified_ = false;
                device_->NotifyManagedClean();
            }
        }
        return S_OK;
    }

    if (canPromote_ && !isDynamicGpuBuf_ && uploadCount_ >= 4 &&
        activeLockCount_ == 0 && overflowLockCount_ == 0 && realDevice_) {
        ComPtr<IDirect3DVertexBuffer9> dynBuf;
        const HRESULT createHr = realDevice_->CreateVertexBuffer(
            length_, origUsage_ | D3DUSAGE_DYNAMIC, fvf_, D3DPOOL_DEFAULT, &dynBuf, nullptr);
        if (SUCCEEDED(createHr) && dynBuf) {
            const HRESULT upHr = UploadBufferShadow(dynBuf.Get(), shadowCpu_, length_, 0, length_, true);
            if (SUCCEEDED(upHr)) {
                gpuBuf_ = std::move(dynBuf);
                isDynamicGpuBuf_ = true;
                dirtyRangeCount_ = 0;
                dirty_.store(false, std::memory_order_release);
                if (deviceDirtyNotified_ && device_) {
                    deviceDirtyNotified_ = false;
                    device_->NotifyManagedClean();
                }
                ++uploadCount_;
                return S_OK;
            }
        }
        canPromote_ = false;
    }

    if (isDynamicGpuBuf_ && length_ <= kMaxDynamicFullDiscardBytes) {
        const bool singleFullRange =
            (dirtyRangeCount_ == 1 && dirtyRanges_[0].offset == 0 && dirtyRanges_[0].size == length_);
        if (!singleFullRange) {
            const HRESULT hr = UploadBufferShadow(gpuBuf_.Get(), shadowCpu_, length_, 0, length_, true);
            if (FAILED(hr)) {
                return hr;
            }
            g_dynPartialDiscardCount.fetch_add(1, std::memory_order_relaxed);
            dirtyRangeCount_ = 0;
            dirty_.store(false, std::memory_order_release);
            if (deviceDirtyNotified_ && device_) {
                deviceDirtyNotified_ = false;
                device_->NotifyManagedClean();
            }
            ++uploadCount_;
            return S_OK;
        }
    }

    for (uint32_t i = 0; i < dirtyRangeCount_; ++i) {
        const HRESULT hr = UploadBufferShadow(
            gpuBuf_.Get(), shadowCpu_, length_, dirtyRanges_[i].offset, dirtyRanges_[i].size, isDynamicGpuBuf_);
        if (FAILED(hr)) {
            return hr;
        }
    }
    dirtyRangeCount_ = 0;
    dirty_.store(false, std::memory_order_release);
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    ++uploadCount_;
    return S_OK;
}

void WrappedVertexBuffer9::SyncToGpuIfDirty() noexcept {
    if (!dirty_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    SyncToGpuIfDirtyLocked();
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::Lock(UINT OffsetToLock, UINT SizeToLock, void** ppbData, DWORD Flags) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ppbData || OffsetToLock > length_) {
        LogManagedFailure("WrappedVertexBuffer9::Lock", D3DERR_INVALIDCALL);
        return D3DERR_INVALIDCALL;
    }
    const UINT actualSize = (SizeToLock == 0) ? (length_ - OffsetToLock) : SizeToLock;
    if (actualSize > length_ - OffsetToLock) {
        LogManagedFailure("WrappedVertexBuffer9::Lock", D3DERR_INVALIDCALL);
        return D3DERR_INVALIDCALL;
    }

    *ppbData = shadowCpu_.data() + OffsetToLock;
    const bool isWrite = (Flags & D3DLOCK_READONLY) == 0 && actualSize > 0;
    if (activeLockCount_ < 16) {
        activeLocks_[activeLockCount_++] = ActiveBufferLock{ GetCurrentThreadId(), OffsetToLock, actualSize, isWrite };
    } else {
        ++overflowLockCount_;
        if (isWrite) {
            AddDirtyRangeLocked(OffsetToLock, actualSize);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::Unlock() {
    std::lock_guard<std::mutex> lock(mutex_);
    ActiveBufferLock entry{};
    if (PopBufferLock(activeLocks_, activeLockCount_, overflowLockCount_, entry)) {
        if (entry.write) {
            AddDirtyRangeLocked(entry.offset, entry.size);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedVertexBuffer9::GetDesc(D3DVERTEXBUFFER_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = gpuBuf_->GetDesc(pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = D3DPOOL_MANAGED;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

// ============================================================================
// WrappedIndexBuffer9
// ============================================================================

WrappedIndexBuffer9::WrappedIndexBuffer9(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* device,
    IDirect3DIndexBuffer9* gpuBuf,
    UINT length,
    DWORD origUsage,
    D3DFORMAT format,
    bool isDynamicGpuBuf,
    bool canPromote)
    : realDevice_(realDevice),
      device_(device),
      gpuBuf_(gpuBuf),
      shadowCpu_(length, 0),
      length_(length),
      origUsage_(origUsage),
      format_(format),
      isDynamicGpuBuf_(isDynamicGpuBuf),
      canPromote_(canPromote) {
    if (device_) {
        device_->AddInternalRef();
    }
    RegisterWrapperVtable<WrappedIndexBuffer9, IDirect3DIndexBuffer9>(detail::WrapperKind::IndexBuffer, this);
}

WrappedIndexBuffer9::~WrappedIndexBuffer9() {
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    gpuBuf_.Reset();
    realDevice_.Reset();
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) || riid == __uuidof(IDirect3DIndexBuffer9)) {
        *ppvObj = static_cast<IDirect3DIndexBuffer9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IWrappedD3D9Object) {
        *ppvObj = static_cast<IWrappedD3D9Object*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedIndexBuffer9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedIndexBuffer9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) delete this;
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice || !device_) return D3DERR_INVALIDCALL;
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::SetPrivateData(REFGUID refguid, CONST void* pData, DWORD SizeOfData, DWORD Flags) {
    return gpuBuf_->SetPrivateData(refguid, pData, SizeOfData, Flags);
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::GetPrivateData(REFGUID refguid, void* pData, DWORD* pSizeOfData) {
    return gpuBuf_->GetPrivateData(refguid, pData, pSizeOfData);
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::FreePrivateData(REFGUID refguid) {
    return gpuBuf_->FreePrivateData(refguid);
}

DWORD STDMETHODCALLTYPE WrappedIndexBuffer9::SetPriority(DWORD PriorityNew) {
    return gpuBuf_->SetPriority(PriorityNew);
}

DWORD STDMETHODCALLTYPE WrappedIndexBuffer9::GetPriority() {
    return gpuBuf_->GetPriority();
}

void STDMETHODCALLTYPE WrappedIndexBuffer9::PreLoad() {
    SyncToGpuIfDirty();
    gpuBuf_->PreLoad();
}

D3DRESOURCETYPE STDMETHODCALLTYPE WrappedIndexBuffer9::GetType() {
    return D3DRTYPE_INDEXBUFFER;
}

void WrappedIndexBuffer9::AddDirtyRangeLocked(UINT offset, UINT size) noexcept {
    if (size == 0) {
        return;
    }
    CoalesceDirtyRange(dirtyRanges_, dirtyRangeCount_, offset, size);
    dirty_.store(true, std::memory_order_release);
    if (!deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = true;
        device_->NotifyManagedDirty();
    }
}

HRESULT WrappedIndexBuffer9::SyncToGpuIfDirtyLocked() {
    if (!dirty_.load(std::memory_order_relaxed) || dirtyRangeCount_ == 0) {
        if (dirty_.load(std::memory_order_relaxed) && dirtyRangeCount_ == 0) {
            dirty_.store(false, std::memory_order_release);
            if (deviceDirtyNotified_ && device_) {
                deviceDirtyNotified_ = false;
                device_->NotifyManagedClean();
            }
        }
        return S_OK;
    }

    if (canPromote_ && !isDynamicGpuBuf_ && uploadCount_ >= 4 &&
        activeLockCount_ == 0 && overflowLockCount_ == 0 && realDevice_) {
        ComPtr<IDirect3DIndexBuffer9> dynBuf;
        const HRESULT createHr = realDevice_->CreateIndexBuffer(
            length_, origUsage_ | D3DUSAGE_DYNAMIC, format_, D3DPOOL_DEFAULT, &dynBuf, nullptr);
        if (SUCCEEDED(createHr) && dynBuf) {
            const HRESULT upHr = UploadBufferShadow(dynBuf.Get(), shadowCpu_, length_, 0, length_, true);
            if (SUCCEEDED(upHr)) {
                gpuBuf_ = std::move(dynBuf);
                isDynamicGpuBuf_ = true;
                dirtyRangeCount_ = 0;
                dirty_.store(false, std::memory_order_release);
                if (deviceDirtyNotified_ && device_) {
                    deviceDirtyNotified_ = false;
                    device_->NotifyManagedClean();
                }
                ++uploadCount_;
                return S_OK;
            }
        }
        canPromote_ = false;
    }

    if (isDynamicGpuBuf_ && length_ <= kMaxDynamicFullDiscardBytes) {
        const bool singleFullRange =
            (dirtyRangeCount_ == 1 && dirtyRanges_[0].offset == 0 && dirtyRanges_[0].size == length_);
        if (!singleFullRange) {
            const HRESULT hr = UploadBufferShadow(gpuBuf_.Get(), shadowCpu_, length_, 0, length_, true);
            if (FAILED(hr)) {
                return hr;
            }
            g_dynPartialDiscardCount.fetch_add(1, std::memory_order_relaxed);
            dirtyRangeCount_ = 0;
            dirty_.store(false, std::memory_order_release);
            if (deviceDirtyNotified_ && device_) {
                deviceDirtyNotified_ = false;
                device_->NotifyManagedClean();
            }
            ++uploadCount_;
            return S_OK;
        }
    }

    for (uint32_t i = 0; i < dirtyRangeCount_; ++i) {
        const HRESULT hr = UploadBufferShadow(
            gpuBuf_.Get(), shadowCpu_, length_, dirtyRanges_[i].offset, dirtyRanges_[i].size, isDynamicGpuBuf_);
        if (FAILED(hr)) {
            return hr;
        }
    }
    dirtyRangeCount_ = 0;
    dirty_.store(false, std::memory_order_release);
    if (deviceDirtyNotified_ && device_) {
        deviceDirtyNotified_ = false;
        device_->NotifyManagedClean();
    }
    ++uploadCount_;
    return S_OK;
}

void WrappedIndexBuffer9::SyncToGpuIfDirty() noexcept {
    if (!dirty_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    SyncToGpuIfDirtyLocked();
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::Lock(UINT OffsetToLock, UINT SizeToLock, void** ppbData, DWORD Flags) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ppbData || OffsetToLock > length_) {
        LogManagedFailure("WrappedIndexBuffer9::Lock", D3DERR_INVALIDCALL);
        return D3DERR_INVALIDCALL;
    }
    const UINT actualSize = (SizeToLock == 0) ? (length_ - OffsetToLock) : SizeToLock;
    if (actualSize > length_ - OffsetToLock) {
        LogManagedFailure("WrappedIndexBuffer9::Lock", D3DERR_INVALIDCALL);
        return D3DERR_INVALIDCALL;
    }

    *ppbData = shadowCpu_.data() + OffsetToLock;
    const bool isWrite = (Flags & D3DLOCK_READONLY) == 0 && actualSize > 0;
    if (activeLockCount_ < 16) {
        activeLocks_[activeLockCount_++] = ActiveBufferLock{ GetCurrentThreadId(), OffsetToLock, actualSize, isWrite };
    } else {
        ++overflowLockCount_;
        if (isWrite) {
            AddDirtyRangeLocked(OffsetToLock, actualSize);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::Unlock() {
    std::lock_guard<std::mutex> lock(mutex_);
    ActiveBufferLock entry{};
    if (PopBufferLock(activeLocks_, activeLockCount_, overflowLockCount_, entry)) {
        if (entry.write) {
            AddDirtyRangeLocked(entry.offset, entry.size);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedIndexBuffer9::GetDesc(D3DINDEXBUFFER_DESC* pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    const HRESULT hr = gpuBuf_->GetDesc(pDesc);
    if (SUCCEEDED(hr)) {
        pDesc->Pool = D3DPOOL_MANAGED;
        pDesc->Usage = origUsage_;
    }
    return hr;
}

// ============================================================================
// Factory Functions
// ============================================================================

HRESULT CreateManagedTexture(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format,
    IDirect3DTexture9** ppTexture, HANDLE* pSharedHandle) {
    if (!realDevice || !ppTexture) return D3DERR_INVALIDCALL;
    *ppTexture = nullptr;

    const UINT sysLevels = (Usage & D3DUSAGE_AUTOGENMIPMAP) ? 1u : Levels;
    ComPtr<IDirect3DTexture9> sysMem;
    HRESULT hr = realDevice->CreateTexture(
        Width, Height, sysLevels, SysMemUsageFromManaged(Usage), Format, D3DPOOL_SYSTEMMEM, &sysMem, nullptr);
    if (FAILED(hr) || !sysMem) {
        HR_LOG(hr, "CreateManagedTexture(SYSTEMMEM)");
        return hr;
    }

    ComPtr<IDirect3DTexture9> gpuDefault;
    hr = realDevice->CreateTexture(
        Width, Height, Levels, GpuDefaultUsageFromManaged(Usage), Format, D3DPOOL_DEFAULT, &gpuDefault, pSharedHandle);
    if (FAILED(hr) || !gpuDefault) {
        HR_LOG(hr, "CreateManagedTexture(DEFAULT)");
        return hr;
    }

    *ppTexture = new WrappedTexture9(realDevice, wrappedDevice, sysMem.Get(), gpuDefault.Get(), Usage);
    return S_OK;
}

HRESULT CreateManagedCubeTexture(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format,
    IDirect3DCubeTexture9** ppCubeTexture, HANDLE* pSharedHandle) {
    if (!realDevice || !ppCubeTexture) return D3DERR_INVALIDCALL;
    *ppCubeTexture = nullptr;

    const UINT sysLevels = (Usage & D3DUSAGE_AUTOGENMIPMAP) ? 1u : Levels;
    ComPtr<IDirect3DCubeTexture9> sysMem;
    HRESULT hr = realDevice->CreateCubeTexture(
        EdgeLength, sysLevels, SysMemUsageFromManaged(Usage), Format, D3DPOOL_SYSTEMMEM, &sysMem, nullptr);
    if (FAILED(hr) || !sysMem) {
        HR_LOG(hr, "CreateManagedCubeTexture(SYSTEMMEM)");
        return hr;
    }

    ComPtr<IDirect3DCubeTexture9> gpuDefault;
    hr = realDevice->CreateCubeTexture(
        EdgeLength, Levels, GpuDefaultUsageFromManaged(Usage), Format, D3DPOOL_DEFAULT, &gpuDefault, pSharedHandle);
    if (FAILED(hr) || !gpuDefault) {
        HR_LOG(hr, "CreateManagedCubeTexture(DEFAULT)");
        return hr;
    }

    *ppCubeTexture = new WrappedCubeTexture9(realDevice, wrappedDevice, sysMem.Get(), gpuDefault.Get(), Usage);
    return S_OK;
}

HRESULT CreateManagedVolumeTexture(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format,
    IDirect3DVolumeTexture9** ppVolumeTexture, HANDLE* pSharedHandle) {
    if (!realDevice || !ppVolumeTexture) return D3DERR_INVALIDCALL;
    *ppVolumeTexture = nullptr;

    const UINT sysLevels = (Usage & D3DUSAGE_AUTOGENMIPMAP) ? 1u : Levels;
    ComPtr<IDirect3DVolumeTexture9> sysMem;
    HRESULT hr = realDevice->CreateVolumeTexture(
        Width, Height, Depth, sysLevels, SysMemUsageFromManaged(Usage), Format, D3DPOOL_SYSTEMMEM, &sysMem, nullptr);
    if (FAILED(hr) || !sysMem) {
        HR_LOG(hr, "CreateManagedVolumeTexture(SYSTEMMEM)");
        return hr;
    }

    ComPtr<IDirect3DVolumeTexture9> gpuDefault;
    hr = realDevice->CreateVolumeTexture(
        Width, Height, Depth, Levels, GpuDefaultUsageFromManaged(Usage), Format, D3DPOOL_DEFAULT, &gpuDefault, pSharedHandle);
    if (FAILED(hr) || !gpuDefault) {
        HR_LOG(hr, "CreateManagedVolumeTexture(DEFAULT)");
        return hr;
    }

    *ppVolumeTexture = new WrappedVolumeTexture9(realDevice, wrappedDevice, sysMem.Get(), gpuDefault.Get(), Usage);
    return S_OK;
}

HRESULT CreateManagedVertexBuffer(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Length, DWORD Usage, DWORD FVF,
    IDirect3DVertexBuffer9** ppVertexBuffer, HANDLE* pSharedHandle) {
    if (!realDevice || !ppVertexBuffer) return D3DERR_INVALIDCALL;
    *ppVertexBuffer = nullptr;

    const DWORD staticUsage = Usage & ~D3DUSAGE_DYNAMIC;
    bool isDynamic = false;
    ComPtr<IDirect3DVertexBuffer9> gpuBuf;
    HRESULT hr = realDevice->CreateVertexBuffer(
        Length, staticUsage, FVF, D3DPOOL_DEFAULT, &gpuBuf, pSharedHandle);
    if (FAILED(hr) || !gpuBuf) {
        hr = realDevice->CreateVertexBuffer(
            Length, Usage | D3DUSAGE_DYNAMIC, FVF, D3DPOOL_DEFAULT, &gpuBuf, pSharedHandle);
        if (FAILED(hr) || !gpuBuf) {
            HR_LOG(hr, "CreateManagedVertexBuffer(DEFAULT)");
            return hr;
        }
        isDynamic = true;
    }

    const bool canPromote = (!isDynamic && pSharedHandle == nullptr);
    *ppVertexBuffer = new WrappedVertexBuffer9(
        realDevice, wrappedDevice, gpuBuf.Get(), Length, Usage, FVF, isDynamic, canPromote);
    return S_OK;
}

HRESULT CreateManagedIndexBuffer(
    IDirect3DDevice9Ex* realDevice,
    WrappedDevice9* wrappedDevice,
    UINT Length, DWORD Usage, D3DFORMAT Format,
    IDirect3DIndexBuffer9** ppIndexBuffer, HANDLE* pSharedHandle) {
    if (!realDevice || !ppIndexBuffer) return D3DERR_INVALIDCALL;
    *ppIndexBuffer = nullptr;

    const DWORD staticUsage = Usage & ~D3DUSAGE_DYNAMIC;
    bool isDynamic = false;
    ComPtr<IDirect3DIndexBuffer9> gpuBuf;
    HRESULT hr = realDevice->CreateIndexBuffer(
        Length, staticUsage, Format, D3DPOOL_DEFAULT, &gpuBuf, pSharedHandle);
    if (FAILED(hr) || !gpuBuf) {
        hr = realDevice->CreateIndexBuffer(
            Length, Usage | D3DUSAGE_DYNAMIC, Format, D3DPOOL_DEFAULT, &gpuBuf, pSharedHandle);
        if (FAILED(hr) || !gpuBuf) {
            HR_LOG(hr, "CreateManagedIndexBuffer(DEFAULT)");
            return hr;
        }
        isDynamic = true;
    }

    const bool canPromote = (!isDynamic && pSharedHandle == nullptr);
    *ppIndexBuffer = new WrappedIndexBuffer9(
        realDevice, wrappedDevice, gpuBuf.Get(), Length, Usage, Format, isDynamic, canPromote);
    return S_OK;
}

uint32_t ConsumeDynamicPartialDiscardCount() noexcept {
    return g_dynPartialDiscardCount.exchange(0, std::memory_order_relaxed);
}

} // namespace bridge
