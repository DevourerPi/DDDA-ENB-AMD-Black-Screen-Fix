#include "d3d9_wrapper/wrapped_device.h"
#include "d3d9_wrapper/wrapped_d3d9.h"
#include "d3d9_wrapper/wrapped_swapchain.h"
#include "d3d9_wrapper/managed_pool.h"
#include "d3d9_wrapper/unwrap_iid.h"
#include "bridge/amd_fix.h"
#include "bridge/config.h"
#include "bridge/logger.h"
#include "window/window_mode.h"

#include <intrin.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <vector>

namespace bridge {

namespace {

std::atomic<uint32_t> g_deviceErrCount{0};

void LogDeviceFailure(const char* method, HRESULT hr) {
    if (FAILED(hr) && g_deviceErrCount.fetch_add(1, std::memory_order_relaxed) < 128) {
        Logger::Error("%s failed: HRESULT=0x%08X", method, static_cast<unsigned int>(hr));
    }
}

void LogDeviceFailureFmt(HRESULT hr, const char* fmt, ...) {
    if (SUCCEEDED(hr)) {
        return;
    }
    if (g_deviceErrCount.fetch_add(1, std::memory_order_relaxed) >= 128) {
        return;
    }
    char detail[512];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(detail, sizeof(detail), fmt, args);
    va_end(args);
    detail[sizeof(detail) - 1] = '\0';
    Logger::Error("%s -> HRESULT=0x%08X", (n > 0) ? detail : "<unknown>", static_cast<unsigned int>(hr));
}

template <bridge::detail::WrapperKind Kind, typename T>
inline T* UnwrapTrackableExact(T* obj, bool& outIsWrapped) noexcept {
    if (!obj) {
        outIsWrapped = false;
        return nullptr;
    }
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedExact<Kind>(obj)) {
        fast->SyncToGpuIfDirty();
        outIsWrapped = true;
        return static_cast<T*>(fast->GetRealObject());
    }
    if (bridge::detail::IsKnownNativeVtable(obj)) {
        outIsWrapped = false;
        return obj;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(obj->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        wrapped->SyncToGpuIfDirty();
        T* realObj = static_cast<T*>(wrapped->GetRealObject());
        wrapped->Release();
        outIsWrapped = true;
        return realObj;
    }
    outIsWrapped = false;
    return obj;
}

inline IDirect3DBaseTexture9* UnwrapTrackableTexture(IDirect3DBaseTexture9* obj, bool& outIsWrapped) noexcept {
    if (!obj) {
        outIsWrapped = false;
        return nullptr;
    }
    if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedTextureFast(obj)) {
        fast->SyncToGpuIfDirty();
        outIsWrapped = true;
        return static_cast<IDirect3DBaseTexture9*>(fast->GetRealObject());
    }
    if (bridge::detail::IsKnownNativeVtable(obj)) {
        outIsWrapped = false;
        return obj;
    }
    IWrappedD3D9Object* wrapped = nullptr;
    if (SUCCEEDED(obj->QueryInterface(IID_IWrappedD3D9Object, reinterpret_cast<void**>(&wrapped))) && wrapped) {
        wrapped->SyncToGpuIfDirty();
        auto* realObj = static_cast<IDirect3DBaseTexture9*>(wrapped->GetRealObject());
        wrapped->Release();
        outIsWrapped = true;
        return realObj;
    }
    outIsWrapped = false;
    return obj;
}

} // namespace

WrappedDevice9::WrappedDevice9(BridgedDeviceInit&& init)
    : real_(std::move(init.realDevice)),
      parentD3D9_(init.parentD3D9),
      exposedAsEx_(init.exposedAsEx),
      bridgeActive_(init.bridgeActive),
      exclusiveFullscreen_(init.exclusiveFullscreen),
      filterInvalidRenderStates_(GetConfig().FilterInvalidRenderStates),
      gameHwnd_(init.gameHwnd),
      origBehaviorFlags_(init.origBehaviorFlags),
      gamePP_(init.gamePP),
      dummyPP_(init.dummyPP),
      syncIntervalFromGame_(init.syncIntervalFromGame),
      savedWinState_(init.savedWinState),
      dummyWindow_(std::move(init.dummyWindow)),
      presenter_(std::move(init.presenter)),
      gpuSync_(std::move(init.gpuSync)),
      realBackBuffer9_(std::move(init.realBackBuffer9)) {
    for (uint32_t i = 0; i < kSharedRingSize; ++i) {
        sharedTex9_[i] = std::move(init.sharedTex9[i]);
        sharedSurf9_[i] = std::move(init.sharedSurf9[i]);
    }
    if (realBackBuffer9_) {
        RegisterNativeD3D9Vtable(realBackBuffer9_.Get());
    }
    if (sharedSurf9_[0]) {
        RegisterNativeD3D9Vtable(sharedSurf9_[0].Get());
    }
    framePacer_.Initialize();
    QueryPerformanceFrequency(&qpcFreq_);
    if (bridgeActive_) {
        UpdateEffectiveTargetFps();
    }
}

WrappedDevice9::~WrappedDevice9() {
    framePacer_.Shutdown();
    ClearBoundResources();
    if (presenter_) {
        presenter_->Shutdown();
    }
    if (gpuSync_) {
        gpuSync_->Reset();
    }
    for (uint32_t i = 0; i < kSharedRingSize; ++i) {
        sharedSurf9_[i].Reset();
        sharedTex9_[i].Reset();
    }
    realBackBuffer9_.Reset();
    real_.Reset();
    dummyWindow_.reset();
    parentD3D9_.Reset();
}

int WrappedDevice9::MapTextureStageIndex(DWORD stage) noexcept {
    if (stage < 16u) {
        return static_cast<int>(stage);
    }
    if (stage >= D3DDMAPSAMPLER && stage <= (D3DDMAPSAMPLER + 4u)) {
        return 16 + static_cast<int>(stage - D3DDMAPSAMPLER);
    }
    return -1;
}

void WrappedDevice9::ClearBoundResources() noexcept {
    for (uint32_t i = 0; i < kMaxTrackedTextureStages; ++i) {
        boundTextures_[i].Reset();
    }
    boundWrappedTexMask_ = 0;
    for (uint32_t i = 0; i < kMaxTrackedStreams; ++i) {
        boundStreams_[i].Reset();
        boundRealStreams_[i] = nullptr;
        boundStreamOffsets_[i] = 0;
        boundStreamStrides_[i] = 0;
    }
    boundWrappedStreamMask_ = 0;
    boundIndices_.Reset();
    boundRealIndices_ = nullptr;
    boundWrappedIndices_ = false;
    primarySwapChain_.Reset();
}

void WrappedDevice9::SyncBoundManagedResources() noexcept {
    uint32_t texMask = boundWrappedTexMask_;
    while (texMask != 0) {
        unsigned long idx = 0;
        _BitScanForward(&idx, texMask);
        texMask &= (texMask - 1u);
        if (boundTextures_[idx]) {
            if (IWrappedD3D9Object* fast = bridge::detail::FindWrappedTextureFast(boundTextures_[idx].Get())) {
                fast->SyncToGpuIfDirty();
            } else {
                UnwrapD3D9(boundTextures_[idx].Get(), true);
            }
        }
    }

    uint16_t streamMask = boundWrappedStreamMask_;
    while (streamMask != 0) {
        unsigned long idx = 0;
        _BitScanForward(&idx, static_cast<unsigned long>(streamMask));
        streamMask &= static_cast<uint16_t>(streamMask - 1u);
        if (boundStreams_[idx]) {
            IDirect3DVertexBuffer9* realVb = UnwrapD3D9Exact<bridge::detail::WrapperKind::VertexBuffer>(boundStreams_[idx].Get(), true);
            if (realVb != boundRealStreams_[idx]) {
                boundRealStreams_[idx] = realVb;
                real_->SetStreamSource(static_cast<UINT>(idx), realVb, boundStreamOffsets_[idx], boundStreamStrides_[idx]);
            }
        }
    }

    if (boundWrappedIndices_ && boundIndices_) {
        IDirect3DIndexBuffer9* realIb = UnwrapD3D9Exact<bridge::detail::WrapperKind::IndexBuffer>(boundIndices_.Get(), true);
        if (realIb != boundRealIndices_) {
            boundRealIndices_ = realIb;
            real_->SetIndices(realIb);
        }
    }
}

void WrappedDevice9::UpdateEffectiveTargetFps(bool logUnchanged) noexcept {
    const auto& cfg = GetConfig();
    if (cfg.TargetFpsAuto) {
        const double monitorHz = QueryMonitorRefreshHz(gameHwnd_);
        const double newTarget = ComputeAutoVrrTargetFps(monitorHz);
        const double prevTarget = effectiveTargetFps_;
        effectiveTargetFps_ = newTarget;
        if (logUnchanged || newTarget != prevTarget) {
            if (effectiveTargetFps_ > 0.0) {
                Logger::Info("TargetFps = Auto -> %.0f FPS (MonitorHz=%.0f)", effectiveTargetFps_, monitorHz);
            } else {
                Logger::Info("TargetFps = Auto -> Disabled (MonitorHz=%.0f)", monitorHz);
            }
        }
    } else {
        effectiveTargetFps_ = cfg.TargetFps;
    }
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) {
        return E_POINTER;
    }
    *ppvObj = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DDevice9)) {
        *ppvObj = static_cast<IDirect3DDevice9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == __uuidof(IDirect3DDevice9Ex) && (exposedAsEx_ || GetConfig().ExposeD3D9ExToGame)) {
        *ppvObj = static_cast<IDirect3DDevice9Ex*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE WrappedDevice9::AddRef() {
    totalRefCount_.fetch_add(1, std::memory_order_relaxed);
    return extRefCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE WrappedDevice9::Release() {
    const ULONG newExt = extRefCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (newExt == 0) {
        ClearBoundResources();
    }
    if (totalRefCount_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete this;
    }
    return newExt;
}

HRESULT WrappedDevice9::PresentBridged(const RECT* pSourceRect, const RECT* pDestRect) {
    std::lock_guard<std::recursive_mutex> lock(presentMutex_);

    if (!bridgeActive_ || !real_ || !realBackBuffer9_ || !presenter_) {
        return D3DERR_INVALIDCALL;
    }
    const uint32_t slot = sharedRingIndex_;
    sharedRingIndex_ = (sharedRingIndex_ + 1) % kSharedRingSize;
    if (!sharedSurf9_[slot]) {
        return D3DERR_INVALIDCALL;
    }

    // Handle live window resizing seamlessly without DXGI_ERROR_INVALID_CALL.
    bool isMinimized = false;
    if (!exclusiveFullscreen_ && IsWindow(gameHwnd_)) {
        RECT clientRc{};
        if (GetClientRect(gameHwnd_, &clientRc)) {
            LONG cw = clientRc.right - clientRc.left;
            LONG ch = clientRc.bottom - clientRc.top;
            if (cw == 0 || ch == 0) {
                isMinimized = true;
            } else if (static_cast<UINT>(cw) != presenter_->SwapWidth() ||
                       static_cast<UINT>(ch) != presenter_->SwapHeight()) {
                const auto& cfg = GetConfig();
                if (!gamePP_.Windowed && cfg.ForceBorderlessFullscreen && borderlessReapplyCount_ < 5) {
                    UINT monW = 0;
                    UINT monH = 0;
                    ApplyBorderlessFullscreen(gameHwnd_, monW, monH, &savedWinState_);
                    ++borderlessReapplyCount_;
                    if (GetClientRect(gameHwnd_, &clientRc)) {
                        cw = clientRc.right - clientRc.left;
                        ch = clientRc.bottom - clientRc.top;
                    }
                }
                if (cw > 0 && ch > 0 &&
                    (static_cast<UINT>(cw) != presenter_->SwapWidth() ||
                     static_cast<UINT>(ch) != presenter_->SwapHeight())) {
                    const HRESULT rhr = presenter_->Resize(static_cast<UINT>(cw), static_cast<UINT>(ch));
                    if (FAILED(rhr)) {
                        return rhr;
                    }
                    if (cfg.TargetFpsAuto) {
                        UpdateEffectiveTargetFps(false);
                    }
                }
            }
        }
    }

    // Normalize full-frame source rect to nullptr (allows D3DTEXF_NONE), and force nullptr for MSAA.
    const RECT* stretchSrcRect = pSourceRect;
    if (dummyPP_.MultiSampleType != D3DMULTISAMPLE_NONE) {
        stretchSrcRect = nullptr;
    } else if (stretchSrcRect &&
               stretchSrcRect->left == 0 &&
               stretchSrcRect->top == 0 &&
               stretchSrcRect->right == static_cast<LONG>(dummyPP_.BackBufferWidth) &&
               stretchSrcRect->bottom == static_cast<LONG>(dummyPP_.BackBufferHeight)) {
        stretchSrcRect = nullptr;
    }
    const D3DTEXTUREFILTERTYPE filter = (stretchSrcRect == nullptr) ? D3DTEXF_NONE : D3DTEXF_LINEAR;

    const auto& cfg = GetConfig();
    const bool collectTelemetry = (cfg.LogLevel >= static_cast<int>(LogLevel::Info)) && (qpcFreq_.QuadPart > 0);
    const bool isPipelined = (cfg.Sync == SyncMode::Pipelined);
    const bool measureWait = isPipelined && (collectTelemetry || cfg.LowLatencyPacing) && (qpcFreq_.QuadPart > 0);

    LARGE_INTEGER w0{}, w1{};
    bool waitTimedOut = false;
    if (isPipelined) {
        if (measureWait) QueryPerformanceCounter(&w0);
        if (!presenter_->WaitSlotReadComplete(slot, cfg.MaxWaitMicroseconds)) {
            ++syncTimeouts_;
            waitTimedOut = true;
        }
        if (measureWait) QueryPerformanceCounter(&w1);
    }
    const double toUs = (qpcFreq_.QuadPart > 0) ? (1000000.0 / static_cast<double>(qpcFreq_.QuadPart)) : 0.0;
    const double preWaitUs = measureWait ? (static_cast<double>(w1.QuadPart - w0.QuadPart) * toUs) : 0.0;

    const bool measureFlush = (collectTelemetry || measureWait) && (qpcFreq_.QuadPart > 0);
    LARGE_INTEGER t0{}, t1{}, t2{};
    if (collectTelemetry) QueryPerformanceCounter(&t0);
    HRESULT hr = real_->StretchRect(realBackBuffer9_.Get(), stretchSrcRect, sharedSurf9_[slot].Get(), nullptr, filter);
    if (FAILED(hr)) {
        if (!loggedStretchError_) {
            loggedStretchError_ = true;
            HR_LOG(hr, "IDirect3DDevice9Ex::StretchRect(BackBuffer->Shared)");
        }
        return hr;
    }
    if (measureFlush) QueryPerformanceCounter(&t1);

    if (gpuSync_) {
        if (cfg.Sync == SyncMode::EventWait) {
            if (!gpuSync_->SyncSlot(slot, SyncMode::EventWait, cfg.MaxWaitMicroseconds)) {
                ++syncTimeouts_;
                waitTimedOut = true;
            }
        } else {
            gpuSync_->IssueAndFlushSlot(slot);
        }
    }
    if (measureFlush) QueryPerformanceCounter(&t2);
    const double flushUs = measureFlush ? (static_cast<double>(t2.QuadPart - t1.QuadPart) * toUs) : 0.0;

    PresentTimings dx11Timings{};
    hr = presenter_->Present(
        slot,
        stretchSrcRect,
        pDestRect,
        syncIntervalFromGame_,
        isPipelined,
        collectTelemetry ? &dx11Timings : nullptr);

    double preSleepUs = 0.0;
    if (SUCCEEDED(hr)) {
        if (isMinimized) {
            framePacer_.Reset();
        } else {
            preSleepUs = framePacer_.PaceAfterPresent(
                preWaitUs,
                flushUs,
                waitTimedOut,
                isPipelined && cfg.LowLatencyPacing,
                effectiveTargetFps_);
        }
    }

    if (collectTelemetry) {
        LARGE_INTEGER endQpc{};
        QueryPerformanceCounter(&endQpc);
        if (lastTelemetryPresentQpc_.QuadPart > 0 && endQpc.QuadPart >= lastTelemetryPresentQpc_.QuadPart) {
            const double frameMs = static_cast<double>(endQpc.QuadPart - lastTelemetryPresentQpc_.QuadPart) * (1000.0 / static_cast<double>(qpcFreq_.QuadPart));
            accFrameMs_ += frameMs;
            if (frameMs > maxFrameMs_) {
                maxFrameMs_ = frameMs;
            }
            ++frameIntervalCount_;
        }
        lastTelemetryPresentQpc_ = endQpc;

        if (preWaitUs > maxPreWaitUs_) {
            maxPreWaitUs_ = preWaitUs;
        }
        if (flushUs > maxFlushUs_) {
            maxFlushUs_ = flushUs;
        }
        accPreSleepUs_ += preSleepUs;
        accPreWaitUs_ += preWaitUs;
        accFlushUs_ += flushUs;
        accStretchUs_ += static_cast<double>(t1.QuadPart - t0.QuadPart) * toUs;
        accDx11CopyUs_ += dx11Timings.copyOrDrawUs;
        accDx11PresentUs_ += dx11Timings.presentUs;
        ++telemetryFrames_;

        if (telemetryFrames_ >= 300) {
            const double inv = 1.0 / static_cast<double>(telemetryFrames_);
            const double avgFrameMs = (frameIntervalCount_ > 0) ? (accFrameMs_ / static_cast<double>(frameIntervalCount_)) : 0.0;
            const double avgPreSleep = accPreSleepUs_ * inv;
            const double avgPreWait = accPreWaitUs_ * inv;
            const double avgFlush = accFlushUs_ * inv;
            const double avgStretch = accStretchUs_ * inv;
            const double avgCopy = accDx11CopyUs_ * inv;
            const double avgPresent = accDx11PresentUs_ * inv;
            const uint32_t dynPartialDiscards = ConsumeDynamicPartialDiscardCount();
            const char* syncModeStr = "EventWait";
            if (isPipelined) {
                syncModeStr = "Pipelined";
            } else if (cfg.Sync == SyncMode::FlushOnly) {
                syncModeStr = "FlushOnly";
            }
            Logger::Info(
                "Telemetry (%u frames): AvgFrameMs=%.2f, MaxFrameMs=%.2f, AvgPreSleepUs=%.1f, AvgPreWaitUs=%.1f, MaxPreWaitUs=%.1f, AvgFlushUs=%.1f, MaxFlushUs=%.1f, AvgStretchRectUs=%.1f, AvgDx11CopyUs=%.1f, AvgDx11PresentUs=%.1f, SyncTimeouts=%u, DynPartialDiscards=%u, Path=%s, Tearing=%s, SyncMode=%s",
                telemetryFrames_,
                avgFrameMs,
                maxFrameMs_,
                avgPreSleep,
                avgPreWait,
                maxPreWaitUs_,
                avgFlush,
                maxFlushUs_,
                avgStretch,
                avgCopy,
                avgPresent,
                syncTimeouts_,
                dynPartialDiscards,
                presenter_->UsedShaderPathLastFrame() ? "Shader" : "CopyResource",
                presenter_->IsTearingActive() ? "true" : "false",
                syncModeStr);
            telemetryFrames_ = 0;
            frameIntervalCount_ = 0;
            syncTimeouts_ = 0;
            accFrameMs_ = 0.0;
            maxFrameMs_ = 0.0;
            accPreSleepUs_ = 0.0;
            accPreWaitUs_ = 0.0;
            maxPreWaitUs_ = 0.0;
            accFlushUs_ = 0.0;
            maxFlushUs_ = 0.0;
            accStretchUs_ = 0.0;
            accDx11CopyUs_ = 0.0;
            accDx11PresentUs_ = 0.0;
        }
    }

    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG) {
        return D3DERR_DEVICELOST;
    }
    return SUCCEEDED(hr) ? S_OK : hr;
}

HRESULT WrappedDevice9::RecreateBridgeResources() {
    HRESULT hr = real_->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &realBackBuffer9_);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDirect3DDevice9Ex::GetBackBuffer");
        return hr;
    }
    RegisterNativeD3D9Vtable(realBackBuffer9_.Get());

    D3DSURFACE_DESC bbDesc{};
    hr = realBackBuffer9_->GetDesc(&bbDesc);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDirect3DSurface9::GetDesc");
        return hr;
    }

    HANDLE sharedHandles[kSharedRingSize]{};
    for (uint32_t i = 0; i < kSharedRingSize; ++i) {
        hr = real_->CreateTexture(
            bbDesc.Width,
            bbDesc.Height,
            1,
            D3DUSAGE_RENDERTARGET,
            D3DFMT_A8R8G8B8,
            D3DPOOL_DEFAULT,
            &sharedTex9_[i],
            &sharedHandles[i]);
        if (FAILED(hr) || !sharedHandles[i]) {
            HR_LOG(hr, "IDirect3DDevice9Ex::CreateTexture(Shared)");
            return FAILED(hr) ? hr : E_FAIL;
        }

        hr = sharedTex9_[i]->GetSurfaceLevel(0, &sharedSurf9_[i]);
        if (FAILED(hr)) {
            HR_LOG(hr, "IDirect3DTexture9::GetSurfaceLevel");
            return hr;
        }
    }
    if (sharedSurf9_[0]) {
        RegisterNativeD3D9Vtable(sharedSurf9_[0].Get());
    }

    hr = presenter_->BindSharedTextures(sharedHandles, kSharedRingSize, bbDesc.Width, bbDesc.Height);
    if (FAILED(hr)) {
        return hr;
    }

    if (!gpuSync_) {
        gpuSync_ = std::make_unique<GpuSync>();
    }
    hr = gpuSync_->Initialize(real_.Get(), kSharedRingSize);
    if (FAILED(hr)) {
        return hr;
    }

    return S_OK;
}

HRESULT WrappedDevice9::ResetInternal(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode, bool isEx) {
    std::lock_guard<std::recursive_mutex> lock(presentMutex_);

    if (!bridgeActive_) {
        if (isEx) {
            return real_->ResetEx(pPresentationParameters, pFullscreenDisplayMode);
        }
        return real_->Reset(pPresentationParameters);
    }

    if (!pPresentationParameters) {
        return D3DERR_INVALIDCALL;
    }

    Logger::Info(
        "%s params: BB=%ux%u, Fmt=%u, BBCount=%u, MSAA=%u(Q=%lu), Swap=%u, Windowed=%d, AutoDS=%d(Fmt=%u), PPFlags=0x%08X, Hz=%u, Interval=0x%08X",
        isEx ? "ResetEx" : "Reset",
        pPresentationParameters->BackBufferWidth,
        pPresentationParameters->BackBufferHeight,
        static_cast<unsigned int>(pPresentationParameters->BackBufferFormat),
        pPresentationParameters->BackBufferCount,
        static_cast<unsigned int>(pPresentationParameters->MultiSampleType),
        static_cast<unsigned long>(pPresentationParameters->MultiSampleQuality),
        static_cast<unsigned int>(pPresentationParameters->SwapEffect),
        pPresentationParameters->Windowed ? 1 : 0,
        pPresentationParameters->EnableAutoDepthStencil ? 1 : 0,
        static_cast<unsigned int>(pPresentationParameters->AutoDepthStencilFormat),
        static_cast<unsigned int>(pPresentationParameters->Flags),
        pPresentationParameters->FullScreen_RefreshRateInHz,
        static_cast<unsigned int>(pPresentationParameters->PresentationInterval));

    ClearBoundResources();

    if (presenter_) {
        presenter_->ReleaseSharedResources();
    }
    if (gpuSync_) {
        gpuSync_->Reset();
    }
    for (uint32_t i = 0; i < kSharedRingSize; ++i) {
        sharedSurf9_[i].Reset();
        sharedTex9_[i].Reset();
    }
    sharedRingIndex_ = 0;
    realBackBuffer9_.Reset();

    const auto& cfg = GetConfig();
    gamePP_ = *pPresentationParameters;
    if (gamePP_.hDeviceWindow && IsWindow(gamePP_.hDeviceWindow)) {
        gameHwnd_ = gamePP_.hDeviceWindow;
    }
    syncIntervalFromGame_ = (gamePP_.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE) ? 0u : 1u;

    UINT swapW = gamePP_.BackBufferWidth;
    UINT swapH = gamePP_.BackBufferHeight;
    exclusiveFullscreen_ = (!gamePP_.Windowed && !cfg.ForceBorderlessFullscreen);
    if (!gamePP_.Windowed && cfg.ForceBorderlessFullscreen) {
        ApplyBorderlessFullscreen(gameHwnd_, swapW, swapH, &savedWinState_);
    } else {
        if (gamePP_.Windowed && savedWinState_.valid) {
            RestoreWindowedStyle(gameHwnd_, savedWinState_, swapW, swapH);
        }
        QueryClientSize(gameHwnd_, swapW, swapH, swapW, swapH);
    }

    if (presenter_) {
        if (presenter_->IsExclusiveFullscreen() != exclusiveFullscreen_ ||
            presenter_->TargetHwnd() != gameHwnd_) {
            LUID adapterLuid{};
            if (parentD3D9_) {
                D3DDEVICE_CREATION_PARAMETERS cp{};
                if (SUCCEEDED(real_->GetCreationParameters(&cp))) {
                    parentD3D9_->GetAdapterLUID(cp.AdapterOrdinal, &adapterLuid);
                }
            }
            PresenterDesc pdesc{};
            pdesc.targetHwnd = gameHwnd_;
            pdesc.adapterLuid = adapterLuid;
            pdesc.width = (swapW > 0) ? swapW : 1u;
            pdesc.height = (swapH > 0) ? swapH : 1u;
            pdesc.bufferCount = cfg.BufferCount;
            pdesc.maxFrameLatency = cfg.MaxFrameLatency;
            pdesc.allowTearing = cfg.AllowTearing;
            pdesc.forceVsyncOff = cfg.ForceVsyncOff;
            pdesc.forceShaderPath = (cfg.PresentPath == PresentPathMode::Shader);
            pdesc.exclusiveFullscreen = exclusiveFullscreen_;
            const HRESULT initHr = presenter_->Initialize(pdesc);
            if (FAILED(initHr)) {
                return initHr;
            }
        } else if (swapW > 0 && swapH > 0 &&
                   (swapW != presenter_->SwapWidth() || swapH != presenter_->SwapHeight())) {
            const HRESULT resizeHr = presenter_->Resize(swapW, swapH);
            if (FAILED(resizeHr)) {
                return resizeHr;
            }
        }
    }

    dummyPP_ = *pPresentationParameters;
    if (dummyPP_.BackBufferWidth == 0) dummyPP_.BackBufferWidth = swapW;
    if (dummyPP_.BackBufferHeight == 0) dummyPP_.BackBufferHeight = swapH;
    dummyPP_.Windowed = TRUE;
    dummyPP_.hDeviceWindow = dummyWindow_ ? dummyWindow_->Hwnd() : dummyPP_.hDeviceWindow;
    dummyPP_.SwapEffect = D3DSWAPEFFECT_DISCARD;
    dummyPP_.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    dummyPP_.FullScreen_RefreshRateInHz = 0;
    if (cfg.UpgradeX8R8G8B8ToA8R8G8B8 &&
        (dummyPP_.BackBufferFormat == D3DFMT_X8R8G8B8 || dummyPP_.BackBufferFormat == D3DFMT_UNKNOWN)) {
        dummyPP_.BackBufferFormat = D3DFMT_A8R8G8B8;
    }

    HRESULT hr = isEx
                     ? real_->ResetEx(&dummyPP_, nullptr)
                     : real_->Reset(&dummyPP_);
    if (FAILED(hr)) {
        HR_LOG(hr, isEx ? "IDirect3DDevice9Ex::ResetEx" : "IDirect3DDevice9Ex::Reset");
        return hr;
    }

    pPresentationParameters->BackBufferWidth = dummyPP_.BackBufferWidth;
    pPresentationParameters->BackBufferHeight = dummyPP_.BackBufferHeight;
    if (pPresentationParameters->BackBufferCount == 0) {
        pPresentationParameters->BackBufferCount = (dummyPP_.BackBufferCount > 0) ? dummyPP_.BackBufferCount : 1u;
    }

    borderlessReapplyCount_ = 0;
    loggedStretchError_ = false;
    framePacer_.Reset();
    UpdateEffectiveTargetFps();
    lastTelemetryPresentQpc_ = {};
    frameIntervalCount_ = 0;
    accFrameMs_ = 0.0;
    maxFrameMs_ = 0.0;
    accPreSleepUs_ = 0.0;
    accPreWaitUs_ = 0.0;
    maxPreWaitUs_ = 0.0;
    accFlushUs_ = 0.0;
    maxFlushUs_ = 0.0;
    hr = RecreateBridgeResources();
    if (SUCCEEDED(hr)) {
        if (pPresentationParameters->BackBufferFormat == D3DFMT_UNKNOWN && realBackBuffer9_) {
            D3DSURFACE_DESC bbDesc{};
            if (SUCCEEDED(realBackBuffer9_->GetDesc(&bbDesc))) {
                pPresentationParameters->BackBufferFormat = bbDesc.Format;
            }
        }
        Logger::Info("Device Reset completed (BackBuffer=%ux%u, SwapChain=%ux%u, MSAA=%u)",
                     dummyPP_.BackBufferWidth,
                     dummyPP_.BackBufferHeight,
                     presenter_ ? presenter_->SwapWidth() : swapW,
                     presenter_ ? presenter_->SwapHeight() : swapH,
                     static_cast<unsigned int>(dummyPP_.MultiSampleType));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::TestCooperativeLevel() {
    if (bridgeActive_) {
        return S_OK;
    }
    return real_->TestCooperativeLevel();
}

UINT STDMETHODCALLTYPE WrappedDevice9::GetAvailableTextureMem() {
    return real_->GetAvailableTextureMem();
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::EvictManagedResources() {
    if (bridgeActive_ || GetConfig().EmulateManagedPool) {
        return S_OK;
    }
    return real_->EvictManagedResources();
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetDirect3D(IDirect3D9** ppD3D9) {
    if (!ppD3D9) {
        return D3DERR_INVALIDCALL;
    }
    if (!parentD3D9_) {
        return real_->GetDirect3D(ppD3D9);
    }
    *ppD3D9 = static_cast<IDirect3D9*>(parentD3D9_.Get());
    parentD3D9_->AddRef();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetDeviceCaps(D3DCAPS9* pCaps) {
    return real_->GetDeviceCaps(pCaps);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode) {
    const HRESULT hr = real_->GetDisplayMode(iSwapChain, pMode);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::GetDisplayMode(iSwapChain=%u)", iSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParameters) {
    const HRESULT hr = real_->GetCreationParameters(pParameters);
    if (SUCCEEDED(hr) && pParameters && bridgeActive_) {
        pParameters->BehaviorFlags = origBehaviorFlags_;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetCursorProperties(UINT XHotSpot, UINT YHotSpot, IDirect3DSurface9* pCursorBitmap) {
    const HRESULT hr = real_->SetCursorProperties(XHotSpot, YHotSpot, UnwrapD3D9(pCursorBitmap, true));
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::SetCursorProperties", hr);
    }
    return hr;
}

void STDMETHODCALLTYPE WrappedDevice9::SetCursorPosition(int X, int Y, DWORD Flags) {
    real_->SetCursorPosition(X, Y, Flags);
}

BOOL STDMETHODCALLTYPE WrappedDevice9::ShowCursor(BOOL bShow) {
    return real_->ShowCursor(bShow);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DSwapChain9** pSwapChain) {
    if (!pSwapChain) {
        return D3DERR_INVALIDCALL;
    }
    ComPtr<IDirect3DSwapChain9> realSC;
    const HRESULT hr = real_->CreateAdditionalSwapChain(pPresentationParameters, &realSC);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::CreateAdditionalSwapChain", hr);
        return hr;
    }
    *pSwapChain = new WrappedSwapChain9(realSC.Get(), this, false);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain) {
    if (!pSwapChain) {
        return D3DERR_INVALIDCALL;
    }
    *pSwapChain = nullptr;
    ComPtr<IDirect3DSwapChain9> realSC;
    const HRESULT hr = real_->GetSwapChain(iSwapChain, &realSC);
    if (FAILED(hr) || !realSC) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::GetSwapChain(iSwapChain=%u)", iSwapChain);
        return FAILED(hr) ? hr : D3DERR_INVALIDCALL;
    }
    if (iSwapChain == 0 && primarySwapChain_ && primarySwapChain_->GetReal() == realSC.Get()) {
        *pSwapChain = static_cast<IDirect3DSwapChain9*>(primarySwapChain_.Get());
        (*pSwapChain)->AddRef();
        return S_OK;
    }
    auto* wrapped = new WrappedSwapChain9(realSC.Get(), this, iSwapChain == 0);
    if (iSwapChain == 0) {
        primarySwapChain_ = wrapped;
    }
    *pSwapChain = wrapped;
    return S_OK;
}

UINT STDMETHODCALLTYPE WrappedDevice9::GetNumberOfSwapChains() {
    return real_->GetNumberOfSwapChains();
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::Reset(D3DPRESENT_PARAMETERS* pPresentationParameters) {
    return ResetInternal(pPresentationParameters, nullptr, false);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::Present(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion) {
    if (bridgeActive_) {
        return PresentBridged(pSourceRect, pDestRect);
    }
    return real_->Present(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetBackBuffer(UINT iSwapChain, UINT iBackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface9** ppBackBuffer) {
    const HRESULT hr = real_->GetBackBuffer(iSwapChain, iBackBuffer, Type, ppBackBuffer);
    if (SUCCEEDED(hr)) {
        if (ppBackBuffer && *ppBackBuffer) {
            RegisterNativeD3D9Vtable(*ppBackBuffer);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::GetBackBuffer(sc=%u, idx=%u, type=%u)", iSwapChain, iBackBuffer, static_cast<unsigned int>(Type));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetRasterStatus(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus) {
    const HRESULT hr = real_->GetRasterStatus(iSwapChain, pRasterStatus);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::GetRasterStatus(sc=%u)", iSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetDialogBoxMode(BOOL bEnableDialogs) {
    const HRESULT hr = real_->SetDialogBoxMode(bEnableDialogs);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::SetDialogBoxMode(%d)", bEnableDialogs ? 1 : 0);
    }
    return hr;
}

void STDMETHODCALLTYPE WrappedDevice9::SetGammaRamp(UINT iSwapChain, DWORD Flags, CONST D3DGAMMARAMP* pRamp) {
    real_->SetGammaRamp(iSwapChain, Flags, pRamp);
}

void STDMETHODCALLTYPE WrappedDevice9::GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) {
    real_->GetGammaRamp(iSwapChain, pRamp);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateTexture(UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DTexture9** ppTexture, HANDLE* pSharedHandle) {
    HRESULT hr = S_OK;
    if (Pool == D3DPOOL_MANAGED && GetConfig().EmulateManagedPool) {
        hr = CreateManagedTexture(real_.Get(), this, Width, Height, Levels, Usage, Format, ppTexture, pSharedHandle);
    } else {
        hr = real_->CreateTexture(Width, Height, Levels, Usage, Format, Pool, ppTexture, pSharedHandle);
        if (SUCCEEDED(hr) && ppTexture && *ppTexture) {
            RegisterNativeD3D9Vtable(*ppTexture);
        }
    }
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateTexture(%ux%u, Levels=%u, Usage=0x%lX, Fmt=%u, Pool=%u)",
                            Width, Height, Levels, static_cast<unsigned long>(Usage),
                            static_cast<unsigned int>(Format), static_cast<unsigned int>(Pool));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateVolumeTexture(UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DVolumeTexture9** ppVolumeTexture, HANDLE* pSharedHandle) {
    HRESULT hr = S_OK;
    if (Pool == D3DPOOL_MANAGED && GetConfig().EmulateManagedPool) {
        hr = CreateManagedVolumeTexture(real_.Get(), this, Width, Height, Depth, Levels, Usage, Format, ppVolumeTexture, pSharedHandle);
    } else {
        hr = real_->CreateVolumeTexture(Width, Height, Depth, Levels, Usage, Format, Pool, ppVolumeTexture, pSharedHandle);
        if (SUCCEEDED(hr) && ppVolumeTexture && *ppVolumeTexture) {
            RegisterNativeD3D9Vtable(*ppVolumeTexture);
        }
    }
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateVolumeTexture(%ux%ux%u, Levels=%u, Usage=0x%lX, Fmt=%u, Pool=%u)",
                            Width, Height, Depth, Levels, static_cast<unsigned long>(Usage),
                            static_cast<unsigned int>(Format), static_cast<unsigned int>(Pool));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateCubeTexture(UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DCubeTexture9** ppCubeTexture, HANDLE* pSharedHandle) {
    HRESULT hr = S_OK;
    if (Pool == D3DPOOL_MANAGED && GetConfig().EmulateManagedPool) {
        hr = CreateManagedCubeTexture(real_.Get(), this, EdgeLength, Levels, Usage, Format, ppCubeTexture, pSharedHandle);
    } else {
        hr = real_->CreateCubeTexture(EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture, pSharedHandle);
        if (SUCCEEDED(hr) && ppCubeTexture && *ppCubeTexture) {
            RegisterNativeD3D9Vtable(*ppCubeTexture);
        }
    }
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateCubeTexture(Edge=%u, Levels=%u, Usage=0x%lX, Fmt=%u, Pool=%u)",
                            EdgeLength, Levels, static_cast<unsigned long>(Usage),
                            static_cast<unsigned int>(Format), static_cast<unsigned int>(Pool));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateVertexBuffer(UINT Length, DWORD Usage, DWORD FVF, D3DPOOL Pool, IDirect3DVertexBuffer9** ppVertexBuffer, HANDLE* pSharedHandle) {
    HRESULT hr = S_OK;
    if (Pool == D3DPOOL_MANAGED && GetConfig().EmulateManagedPool) {
        hr = CreateManagedVertexBuffer(real_.Get(), this, Length, Usage, FVF, ppVertexBuffer, pSharedHandle);
    } else {
        hr = real_->CreateVertexBuffer(Length, Usage, FVF, Pool, ppVertexBuffer, pSharedHandle);
        if (SUCCEEDED(hr) && ppVertexBuffer && *ppVertexBuffer) {
            RegisterNativeD3D9Vtable(*ppVertexBuffer);
        }
    }
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateVertexBuffer(Len=%u, Usage=0x%lX, FVF=0x%lX, Pool=%u)",
                            Length, static_cast<unsigned long>(Usage), static_cast<unsigned long>(FVF),
                            static_cast<unsigned int>(Pool));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateIndexBuffer(UINT Length, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DIndexBuffer9** ppIndexBuffer, HANDLE* pSharedHandle) {
    HRESULT hr = S_OK;
    if (Pool == D3DPOOL_MANAGED && GetConfig().EmulateManagedPool) {
        hr = CreateManagedIndexBuffer(real_.Get(), this, Length, Usage, Format, ppIndexBuffer, pSharedHandle);
    } else {
        hr = real_->CreateIndexBuffer(Length, Usage, Format, Pool, ppIndexBuffer, pSharedHandle);
        if (SUCCEEDED(hr) && ppIndexBuffer && *ppIndexBuffer) {
            RegisterNativeD3D9Vtable(*ppIndexBuffer);
        }
    }
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateIndexBuffer(Len=%u, Usage=0x%lX, Fmt=%u, Pool=%u)",
                            Length, static_cast<unsigned long>(Usage),
                            static_cast<unsigned int>(Format), static_cast<unsigned int>(Pool));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateRenderTarget(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) {
    const HRESULT hr = real_->CreateRenderTarget(Width, Height, Format, MultiSample, MultisampleQuality, Lockable, ppSurface, pSharedHandle);
    if (SUCCEEDED(hr)) {
        if (ppSurface && *ppSurface) {
            RegisterNativeD3D9Vtable(*ppSurface);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateRenderTarget(%ux%u, Fmt=%u, MSAA=%u(Q=%lu), Lockable=%d)",
                            Width, Height, static_cast<unsigned int>(Format),
                            static_cast<unsigned int>(MultiSample), static_cast<unsigned long>(MultisampleQuality),
                            Lockable ? 1 : 0);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateDepthStencilSurface(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) {
    const HRESULT hr = real_->CreateDepthStencilSurface(Width, Height, Format, MultiSample, MultisampleQuality, Discard, ppSurface, pSharedHandle);
    if (SUCCEEDED(hr)) {
        if (ppSurface && *ppSurface) {
            RegisterNativeD3D9Vtable(*ppSurface);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateDepthStencilSurface(%ux%u, Fmt=%u, MSAA=%u(Q=%lu), Discard=%d)",
                            Width, Height, static_cast<unsigned int>(Format),
                            static_cast<unsigned int>(MultiSample), static_cast<unsigned long>(MultisampleQuality),
                            Discard ? 1 : 0);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::UpdateSurface(IDirect3DSurface9* pSourceSurface, CONST RECT* pSourceRect, IDirect3DSurface9* pDestinationSurface, CONST POINT* pDestPoint) {
    const HRESULT hr = real_->UpdateSurface(
        UnwrapD3D9SysMemExact<bridge::detail::WrapperKind::Surface>(pSourceSurface),
        pSourceRect,
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pDestinationSurface, false),
        pDestPoint);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::UpdateSurface", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::UpdateTexture(IDirect3DBaseTexture9* pSourceTexture, IDirect3DBaseTexture9* pDestinationTexture) {
    const HRESULT hr = real_->UpdateTexture(UnwrapD3D9SysMem(pSourceTexture), UnwrapD3D9(pDestinationTexture, false));
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::UpdateTexture", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetRenderTargetData(IDirect3DSurface9* pRenderTarget, IDirect3DSurface9* pDestSurface) {
    const HRESULT hr = real_->GetRenderTargetData(
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pRenderTarget, false),
        UnwrapD3D9SysMemExact<bridge::detail::WrapperKind::Surface>(pDestSurface));
    if (SUCCEEDED(hr)) {
        NotifySysMemWritten(pDestSurface);
    } else {
        LogDeviceFailure("WrappedDevice9::GetRenderTargetData", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetFrontBufferData(UINT iSwapChain, IDirect3DSurface9* pDestSurface) {
    const HRESULT hr = real_->GetFrontBufferData(
        iSwapChain,
        UnwrapD3D9SysMemExact<bridge::detail::WrapperKind::Surface>(pDestSurface));
    if (SUCCEEDED(hr)) {
        NotifySysMemWritten(pDestSurface);
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::GetFrontBufferData(sc=%u)", iSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::StretchRect(IDirect3DSurface9* pSourceSurface, CONST RECT* pSourceRect, IDirect3DSurface9* pDestSurface, CONST RECT* pDestRect, D3DTEXTUREFILTERTYPE Filter) {
    const HRESULT hr = real_->StretchRect(
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pSourceSurface, true),
        pSourceRect,
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pDestSurface, false),
        pDestRect,
        Filter);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::StretchRect(Filter=%u)", static_cast<unsigned int>(Filter));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::ColorFill(IDirect3DSurface9* pSurface, CONST RECT* pRect, D3DCOLOR color) {
    const HRESULT hr = real_->ColorFill(
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pSurface, false),
        pRect,
        color);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::ColorFill", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateOffscreenPlainSurface(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) {
    const HRESULT hr = real_->CreateOffscreenPlainSurface(Width, Height, Format, Pool, ppSurface, pSharedHandle);
    if (SUCCEEDED(hr)) {
        if (ppSurface && *ppSurface) {
            RegisterNativeD3D9Vtable(*ppSurface);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateOffscreenPlainSurface(%ux%u, Fmt=%u, Pool=%u)",
                            Width, Height, static_cast<unsigned int>(Format), static_cast<unsigned int>(Pool));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9* pRenderTarget) {
    const HRESULT hr = real_->SetRenderTarget(
        RenderTargetIndex,
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pRenderTarget, false));
    if (FAILED(hr)) {
        if (RenderTargetIndex == 0 && pRenderTarget == nullptr && hr == D3DERR_INVALIDCALL) {
            return hr;
        }
        if (pRenderTarget != nullptr) {
            D3DSURFACE_DESC desc{};
            if (SUCCEEDED(pRenderTarget->GetDesc(&desc))) {
                LogDeviceFailureFmt(
                    hr,
                    "WrappedDevice9::SetRenderTarget(idx=%lu, ptr=0x%p, %ux%u, Fmt=%u, Usage=0x%lX, MSAA=%u)",
                    static_cast<unsigned long>(RenderTargetIndex),
                    static_cast<void*>(pRenderTarget),
                    desc.Width,
                    desc.Height,
                    static_cast<unsigned int>(desc.Format),
                    static_cast<unsigned long>(desc.Usage),
                    static_cast<unsigned int>(desc.MultiSampleType));
            } else {
                LogDeviceFailureFmt(hr, "WrappedDevice9::SetRenderTarget(idx=%lu, ptr=0x%p)",
                                    static_cast<unsigned long>(RenderTargetIndex),
                                    static_cast<void*>(pRenderTarget));
            }
        } else {
            LogDeviceFailureFmt(hr, "WrappedDevice9::SetRenderTarget(idx=%lu, ptr=null)",
                                static_cast<unsigned long>(RenderTargetIndex));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9** ppRenderTarget) {
    const HRESULT hr = real_->GetRenderTarget(RenderTargetIndex, ppRenderTarget);
    if (SUCCEEDED(hr) && ppRenderTarget && *ppRenderTarget) {
        RegisterNativeD3D9Vtable(*ppRenderTarget);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil) {
    const HRESULT hr = real_->SetDepthStencilSurface(
        UnwrapD3D9Exact<bridge::detail::WrapperKind::Surface>(pNewZStencil, false));
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::SetDepthStencilSurface", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface) {
    const HRESULT hr = real_->GetDepthStencilSurface(ppZStencilSurface);
    if (SUCCEEDED(hr) && ppZStencilSurface && *ppZStencilSurface) {
        RegisterNativeD3D9Vtable(*ppZStencilSurface);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::BeginScene() {
    const HRESULT hr = real_->BeginScene();
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::BeginScene", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::EndScene() {
    const HRESULT hr = real_->EndScene();
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::EndScene", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::Clear(DWORD Count, CONST D3DRECT* pRects, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil) {
    const HRESULT hr = real_->Clear(Count, pRects, Flags, Color, Z, Stencil);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::Clear(Count=%lu, Flags=0x%lX)",
                            static_cast<unsigned long>(Count), static_cast<unsigned long>(Flags));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetTransform(D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX* pMatrix) {
    return real_->SetTransform(State, pMatrix);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetTransform(D3DTRANSFORMSTATETYPE State, D3DMATRIX* pMatrix) {
    return real_->GetTransform(State, pMatrix);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::MultiplyTransform(D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX* pMatrix) {
    return real_->MultiplyTransform(State, pMatrix);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetViewport(CONST D3DVIEWPORT9* pViewport) {
    return real_->SetViewport(pViewport);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetViewport(D3DVIEWPORT9* pViewport) {
    return real_->GetViewport(pViewport);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetMaterial(CONST D3DMATERIAL9* pMaterial) {
    return real_->SetMaterial(pMaterial);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetMaterial(D3DMATERIAL9* pMaterial) {
    return real_->GetMaterial(pMaterial);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetLight(DWORD Index, CONST D3DLIGHT9* pLight) {
    return real_->SetLight(Index, pLight);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetLight(DWORD Index, D3DLIGHT9* pLight) {
    return real_->GetLight(Index, pLight);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::LightEnable(DWORD Index, BOOL Enable) {
    return real_->LightEnable(Index, Enable);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetLightEnable(DWORD Index, BOOL* pEnable) {
    return real_->GetLightEnable(Index, pEnable);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetClipPlane(DWORD Index, CONST float* pPlane) {
    return real_->SetClipPlane(Index, pPlane);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetClipPlane(DWORD Index, float* pPlane) {
    return real_->GetClipPlane(Index, pPlane);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetRenderState(D3DRENDERSTATETYPE State, DWORD Value) {
    if (filterInvalidRenderStates_ && IsOutOfRangeEnumRenderState(State, Value)) {
        return D3D_OK;
    }
    return real_->SetRenderState(State, Value);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetRenderState(D3DRENDERSTATETYPE State, DWORD* pValue) {
    return real_->GetRenderState(State, pValue);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateStateBlock(D3DSTATEBLOCKTYPE Type, IDirect3DStateBlock9** ppSB) {
    const HRESULT hr = real_->CreateStateBlock(Type, ppSB);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateStateBlock(Type=%u)", static_cast<unsigned int>(Type));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::BeginStateBlock() {
    return real_->BeginStateBlock();
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::EndStateBlock(IDirect3DStateBlock9** ppSB) {
    const HRESULT hr = real_->EndStateBlock(ppSB);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::EndStateBlock", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetClipStatus(CONST D3DCLIPSTATUS9* pClipStatus) {
    return real_->SetClipStatus(pClipStatus);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetClipStatus(D3DCLIPSTATUS9* pClipStatus) {
    return real_->GetClipStatus(pClipStatus);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetTexture(DWORD Stage, IDirect3DBaseTexture9** ppTexture) {
    if (!ppTexture) {
        return real_->GetTexture(Stage, ppTexture);
    }
    ComPtr<IDirect3DBaseTexture9> realTex;
    const HRESULT hr = real_->GetTexture(Stage, &realTex);
    if (FAILED(hr)) {
        *ppTexture = nullptr;
        return hr;
    }
    const int idx = MapTextureStageIndex(Stage);
    if (idx >= 0 && boundTextures_[idx] &&
        realTex.Get() == UnwrapD3D9(boundTextures_[idx].Get(), false)) {
        *ppTexture = boundTextures_[idx].Get();
        (*ppTexture)->AddRef();
        return S_OK;
    }
    *ppTexture = realTex.Detach();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetTexture(DWORD Stage, IDirect3DBaseTexture9* pTexture) {
    bool isWrapped = false;
    IDirect3DBaseTexture9* realTex = UnwrapTrackableTexture(pTexture, isWrapped);
    const int idx = MapTextureStageIndex(Stage);
    if (idx >= 0) {
        if (pTexture && isWrapped) {
            if (boundTextures_[idx].Get() != pTexture) {
                boundTextures_[idx] = pTexture;
            }
            boundWrappedTexMask_ |= (1u << idx);
        } else {
            if (boundTextures_[idx]) {
                boundTextures_[idx].Reset();
            }
            boundWrappedTexMask_ &= ~(1u << idx);
        }
    }
    return real_->SetTexture(Stage, realTex);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD* pValue) {
    return real_->GetTextureStageState(Stage, Type, pValue);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetTextureStageState(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD Value) {
    return real_->SetTextureStageState(Stage, Type, Value);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD* pValue) {
    return real_->GetSamplerState(Sampler, Type, pValue);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetSamplerState(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD Value) {
    return real_->SetSamplerState(Sampler, Type, Value);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::ValidateDevice(DWORD* pNumPasses) {
    const HRESULT hr = real_->ValidateDevice(pNumPasses);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::ValidateDevice", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetPaletteEntries(UINT PaletteNumber, CONST PALETTEENTRY* pEntries) {
    return real_->SetPaletteEntries(PaletteNumber, pEntries);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetPaletteEntries(UINT PaletteNumber, PALETTEENTRY* pEntries) {
    return real_->GetPaletteEntries(PaletteNumber, pEntries);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetCurrentTexturePalette(UINT PaletteNumber) {
    return real_->SetCurrentTexturePalette(PaletteNumber);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetCurrentTexturePalette(UINT* PaletteNumber) {
    return real_->GetCurrentTexturePalette(PaletteNumber);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetScissorRect(CONST RECT* pRect) {
    return real_->SetScissorRect(pRect);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetScissorRect(RECT* pRect) {
    return real_->GetScissorRect(pRect);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetSoftwareVertexProcessing(BOOL bSoftware) {
    const HRESULT hr = real_->SetSoftwareVertexProcessing(bSoftware);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::SetSoftwareVertexProcessing(%d)", bSoftware ? 1 : 0);
    }
    return hr;
}

BOOL STDMETHODCALLTYPE WrappedDevice9::GetSoftwareVertexProcessing() {
    return real_->GetSoftwareVertexProcessing();
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetNPatchMode(float nSegments) {
    return real_->SetNPatchMode(nSegments);
}

float STDMETHODCALLTYPE WrappedDevice9::GetNPatchMode() {
    return real_->GetNPatchMode();
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DrawPrimitive(D3DPRIMITIVETYPE PrimitiveType, UINT StartVertex, UINT PrimitiveCount) {
    if (dirtyManagedCount_.load(std::memory_order_acquire) != 0) {
        SyncBoundManagedResources();
    }
    return real_->DrawPrimitive(PrimitiveType, StartVertex, PrimitiveCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DrawIndexedPrimitive(D3DPRIMITIVETYPE PrimitiveType, INT BaseVertexIndex, UINT MinVertexIndex, UINT NumVertices, UINT startIndex, UINT primCount) {
    if (dirtyManagedCount_.load(std::memory_order_acquire) != 0) {
        SyncBoundManagedResources();
    }
    return real_->DrawIndexedPrimitive(PrimitiveType, BaseVertexIndex, MinVertexIndex, NumVertices, startIndex, primCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DrawPrimitiveUP(D3DPRIMITIVETYPE PrimitiveType, UINT PrimitiveCount, CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride) {
    if (dirtyManagedCount_.load(std::memory_order_acquire) != 0) {
        SyncBoundManagedResources();
    }
    return real_->DrawPrimitiveUP(PrimitiveType, PrimitiveCount, pVertexStreamZeroData, VertexStreamZeroStride);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE PrimitiveType, UINT MinVertexIndex, UINT NumVertices, UINT PrimitiveCount, CONST void* pIndexData, D3DFORMAT IndexDataFormat, CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride) {
    if (dirtyManagedCount_.load(std::memory_order_acquire) != 0) {
        SyncBoundManagedResources();
    }
    return real_->DrawIndexedPrimitiveUP(PrimitiveType, MinVertexIndex, NumVertices, PrimitiveCount, pIndexData, IndexDataFormat, pVertexStreamZeroData, VertexStreamZeroStride);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::ProcessVertices(UINT SrcStartIndex, UINT DestIndex, UINT VertexCount, IDirect3DVertexBuffer9* pDestBuffer, IDirect3DVertexDeclaration9* pVertexDecl, DWORD Flags) {
    const HRESULT hr = real_->ProcessVertices(
        SrcStartIndex,
        DestIndex,
        VertexCount,
        UnwrapD3D9Exact<bridge::detail::WrapperKind::VertexBuffer>(pDestBuffer, false),
        pVertexDecl,
        Flags);
    if (FAILED(hr)) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::ProcessVertices(Flags=0x%lX)", static_cast<unsigned long>(Flags));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateVertexDeclaration(CONST D3DVERTEXELEMENT9* pVertexElements, IDirect3DVertexDeclaration9** ppDecl) {
    const HRESULT hr = real_->CreateVertexDeclaration(pVertexElements, ppDecl);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::CreateVertexDeclaration", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl) {
    return real_->SetVertexDeclaration(pDecl);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl) {
    return real_->GetVertexDeclaration(ppDecl);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetFVF(DWORD FVF) {
    return real_->SetFVF(FVF);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetFVF(DWORD* pFVF) {
    return real_->GetFVF(pFVF);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateVertexShader(CONST DWORD* pFunction, IDirect3DVertexShader9** ppShader) {
    const HRESULT hr = real_->CreateVertexShader(pFunction, ppShader);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::CreateVertexShader", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetVertexShader(IDirect3DVertexShader9* pShader) {
    return real_->SetVertexShader(pShader);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetVertexShader(IDirect3DVertexShader9** ppShader) {
    return real_->GetVertexShader(ppShader);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetVertexShaderConstantF(UINT StartRegister, CONST float* pConstantData, UINT Vector4fCount) {
    return real_->SetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetVertexShaderConstantF(UINT StartRegister, float* pConstantData, UINT Vector4fCount) {
    return real_->GetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetVertexShaderConstantI(UINT StartRegister, CONST int* pConstantData, UINT Vector4iCount) {
    return real_->SetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetVertexShaderConstantI(UINT StartRegister, int* pConstantData, UINT Vector4iCount) {
    return real_->GetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetVertexShaderConstantB(UINT StartRegister, CONST BOOL* pConstantData, UINT BoolCount) {
    return real_->SetVertexShaderConstantB(StartRegister, pConstantData, BoolCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetVertexShaderConstantB(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) {
    return real_->GetVertexShaderConstantB(StartRegister, pConstantData, BoolCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9* pStreamData, UINT OffsetInBytes, UINT Stride) {
    bool isWrapped = false;
    IDirect3DVertexBuffer9* realVb = UnwrapTrackableExact<bridge::detail::WrapperKind::VertexBuffer>(pStreamData, isWrapped);
    if (StreamNumber < kMaxTrackedStreams) {
        if (pStreamData && isWrapped) {
            if (boundStreams_[StreamNumber].Get() != pStreamData) {
                boundStreams_[StreamNumber] = pStreamData;
            }
            boundRealStreams_[StreamNumber] = realVb;
            boundStreamOffsets_[StreamNumber] = OffsetInBytes;
            boundStreamStrides_[StreamNumber] = Stride;
            boundWrappedStreamMask_ |= static_cast<uint16_t>(1u << StreamNumber);
        } else {
            if (boundStreams_[StreamNumber]) {
                boundStreams_[StreamNumber].Reset();
            }
            boundRealStreams_[StreamNumber] = nullptr;
            boundStreamOffsets_[StreamNumber] = 0;
            boundStreamStrides_[StreamNumber] = 0;
            boundWrappedStreamMask_ &= static_cast<uint16_t>(~(1u << StreamNumber));
        }
    }
    return real_->SetStreamSource(StreamNumber, realVb, OffsetInBytes, Stride);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetStreamSource(UINT StreamNumber, IDirect3DVertexBuffer9** ppStreamData, UINT* pOffsetInBytes, UINT* pStride) {
    if (!ppStreamData) {
        return real_->GetStreamSource(StreamNumber, ppStreamData, pOffsetInBytes, pStride);
    }
    ComPtr<IDirect3DVertexBuffer9> realVb;
    const HRESULT hr = real_->GetStreamSource(StreamNumber, &realVb, pOffsetInBytes, pStride);
    if (FAILED(hr)) {
        *ppStreamData = nullptr;
        return hr;
    }
    if (StreamNumber < kMaxTrackedStreams && boundStreams_[StreamNumber] &&
        realVb.Get() == UnwrapD3D9(boundStreams_[StreamNumber].Get(), false)) {
        *ppStreamData = boundStreams_[StreamNumber].Get();
        (*ppStreamData)->AddRef();
        return S_OK;
    }
    *ppStreamData = realVb.Detach();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetStreamSourceFreq(UINT StreamNumber, UINT Setting) {
    return real_->SetStreamSourceFreq(StreamNumber, Setting);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetStreamSourceFreq(UINT StreamNumber, UINT* pSetting) {
    return real_->GetStreamSourceFreq(StreamNumber, pSetting);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetIndices(IDirect3DIndexBuffer9* pIndexData) {
    bool isWrapped = false;
    IDirect3DIndexBuffer9* realIb = UnwrapTrackableExact<bridge::detail::WrapperKind::IndexBuffer>(pIndexData, isWrapped);
    if (pIndexData && isWrapped) {
        if (boundIndices_.Get() != pIndexData) {
            boundIndices_ = pIndexData;
        }
        boundRealIndices_ = realIb;
        boundWrappedIndices_ = true;
    } else {
        if (boundIndices_) {
            boundIndices_.Reset();
        }
        boundRealIndices_ = nullptr;
        boundWrappedIndices_ = false;
    }
    return real_->SetIndices(realIb);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetIndices(IDirect3DIndexBuffer9** ppIndexData) {
    if (!ppIndexData) {
        return real_->GetIndices(ppIndexData);
    }
    ComPtr<IDirect3DIndexBuffer9> realIb;
    const HRESULT hr = real_->GetIndices(&realIb);
    if (FAILED(hr)) {
        *ppIndexData = nullptr;
        return hr;
    }
    if (boundIndices_ && realIb.Get() == UnwrapD3D9(boundIndices_.Get(), false)) {
        *ppIndexData = boundIndices_.Get();
        (*ppIndexData)->AddRef();
        return S_OK;
    }
    *ppIndexData = realIb.Detach();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreatePixelShader(CONST DWORD* pFunction, IDirect3DPixelShader9** ppShader) {
    const HRESULT hr = real_->CreatePixelShader(pFunction, ppShader);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::CreatePixelShader", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetPixelShader(IDirect3DPixelShader9* pShader) {
    return real_->SetPixelShader(pShader);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetPixelShader(IDirect3DPixelShader9** ppShader) {
    return real_->GetPixelShader(ppShader);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetPixelShaderConstantF(UINT StartRegister, CONST float* pConstantData, UINT Vector4fCount) {
    return real_->SetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetPixelShaderConstantF(UINT StartRegister, float* pConstantData, UINT Vector4fCount) {
    return real_->GetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetPixelShaderConstantI(UINT StartRegister, CONST int* pConstantData, UINT Vector4iCount) {
    return real_->SetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetPixelShaderConstantI(UINT StartRegister, int* pConstantData, UINT Vector4iCount) {
    return real_->GetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetPixelShaderConstantB(UINT StartRegister, CONST BOOL* pConstantData, UINT BoolCount) {
    return real_->SetPixelShaderConstantB(StartRegister, pConstantData, BoolCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetPixelShaderConstantB(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) {
    return real_->GetPixelShaderConstantB(StartRegister, pConstantData, BoolCount);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DrawRectPatch(UINT Handle, CONST float* pNumSegs, CONST D3DRECTPATCH_INFO* pRectPatchInfo) {
    if (dirtyManagedCount_.load(std::memory_order_acquire) != 0) {
        SyncBoundManagedResources();
    }
    return real_->DrawRectPatch(Handle, pNumSegs, pRectPatchInfo);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DrawTriPatch(UINT Handle, CONST float* pNumSegs, CONST D3DTRIPATCH_INFO* pTriPatchInfo) {
    if (dirtyManagedCount_.load(std::memory_order_acquire) != 0) {
        SyncBoundManagedResources();
    }
    return real_->DrawTriPatch(Handle, pNumSegs, pTriPatchInfo);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::DeletePatch(UINT Handle) {
    return real_->DeletePatch(Handle);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateQuery(D3DQUERYTYPE Type, IDirect3DQuery9** ppQuery) {
    const HRESULT hr = real_->CreateQuery(Type, ppQuery);
    if (FAILED(hr) && hr != D3DERR_NOTAVAILABLE) {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateQuery(Type=%u)", static_cast<unsigned int>(Type));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetConvolutionMonoKernel(UINT width, UINT height, float* rows, float* columns) {
    return real_->SetConvolutionMonoKernel(width, height, rows, columns);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::ComposeRects(IDirect3DSurface9* pSrc, IDirect3DSurface9* pDst, IDirect3DVertexBuffer9* pSrcRectDescs, UINT NumRects, IDirect3DVertexBuffer9* pDstRectDescs, D3DCOMPOSERECTSOP Operation, int Xoffset, int Yoffset) {
    const HRESULT hr = real_->ComposeRects(
        UnwrapD3D9(pSrc, true),
        UnwrapD3D9(pDst, false),
        UnwrapD3D9(pSrcRectDescs, true),
        NumRects,
        UnwrapD3D9(pDstRectDescs, true),
        Operation,
        Xoffset,
        Yoffset);
    if (FAILED(hr)) {
        LogDeviceFailure("WrappedDevice9::ComposeRects", hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::PresentEx(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags) {
    if (bridgeActive_) {
        return PresentBridged(pSourceRect, pDestRect);
    }
    return real_->PresentEx(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetGPUThreadPriority(INT* pPriority) {
    return real_->GetGPUThreadPriority(pPriority);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetGPUThreadPriority(INT Priority) {
    return real_->SetGPUThreadPriority(Priority);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::WaitForVBlank(UINT iSwapChain) {
    return real_->WaitForVBlank(iSwapChain);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CheckResourceResidency(IDirect3DResource9** pResourceArray, UINT32 NumResources) {
    if (!pResourceArray || NumResources == 0) {
        return real_->CheckResourceResidency(pResourceArray, NumResources);
    }
    IDirect3DResource9* stackArr[64]{};
    std::vector<IDirect3DResource9*> heapArr;
    IDirect3DResource9** unwrapped = stackArr;
    if (NumResources > 64) {
        heapArr.resize(NumResources);
        unwrapped = heapArr.data();
    }
    for (UINT32 i = 0; i < NumResources; ++i) {
        unwrapped[i] = UnwrapD3D9(pResourceArray[i], false);
    }
    return real_->CheckResourceResidency(unwrapped, NumResources);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::SetMaximumFrameLatency(UINT MaxLatency) {
    return real_->SetMaximumFrameLatency(MaxLatency);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetMaximumFrameLatency(UINT* pMaxLatency) {
    return real_->GetMaximumFrameLatency(pMaxLatency);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CheckDeviceState(HWND hDestinationWindow) {
    return real_->CheckDeviceState(hDestinationWindow);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateRenderTargetEx(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) {
    const HRESULT hr = real_->CreateRenderTargetEx(Width, Height, Format, MultiSample, MultisampleQuality, Lockable, ppSurface, pSharedHandle, Usage);
    if (SUCCEEDED(hr)) {
        if (ppSurface && *ppSurface) {
            RegisterNativeD3D9Vtable(*ppSurface);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateRenderTargetEx(%ux%u, Fmt=%u, MSAA=%u(Q=%lu), Usage=0x%lX)",
                            Width, Height, static_cast<unsigned int>(Format),
                            static_cast<unsigned int>(MultiSample), static_cast<unsigned long>(MultisampleQuality),
                            static_cast<unsigned long>(Usage));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateOffscreenPlainSurfaceEx(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) {
    const HRESULT hr = real_->CreateOffscreenPlainSurfaceEx(Width, Height, Format, Pool, ppSurface, pSharedHandle, Usage);
    if (SUCCEEDED(hr)) {
        if (ppSurface && *ppSurface) {
            RegisterNativeD3D9Vtable(*ppSurface);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateOffscreenPlainSurfaceEx(%ux%u, Fmt=%u, Pool=%u, Usage=0x%lX)",
                            Width, Height, static_cast<unsigned int>(Format), static_cast<unsigned int>(Pool),
                            static_cast<unsigned long>(Usage));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::CreateDepthStencilSurfaceEx(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) {
    const HRESULT hr = real_->CreateDepthStencilSurfaceEx(Width, Height, Format, MultiSample, MultisampleQuality, Discard, ppSurface, pSharedHandle, Usage);
    if (SUCCEEDED(hr)) {
        if (ppSurface && *ppSurface) {
            RegisterNativeD3D9Vtable(*ppSurface);
        }
    } else {
        LogDeviceFailureFmt(hr, "WrappedDevice9::CreateDepthStencilSurfaceEx(%ux%u, Fmt=%u, MSAA=%u(Q=%lu), Usage=0x%lX)",
                            Width, Height, static_cast<unsigned int>(Format),
                            static_cast<unsigned int>(MultiSample), static_cast<unsigned long>(MultisampleQuality),
                            static_cast<unsigned long>(Usage));
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::ResetEx(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode) {
    return ResetInternal(pPresentationParameters, pFullscreenDisplayMode, true);
}

HRESULT STDMETHODCALLTYPE WrappedDevice9::GetDisplayModeEx(UINT iSwapChain, D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) {
    return real_->GetDisplayModeEx(iSwapChain, pMode, pRotation);
}

} // namespace bridge
