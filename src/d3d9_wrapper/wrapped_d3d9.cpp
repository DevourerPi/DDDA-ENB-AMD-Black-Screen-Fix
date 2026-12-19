#include "d3d9_wrapper/wrapped_d3d9.h"
#include "d3d9_wrapper/wrapped_device.h"
#include "bridge/config.h"
#include "bridge/logger.h"
#include "dx11_bridge/dx11_presenter.h"
#include "dx11_bridge/gpu_sync.h"
#include "window/dummy_window.h"
#include "window/window_mode.h"

#include <atomic>

namespace bridge {

namespace {

std::atomic<uint32_t> g_d3d9ErrCount{0};

void LogD3D9UnexpectedFailure(const char* method, HRESULT hr) {
    if (FAILED(hr) && hr != D3DERR_NOTAVAILABLE &&
        g_d3d9ErrCount.fetch_add(1, std::memory_order_relaxed) < 128) {
        Logger::Error("%s failed: HRESULT=0x%08X", method, static_cast<unsigned int>(hr));
    }
}

} // namespace

WrappedDirect3D9::WrappedDirect3D9(IDirect3D9Ex* realEx, bool exposedAsEx)
    : real_(realEx), exposedAsEx_(exposedAsEx) {
}

WrappedDirect3D9::~WrappedDirect3D9() {
    real_.Reset();
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) {
        return E_POINTER;
    }
    *ppvObj = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3D9)) {
        *ppvObj = static_cast<IDirect3D9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == __uuidof(IDirect3D9Ex) && (exposedAsEx_ || GetConfig().ExposeD3D9ExToGame)) {
        *ppvObj = static_cast<IDirect3D9Ex*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedDirect3D9::AddRef() {
    return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedDirect3D9::Release() {
    const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) {
        delete this;
    }
    return count;
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::RegisterSoftwareDevice(void* pInitializeFunction) {
    return real_->RegisterSoftwareDevice(pInitializeFunction);
}

UINT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterCount() {
    return real_->GetAdapterCount();
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterIdentifier(UINT Adapter, DWORD Flags, D3DADAPTER_IDENTIFIER9* pIdentifier) {
    return real_->GetAdapterIdentifier(Adapter, Flags, pIdentifier);
}

UINT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterModeCount(UINT Adapter, D3DFORMAT Format) {
    return real_->GetAdapterModeCount(Adapter, Format);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::EnumAdapterModes(UINT Adapter, D3DFORMAT Format, UINT Mode, D3DDISPLAYMODE* pMode) {
    return real_->EnumAdapterModes(Adapter, Format, Mode, pMode);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterDisplayMode(UINT Adapter, D3DDISPLAYMODE* pMode) {
    return real_->GetAdapterDisplayMode(Adapter, pMode);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CheckDeviceType(UINT Adapter, D3DDEVTYPE DevType, D3DFORMAT AdapterFormat, D3DFORMAT BackBufferFormat, BOOL bWindowed) {
    const HRESULT hr = real_->CheckDeviceType(Adapter, DevType, AdapterFormat, BackBufferFormat, bWindowed);
    LogD3D9UnexpectedFailure("WrappedDirect3D9::CheckDeviceType", hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CheckDeviceFormat(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, DWORD Usage, D3DRESOURCETYPE RType, D3DFORMAT CheckFormat) {
    const HRESULT hr = real_->CheckDeviceFormat(Adapter, DeviceType, AdapterFormat, Usage, RType, CheckFormat);
    LogD3D9UnexpectedFailure("WrappedDirect3D9::CheckDeviceFormat", hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CheckDeviceMultiSampleType(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SurfaceFormat, BOOL Windowed, D3DMULTISAMPLE_TYPE MultiSampleType, DWORD* pQualityLevels) {
    const HRESULT hr = real_->CheckDeviceMultiSampleType(Adapter, DeviceType, SurfaceFormat, Windowed, MultiSampleType, pQualityLevels);
    LogD3D9UnexpectedFailure("WrappedDirect3D9::CheckDeviceMultiSampleType", hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CheckDepthStencilMatch(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, D3DFORMAT RenderTargetFormat, D3DFORMAT DepthStencilFormat) {
    const HRESULT hr = real_->CheckDepthStencilMatch(Adapter, DeviceType, AdapterFormat, RenderTargetFormat, DepthStencilFormat);
    LogD3D9UnexpectedFailure("WrappedDirect3D9::CheckDepthStencilMatch", hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CheckDeviceFormatConversion(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SourceFormat, D3DFORMAT TargetFormat) {
    const HRESULT hr = real_->CheckDeviceFormatConversion(Adapter, DeviceType, SourceFormat, TargetFormat);
    LogD3D9UnexpectedFailure("WrappedDirect3D9::CheckDeviceFormatConversion", hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::GetDeviceCaps(UINT Adapter, D3DDEVTYPE DeviceType, D3DCAPS9* pCaps) {
    return real_->GetDeviceCaps(Adapter, DeviceType, pCaps);
}

HMONITOR STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterMonitor(UINT Adapter) {
    return real_->GetAdapterMonitor(Adapter);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CreateDevice(
    UINT Adapter,
    D3DDEVTYPE DeviceType,
    HWND hFocusWindow,
    DWORD BehaviorFlags,
    D3DPRESENT_PARAMETERS* pPresentationParameters,
    IDirect3DDevice9** ppReturnedDeviceInterface) {
    if (!ppReturnedDeviceInterface) {
        return D3DERR_INVALIDCALL;
    }
    *ppReturnedDeviceInterface = nullptr;

    IDirect3DDevice9Ex* deviceEx = nullptr;
    const HRESULT hr = CreateDeviceInternal(
        Adapter,
        DeviceType,
        hFocusWindow,
        BehaviorFlags,
        pPresentationParameters,
        nullptr,
        false,
        &deviceEx);
    if (SUCCEEDED(hr) && deviceEx) {
        *ppReturnedDeviceInterface = static_cast<IDirect3DDevice9*>(deviceEx);
    }
    return hr;
}

UINT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterModeCountEx(UINT Adapter, CONST D3DDISPLAYMODEFILTER* pFilter) {
    return real_->GetAdapterModeCountEx(Adapter, pFilter);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::EnumAdapterModesEx(UINT Adapter, CONST D3DDISPLAYMODEFILTER* pFilter, UINT Mode, D3DDISPLAYMODEEX* pMode) {
    return real_->EnumAdapterModesEx(Adapter, pFilter, Mode, pMode);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterDisplayModeEx(UINT Adapter, D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) {
    return real_->GetAdapterDisplayModeEx(Adapter, pMode, pRotation);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::CreateDeviceEx(
    UINT Adapter,
    D3DDEVTYPE DeviceType,
    HWND hFocusWindow,
    DWORD BehaviorFlags,
    D3DPRESENT_PARAMETERS* pPresentationParameters,
    D3DDISPLAYMODEEX* pFullscreenDisplayMode,
    IDirect3DDevice9Ex** ppReturnedDeviceInterface) {
    return CreateDeviceInternal(
        Adapter,
        DeviceType,
        hFocusWindow,
        BehaviorFlags,
        pPresentationParameters,
        pFullscreenDisplayMode,
        true,
        ppReturnedDeviceInterface);
}

HRESULT STDMETHODCALLTYPE WrappedDirect3D9::GetAdapterLUID(UINT Adapter, LUID* pLUID) {
    return real_->GetAdapterLUID(Adapter, pLUID);
}

HRESULT WrappedDirect3D9::CreateDeviceInternal(
    UINT Adapter,
    D3DDEVTYPE DeviceType,
    HWND hFocusWindow,
    DWORD BehaviorFlags,
    D3DPRESENT_PARAMETERS* pPP,
    D3DDISPLAYMODEEX* pFullscreenDisplayMode,
    bool isExCall,
    IDirect3DDevice9Ex** ppReturnedDeviceInterface) {
    if (!ppReturnedDeviceInterface) {
        return D3DERR_INVALIDCALL;
    }
    *ppReturnedDeviceInterface = nullptr;

    if (!pPP) {
        return D3DERR_INVALIDCALL;
    }

    const auto& cfg = GetConfig();
    HWND gameHwnd = pPP->hDeviceWindow ? pPP->hDeviceWindow : hFocusWindow;

    Logger::Info(
        "%s params: Adapter=%u, DevType=%u, Flags=0x%08X, BB=%ux%u, Fmt=%u, BBCount=%u, MSAA=%u(Q=%lu), Swap=%u, Windowed=%d, AutoDS=%d(Fmt=%u), PPFlags=0x%08X, Hz=%u, Interval=0x%08X",
        isExCall ? "CreateDeviceEx" : "CreateDevice",
        Adapter,
        static_cast<unsigned int>(DeviceType),
        static_cast<unsigned int>(BehaviorFlags),
        pPP->BackBufferWidth,
        pPP->BackBufferHeight,
        static_cast<unsigned int>(pPP->BackBufferFormat),
        pPP->BackBufferCount,
        static_cast<unsigned int>(pPP->MultiSampleType),
        static_cast<unsigned long>(pPP->MultiSampleQuality),
        static_cast<unsigned int>(pPP->SwapEffect),
        pPP->Windowed ? 1 : 0,
        pPP->EnableAutoDepthStencil ? 1 : 0,
        static_cast<unsigned int>(pPP->AutoDepthStencilFormat),
        static_cast<unsigned int>(pPP->Flags),
        pPP->FullScreen_RefreshRateInHz,
        static_cast<unsigned int>(pPP->PresentationInterval));

    UINT targetW = pPP->BackBufferWidth;
    UINT targetH = pPP->BackBufferHeight;
    if (IsWindow(gameHwnd)) {
        QueryClientSize(gameHwnd, targetW, targetH, targetW, targetH);
    }

    const UINT checkW = (pPP->BackBufferWidth != 0) ? pPP->BackBufferWidth : targetW;
    const UINT checkH = (pPP->BackBufferHeight != 0) ? pPP->BackBufferHeight : targetH;

    auto createPassthrough = [&]() -> HRESULT {
        Logger::Info("Creating passthrough device (EnableBridge=%s, size=%ux%u, hwnd=0x%p)",
                     cfg.EnableBridge ? "true" : "false", checkW, checkH, static_cast<void*>(gameHwnd));
        ComPtr<IDirect3DDevice9Ex> realDevEx;
        HRESULT hr = S_OK;
        if (isExCall) {
            hr = real_->CreateDeviceEx(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPP, pFullscreenDisplayMode, &realDevEx);
        } else {
            ComPtr<IDirect3DDevice9> realDev;
            hr = real_->CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPP, &realDev);
            if (SUCCEEDED(hr) && realDev) {
                hr = realDev.As(&realDevEx);
            }
        }
        if (FAILED(hr) || !realDevEx) {
            HR_LOG(hr, isExCall ? "IDirect3D9Ex::CreateDeviceEx(passthrough)" : "IDirect3D9Ex::CreateDevice(passthrough)");
            return hr;
        }
        BridgedDeviceInit init;
        init.realDevice = realDevEx;
        init.parentD3D9 = this;
        init.exposedAsEx = exposedAsEx_ || isExCall;
        init.bridgeActive = false;
        init.gameHwnd = gameHwnd;
        init.origBehaviorFlags = BehaviorFlags;
        init.gamePP = *pPP;
        *ppReturnedDeviceInterface = new WrappedDevice9(std::move(init));
        return S_OK;
    };

    if (!cfg.EnableBridge || !IsWindow(gameHwnd) ||
        checkW < cfg.MinBridgeWidth || checkH < cfg.MinBridgeHeight) {
        return createPassthrough();
    }

    LUID adapterLuid{};
    HRESULT hr = real_->GetAdapterLUID(Adapter, &adapterLuid);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDirect3D9Ex::GetAdapterLUID");
        return createPassthrough();
    }

    // Apply borderless fullscreen BEFORE SwapChain creation so DWM enters Independent Flip cleanly.
    UINT swapW = checkW;
    UINT swapH = checkH;
    SavedWindowState savedWinState{};
    const bool useExclusiveFs = (!pPP->Windowed && !cfg.ForceBorderlessFullscreen);
    if (!pPP->Windowed && cfg.ForceBorderlessFullscreen) {
        ApplyBorderlessFullscreen(gameHwnd, swapW, swapH, &savedWinState);
    } else {
        QueryClientSize(gameHwnd, checkW, checkH, swapW, swapH);
    }

    // Step 5: Initialize DX11Presenter on gameHwnd FIRST so AMD Adrenalin classifies the process as DX11.
    auto presenter = std::make_unique<DX11Presenter>();
    PresenterDesc pdesc{};
    pdesc.targetHwnd = gameHwnd;
    pdesc.adapterLuid = adapterLuid;
    pdesc.width = swapW;
    pdesc.height = swapH;
    pdesc.bufferCount = cfg.BufferCount;
    pdesc.maxFrameLatency = cfg.MaxFrameLatency;
    pdesc.allowTearing = cfg.AllowTearing;
    pdesc.forceVsyncOff = cfg.ForceVsyncOff;
    pdesc.forceShaderPath = (cfg.PresentPath == PresentPathMode::Shader);
    pdesc.exclusiveFullscreen = useExclusiveFs;

    hr = presenter->Initialize(pdesc);
    if (FAILED(hr)) {
        Logger::Error("DX11Presenter::Initialize failed (0x%08X); falling back to passthrough D3D9",
                      static_cast<unsigned int>(hr));
        presenter.reset();
        return createPassthrough();
    }

    // Step 6: Create hidden 1x1 DummyWindow and real D3D9Ex device bound to dummyHwnd.
    auto dummyWin = std::make_unique<DummyWindow>();
    if (!dummyWin->Create()) {
        presenter->Shutdown();
        return createPassthrough();
    }

    D3DPRESENT_PARAMETERS dummyPP = *pPP;
    if (dummyPP.BackBufferWidth == 0) dummyPP.BackBufferWidth = swapW;
    if (dummyPP.BackBufferHeight == 0) dummyPP.BackBufferHeight = swapH;
    dummyPP.Windowed = TRUE;
    dummyPP.hDeviceWindow = dummyWin->Hwnd();
    dummyPP.SwapEffect = D3DSWAPEFFECT_DISCARD;
    dummyPP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    dummyPP.FullScreen_RefreshRateInHz = 0;
    if (cfg.UpgradeX8R8G8B8ToA8R8G8B8 &&
        (dummyPP.BackBufferFormat == D3DFMT_X8R8G8B8 || dummyPP.BackBufferFormat == D3DFMT_UNKNOWN)) {
        dummyPP.BackBufferFormat = D3DFMT_A8R8G8B8;
    }

    HWND effectiveFocusHwnd = hFocusWindow ? hFocusWindow : gameHwnd;
    const DWORD effectiveBehaviorFlags = cfg.ForceMultithreadedDevice ? (BehaviorFlags | D3DCREATE_MULTITHREADED) : BehaviorFlags;
    ComPtr<IDirect3DDevice9Ex> realDeviceEx;
    hr = real_->CreateDeviceEx(
        Adapter,
        DeviceType,
        effectiveFocusHwnd,
        effectiveBehaviorFlags,
        &dummyPP,
        nullptr,
        &realDeviceEx);
    if (FAILED(hr) || !realDeviceEx) {
        HR_LOG(hr, "IDirect3D9Ex::CreateDeviceEx(bridged)");
        presenter->Shutdown();
        return hr;
    }

    // Step 7: Create zero-copy shared surface and bind into DX11Presenter.
    ComPtr<IDirect3DSurface9> realBackBuffer9;
    hr = realDeviceEx->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &realBackBuffer9);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDirect3DDevice9Ex::GetBackBuffer");
        presenter->Shutdown();
        return hr;
    }

    D3DSURFACE_DESC bbDesc{};
    hr = realBackBuffer9->GetDesc(&bbDesc);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDirect3DSurface9::GetDesc");
        presenter->Shutdown();
        return hr;
    }

    ComPtr<IDirect3DTexture9> sharedTex9[kSharedRingSize];
    ComPtr<IDirect3DSurface9> sharedSurf9[kSharedRingSize];
    HANDLE sharedHandles[kSharedRingSize]{};

    for (uint32_t i = 0; i < kSharedRingSize; ++i) {
        hr = realDeviceEx->CreateTexture(
            bbDesc.Width,
            bbDesc.Height,
            1,
            D3DUSAGE_RENDERTARGET,
            D3DFMT_A8R8G8B8,
            D3DPOOL_DEFAULT,
            &sharedTex9[i],
            &sharedHandles[i]);
        if (FAILED(hr) || !sharedHandles[i]) {
            HR_LOG(hr, "IDirect3DDevice9Ex::CreateTexture(Shared)");
            presenter->Shutdown();
            return FAILED(hr) ? hr : E_FAIL;
        }

        hr = sharedTex9[i]->GetSurfaceLevel(0, &sharedSurf9[i]);
        if (FAILED(hr)) {
            HR_LOG(hr, "IDirect3DTexture9::GetSurfaceLevel");
            presenter->Shutdown();
            return hr;
        }
    }

    hr = presenter->BindSharedTextures(sharedHandles, kSharedRingSize, bbDesc.Width, bbDesc.Height);
    if (FAILED(hr)) {
        presenter->Shutdown();
        return hr;
    }

    auto gpuSync = std::make_unique<GpuSync>();
    hr = gpuSync->Initialize(realDeviceEx.Get(), kSharedRingSize);
    if (FAILED(hr)) {
        presenter->Shutdown();
        return hr;
    }

    pPP->BackBufferWidth = bbDesc.Width;
    pPP->BackBufferHeight = bbDesc.Height;
    if (pPP->BackBufferCount == 0) {
        pPP->BackBufferCount = (dummyPP.BackBufferCount > 0) ? dummyPP.BackBufferCount : 1u;
    }
    if (pPP->BackBufferFormat == D3DFMT_UNKNOWN) {
        pPP->BackBufferFormat = bbDesc.Format;
    }

    BridgedDeviceInit init;
    init.realDevice = realDeviceEx;
    init.parentD3D9 = this;
    init.exposedAsEx = exposedAsEx_ || isExCall;
    init.bridgeActive = true;
    init.exclusiveFullscreen = useExclusiveFs;
    init.gameHwnd = gameHwnd;
    init.origBehaviorFlags = BehaviorFlags;
    init.gamePP = *pPP;
    init.dummyPP = dummyPP;
    init.syncIntervalFromGame = (pPP->PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE) ? 0u : 1u;
    init.savedWinState = savedWinState;
    init.dummyWindow = std::move(dummyWin);
    init.presenter = std::move(presenter);
    init.gpuSync = std::move(gpuSync);
    init.realBackBuffer9 = realBackBuffer9;
    for (uint32_t i = 0; i < kSharedRingSize; ++i) {
        init.sharedTex9[i] = sharedTex9[i];
        init.sharedSurf9[i] = sharedSurf9[i];
    }

    *ppReturnedDeviceInterface = new WrappedDevice9(std::move(init));
    Logger::Info("Bridged D3D9Ex->DX11 device ready (BackBuffer=%ux%u, SwapChain=%ux%u, MSAA=%u)",
                 bbDesc.Width, bbDesc.Height, swapW, swapH, static_cast<unsigned int>(bbDesc.MultiSampleType));
    return S_OK;
}

} // namespace bridge
