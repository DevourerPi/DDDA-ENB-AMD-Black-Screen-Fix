#pragma once

#include "bridge/common.h"

#include <d3d9.h>
#include <atomic>

namespace bridge {

class WrappedDevice9;

class WrappedSwapChain9 final : public IDirect3DSwapChain9Ex {
public:
    WrappedSwapChain9(IDirect3DSwapChain9* real, WrappedDevice9* device, bool isPrimary);
    ~WrappedSwapChain9();

    IDirect3DSwapChain9* GetReal() const noexcept { return real_.Get(); }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObj) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DSwapChain9
    HRESULT STDMETHODCALLTYPE Present(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9* pDestSurface) override;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT iBackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface9** ppBackBuffer) override;
    HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS* pRasterStatus) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* pMode) override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** ppDevice) override;
    HRESULT STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS* pPresentationParameters) override;

    // IDirect3DSwapChain9Ex
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) override;
    HRESULT STDMETHODCALLTYPE GetPresentStats(D3DPRESENTSTATS* pPresentationStatistics) override;
    HRESULT STDMETHODCALLTYPE GetDisplayModeEx(D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) override;

private:
    std::atomic<ULONG> refCount_{1};
    ComPtr<IDirect3DSwapChain9> real_;
    ComPtr<IDirect3DSwapChain9Ex> realEx_;
    WrappedDevice9* device_ = nullptr;
    bool isPrimary_ = false;
};

} // namespace bridge
