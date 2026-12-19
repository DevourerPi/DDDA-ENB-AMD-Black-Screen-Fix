#include "d3d9_wrapper/wrapped_swapchain.h"
#include "d3d9_wrapper/wrapped_device.h"
#include "d3d9_wrapper/unwrap_iid.h"
#include "bridge/logger.h"

#include <atomic>

namespace {
std::atomic<uint32_t> g_swapChainErrCount{0};
void LogSwapChainFailure(const char* method, HRESULT hr) {
    if (FAILED(hr) && g_swapChainErrCount.fetch_add(1, std::memory_order_relaxed) < 128) {
        bridge::Logger::Error("%s failed: HRESULT=0x%08X", method, static_cast<unsigned int>(hr));
    }
}
} // namespace

namespace bridge {

WrappedSwapChain9::WrappedSwapChain9(IDirect3DSwapChain9* real, WrappedDevice9* device, bool isPrimary)
    : real_(real), device_(device), isPrimary_(isPrimary) {
    if (real_) {
        real_.As(&realEx_);
    }
    if (device_) {
        device_->AddInternalRef();
    }
}

WrappedSwapChain9::~WrappedSwapChain9() {
    realEx_.Reset();
    real_.Reset();
    if (device_) {
        device_->ReleaseInternalRef();
        device_ = nullptr;
    }
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) {
        return E_POINTER;
    }
    *ppvObj = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DSwapChain9)) {
        *ppvObj = static_cast<IDirect3DSwapChain9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == __uuidof(IDirect3DSwapChain9Ex) && realEx_ && device_ && device_->IsExposedAsEx()) {
        *ppvObj = static_cast<IDirect3DSwapChain9Ex*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedSwapChain9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedSwapChain9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) {
        delete this;
    }
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::Present(
    CONST RECT* pSourceRect,
    CONST RECT* pDestRect,
    HWND hDestWindowOverride,
    CONST RGNDATA* pDirtyRegion,
    DWORD dwFlags) {
    if (isPrimary_ && device_ && device_->IsBridgeActive()) {
        return device_->PresentBridged(pSourceRect, pDestRect);
    }
    return real_->Present(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetFrontBufferData(IDirect3DSurface9* pDestSurface) {
    const HRESULT hr = real_->GetFrontBufferData(UnwrapD3D9SysMem(pDestSurface));
    if (SUCCEEDED(hr)) {
        NotifySysMemWritten(pDestSurface);
    } else {
        LogSwapChainFailure("WrappedSwapChain9::GetFrontBufferData", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetBackBuffer(UINT iBackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface9** ppBackBuffer) {
    const HRESULT hr = real_->GetBackBuffer(iBackBuffer, Type, ppBackBuffer);
    if (SUCCEEDED(hr)) {
        if (ppBackBuffer && *ppBackBuffer) {
            RegisterNativeD3D9Vtable(*ppBackBuffer);
        }
    } else {
        LogSwapChainFailure("WrappedSwapChain9::GetBackBuffer", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetRasterStatus(D3DRASTER_STATUS* pRasterStatus) {
    const HRESULT hr = real_->GetRasterStatus(pRasterStatus);
    if (FAILED(hr)) {
        LogSwapChainFailure("WrappedSwapChain9::GetRasterStatus", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetDisplayMode(D3DDISPLAYMODE* pMode) {
    const HRESULT hr = real_->GetDisplayMode(pMode);
    if (FAILED(hr)) {
        LogSwapChainFailure("WrappedSwapChain9::GetDisplayMode", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetDevice(IDirect3DDevice9** ppDevice) {
    if (!ppDevice) {
        return D3DERR_INVALIDCALL;
    }
    if (!device_) {
        *ppDevice = nullptr;
        return D3DERR_INVALIDCALL;
    }
    *ppDevice = static_cast<IDirect3DDevice9*>(device_);
    device_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetPresentParameters(D3DPRESENT_PARAMETERS* pPresentationParameters) {
    if (device_ && device_->IsBridgeActive() && pPresentationParameters) {
        *pPresentationParameters = device_->GetGamePresentParameters();
        return S_OK;
    }
    return real_->GetPresentParameters(pPresentationParameters);
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetLastPresentCount(UINT* pLastPresentCount) {
    return realEx_ ? realEx_->GetLastPresentCount(pLastPresentCount) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetPresentStats(D3DPRESENTSTATS* pPresentationStatistics) {
    return realEx_ ? realEx_->GetPresentStats(pPresentationStatistics) : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE WrappedSwapChain9::GetDisplayModeEx(D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) {
    return realEx_ ? realEx_->GetDisplayModeEx(pMode, pRotation) : D3DERR_INVALIDCALL;
}

} // namespace bridge
