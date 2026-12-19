#include "dx11_bridge/dx11_presenter.h"
#include "bridge/logger.h"

#include <intrin.h>
#include <algorithm>

namespace bridge {

namespace {

const char* FormatName(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        default: return "UNKNOWN";
    }
}

} // namespace

DX11Presenter::~DX11Presenter() {
    Shutdown();
}

HRESULT DX11Presenter::AcquireBackBuffer() {
    if (backBufferTex_) {
        return S_OK;
    }
    if (!swapChain_) {
        return E_FAIL;
    }
    const HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBufferTex_));
    if (FAILED(hr)) {
        HR_LOG(hr, "IDXGISwapChain1::GetBuffer");
    }
    return hr;
}

HRESULT DX11Presenter::CreateBackBufferRtv() {
    backBufferRtv_.Reset();
    if (!swapChain_ || !device_) {
        return E_FAIL;
    }

    HRESULT hr = AcquireBackBuffer();
    if (FAILED(hr) || !backBufferTex_) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    hr = device_->CreateRenderTargetView(backBufferTex_.Get(), nullptr, &backBufferRtv_);
    if (FAILED(hr)) {
        HR_LOG(hr, "ID3D11Device::CreateRenderTargetView");
        return hr;
    }
    return S_OK;
}

HRESULT DX11Presenter::Initialize(const PresenterDesc& desc) {
    Shutdown();

    if (!desc.targetHwnd || !IsWindow(desc.targetHwnd) || desc.width == 0 || desc.height == 0) {
        return E_INVALIDARG;
    }

    desc_ = desc;
    swapWidth_ = desc.width;
    swapHeight_ = desc.height;
    swapFormat_ = desc.forceShaderPath ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    QueryPerformanceFrequency(&qpcFreq_);

    ComPtr<IDXGIFactory4> factory4;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory4));
    if (FAILED(hr)) {
        HR_LOG(hr, "CreateDXGIFactory1");
        return hr;
    }

    ComPtr<IDXGIAdapter1> adapter;
    hr = factory4->EnumAdapterByLuid(desc.adapterLuid, IID_PPV_ARGS(&adapter));
    if (FAILED(hr)) {
        HR_LOG(hr, "IDXGIFactory4::EnumAdapterByLuid");
        return hr;
    }

    DXGI_ADAPTER_DESC1 adapterDesc{};
    if (SUCCEEDED(adapter->GetDesc1(&adapterDesc))) {
        Logger::Info("AdapterLUID matched: %ls (LUID=0x%08X:%08lX)",
                     adapterDesc.Description,
                     static_cast<unsigned int>(desc.adapterLuid.HighPart),
                     static_cast<unsigned long>(desc.adapterLuid.LowPart));
    } else {
        Logger::Info("AdapterLUID matched (LUID=0x%08X:%08lX)",
                     static_cast<unsigned int>(desc.adapterLuid.HighPart),
                     static_cast<unsigned long>(desc.adapterLuid.LowPart));
    }

    constexpr D3D_FEATURE_LEVEL kFeatureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };
    D3D_FEATURE_LEVEL chosenLevel = D3D_FEATURE_LEVEL_11_0;

    hr = D3D11CreateDevice(
        adapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        D3D11_CREATE_DEVICE_SINGLETHREADED,
        kFeatureLevels,
        static_cast<UINT>(sizeof(kFeatureLevels) / sizeof(kFeatureLevels[0])),
        D3D11_SDK_VERSION,
        &device_,
        &chosenLevel,
        &context_);
    if (FAILED(hr)) {
        HR_LOG(hr, "D3D11CreateDevice");
        return hr;
    }

    ComPtr<IDXGIDevice1> dxgiDevice1;
    if (SUCCEEDED(device_.As(&dxgiDevice1)) && dxgiDevice1) {
        const HRESULT latHr = dxgiDevice1->SetMaximumFrameLatency(desc.maxFrameLatency);
        if (FAILED(latHr)) {
            HR_LOG(latHr, "IDXGIDevice1::SetMaximumFrameLatency");
        }
    }

    BOOL tearingSupported = FALSE;
    if (!desc.exclusiveFullscreen) {
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(factory4.As(&factory5))) {
            const HRESULT tearHr = factory5->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                &tearingSupported,
                sizeof(tearingSupported));
            if (FAILED(tearHr)) {
                tearingSupported = FALSE;
            }
        }
    }

    tearingActive_ = (!desc.exclusiveFullscreen) && (tearingSupported == TRUE) && desc.allowTearing;
    Logger::Info("AllowTearingActive = %s (supported=%s, configAllowTearing=%s, exclusive=%s)",
                 tearingActive_ ? "true" : "false",
                 (tearingSupported == TRUE) ? "true" : "false",
                 desc.allowTearing ? "true" : "false",
                 desc.exclusiveFullscreen ? "true" : "false");

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = desc.width;
    scDesc.Height = desc.height;
    scDesc.Format = swapFormat_;
    scDesc.Stereo = FALSE;
    scDesc.SampleDesc.Count = 1;
    scDesc.SampleDesc.Quality = 0;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = desc.bufferCount;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fsDesc{};
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFsDesc = nullptr;
    if (desc.exclusiveFullscreen) {
        scDesc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        fsDesc.RefreshRate.Numerator = 0;
        fsDesc.RefreshRate.Denominator = 0;
        fsDesc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
        fsDesc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
        fsDesc.Windowed = FALSE;
        pFsDesc = &fsDesc;
    } else {
        scDesc.Flags = tearingActive_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    }

    hr = factory4->CreateSwapChainForHwnd(
        device_.Get(),
        desc.targetHwnd,
        &scDesc,
        pFsDesc,
        nullptr,
        &swapChain_);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDXGIFactory2::CreateSwapChainForHwnd");
        Shutdown();
        return hr;
    }

    hr = factory4->MakeWindowAssociation(desc.targetHwnd, DXGI_MWA_NO_ALT_ENTER);
    HR_LOG(hr, "IDXGIFactory::MakeWindowAssociation");

    Logger::Info("DX11 Flip-Model SwapChain initialized (%ux%u, Format=%s, BufferCount=%u, MaxFrameLatency=%u, Mode=%s, FL=0x%X)",
                 desc.width,
                 desc.height,
                 FormatName(swapFormat_),
                 desc.bufferCount,
                 desc.maxFrameLatency,
                 desc.exclusiveFullscreen ? "ExclusiveFullscreen" : "Borderless",
                 static_cast<unsigned int>(chosenLevel));
    return S_OK;
}

HRESULT DX11Presenter::BindSharedTextures(const HANDLE* sharedHandles, uint32_t count, UINT width, UINT height) {
    if (!device_ || !sharedHandles || count == 0 || count > kMaxSharedSlots || width == 0 || height == 0) {
        return E_INVALIDARG;
    }

    ReleaseSharedResources();

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MostDetailedMip = 0;
    srvDesc.Texture2D.MipLevels = 1;

    D3D11_QUERY_DESC queryDesc{};
    queryDesc.Query = D3D11_QUERY_EVENT;
    queryDesc.MiscFlags = 0;

    for (uint32_t i = 0; i < count; ++i) {
        if (!sharedHandles[i]) {
            ReleaseSharedResources();
            return E_INVALIDARG;
        }
        HRESULT hr = device_->OpenSharedResource(sharedHandles[i], IID_PPV_ARGS(&sharedTex_[i]));
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::OpenSharedResource");
            ReleaseSharedResources();
            return hr;
        }
        hr = device_->CreateShaderResourceView(sharedTex_[i].Get(), &srvDesc, &sharedSrv_[i]);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateShaderResourceView");
            ReleaseSharedResources();
            return hr;
        }
        hr = device_->CreateQuery(&queryDesc, &readQueries_[i]);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateQuery(D3D11_QUERY_EVENT)");
            ReleaseSharedResources();
            return hr;
        }
        slotReadIssued_[i] = false;
    }

    Logger::Info("OpenSharedResource succeeded (%u slots, %ux%u)", count, width, height);
    sharedSlotCount_ = count;
    sharedWidth_ = width;
    sharedHeight_ = height;
    loggedPresentPath_ = false;
    return S_OK;
}

void DX11Presenter::ReleaseSharedResources() noexcept {
    if (context_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->ClearState();
        context_->Flush();
    }
    backBufferRtv_.Reset();
    backBufferTex_.Reset();
    for (uint32_t i = 0; i < kMaxSharedSlots; ++i) {
        readQueries_[i].Reset();
        slotReadIssued_[i] = false;
        sharedSrv_[i].Reset();
        sharedTex_[i].Reset();
    }
    sharedSlotCount_ = 0;
    sharedWidth_ = 0;
    sharedHeight_ = 0;
}

HRESULT DX11Presenter::Resize(UINT width, UINT height) {
    if (!swapChain_ || !context_ || width == 0 || height == 0) {
        return E_INVALIDARG;
    }

    backBufferRtv_.Reset();
    backBufferTex_.Reset();
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->ClearState();
    context_->Flush();

    UINT flags = 0;
    if (desc_.exclusiveFullscreen) {
        flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    } else if (tearingActive_) {
        flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }

    HRESULT hr = swapChain_->ResizeBuffers(
        desc_.bufferCount,
        width,
        height,
        swapFormat_,
        flags);
    if (FAILED(hr)) {
        HR_LOG(hr, "IDXGISwapChain1::ResizeBuffers");
        return hr;
    }

    swapWidth_ = width;
    swapHeight_ = height;
    loggedPresentPath_ = false;
    return S_OK;
}

bool DX11Presenter::WaitSlotReadComplete(uint32_t slotIndex, uint32_t maxWaitMicroseconds) noexcept {
    if (slotIndex >= sharedSlotCount_ || !context_ || !readQueries_[slotIndex] || !slotReadIssued_[slotIndex]) {
        return true;
    }

    HRESULT hr = context_->GetData(readQueries_[slotIndex].Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (hr != S_FALSE) {
        slotReadIssued_[slotIndex] = false;
        return SUCCEEDED(hr);
    }

    LARGE_INTEGER start{};
    QueryPerformanceCounter(&start);
    const LONGLONG maxTicks = (qpcFreq_.QuadPart > 0)
                                  ? (qpcFreq_.QuadPart * static_cast<LONGLONG>(maxWaitMicroseconds)) / 1000000LL
                                  : 0;
    const LONGLONG spinTicks = (qpcFreq_.QuadPart > 0)
                                   ? (qpcFreq_.QuadPart * 200LL) / 1000000LL
                                   : 0;
    const LONGLONG sleepTicks = (qpcFreq_.QuadPart > 0)
                                    ? (qpcFreq_.QuadPart * 16000LL) / 1000000LL
                                    : 0;

    while (hr == S_FALSE) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const LONGLONG elapsed = now.QuadPart - start.QuadPart;
        if (maxTicks > 0 && elapsed >= maxTicks) {
            slotReadIssued_[slotIndex] = false;
            return false;
        }
        if (elapsed < spinTicks) {
            for (int p = 0; p < 16; ++p) {
                _mm_pause();
            }
        } else if (sleepTicks == 0 || elapsed < sleepTicks) {
            SwitchToThread();
        } else {
            Sleep(1);
        }
        hr = context_->GetData(readQueries_[slotIndex].Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    }

    slotReadIssued_[slotIndex] = false;
    return SUCCEEDED(hr);
}

HRESULT DX11Presenter::Present(
    uint32_t slotIndex,
    const RECT* /*srcRect*/,
    const RECT* dstRect,
    UINT syncIntervalFromGame,
    bool recordReadFence,
    PresentTimings* outTimings) {
    if (!swapChain_ || !context_ || slotIndex >= sharedSlotCount_ || !sharedTex_[slotIndex]) {
        return E_FAIL;
    }

    LARGE_INTEGER t0{}, t1{}, t2{};
    if (outTimings) {
        QueryPerformanceCounter(&t0);
    }

    const bool isFullDstRect = !dstRect ||
        (dstRect->left == 0 && dstRect->top == 0 &&
         dstRect->right == static_cast<LONG>(swapWidth_) &&
         dstRect->bottom == static_cast<LONG>(swapHeight_));

    const bool canCopyResource =
        !desc_.forceShaderPath &&
        swapFormat_ == DXGI_FORMAT_B8G8R8A8_UNORM &&
        sharedWidth_ == swapWidth_ &&
        sharedHeight_ == swapHeight_ &&
        isFullDstRect;

    HRESULT hr = S_OK;
    if (canCopyResource) {
        if (!backBufferTex_) {
            hr = AcquireBackBuffer();
            if (FAILED(hr)) {
                return hr;
            }
        }

        context_->CopyResource(backBufferTex_.Get(), sharedTex_[slotIndex].Get());
        usedShaderPathLastFrame_ = false;

        if (!loggedPresentPath_) {
            loggedPresentPath_ = true;
            Logger::Info("PresentPath = CopyResource (%s, %ux%u)", FormatName(swapFormat_), swapWidth_, swapHeight_);
        }
    } else {
        if (!shaderInitialized_) {
            hr = shader_.Initialize(device_.Get());
            if (FAILED(hr)) {
                return hr;
            }
            shaderInitialized_ = true;
        }
        if (!backBufferRtv_) {
            hr = CreateBackBufferRtv();
            if (FAILED(hr)) {
                return hr;
            }
        }

        D3D11_VIEWPORT vp{};
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;

        if (dstRect && !isFullDstRect) {
            const LONG l = (std::max)(0L, dstRect->left);
            const LONG t = (std::max)(0L, dstRect->top);
            const LONG r = (std::min)(static_cast<LONG>(swapWidth_), dstRect->right);
            const LONG b = (std::min)(static_cast<LONG>(swapHeight_), dstRect->bottom);
            vp.TopLeftX = static_cast<float>(l);
            vp.TopLeftY = static_cast<float>(t);
            vp.Width = static_cast<float>((std::max)(1L, r - l));
            vp.Height = static_cast<float>((std::max)(1L, b - t));
        } else if (sharedWidth_ != swapWidth_ || sharedHeight_ != swapHeight_) {
            const float srcAspect = static_cast<float>(sharedWidth_) / static_cast<float>((std::max)(1u, sharedHeight_));
            const float dstAspect = static_cast<float>(swapWidth_) / static_cast<float>((std::max)(1u, swapHeight_));
            if (dstAspect > srcAspect) {
                vp.Height = static_cast<float>(swapHeight_);
                vp.Width = vp.Height * srcAspect;
                vp.TopLeftX = (static_cast<float>(swapWidth_) - vp.Width) * 0.5f;
                vp.TopLeftY = 0.0f;
            } else {
                vp.Width = static_cast<float>(swapWidth_);
                vp.Height = vp.Width / srcAspect;
                vp.TopLeftX = 0.0f;
                vp.TopLeftY = (static_cast<float>(swapHeight_) - vp.Height) * 0.5f;
            }
        } else {
            vp.TopLeftX = 0.0f;
            vp.TopLeftY = 0.0f;
            vp.Width = static_cast<float>(swapWidth_);
            vp.Height = static_cast<float>(swapHeight_);
        }

        const bool needsClear =
            (vp.TopLeftX > 0.5f ||
             vp.TopLeftY > 0.5f ||
             vp.Width < static_cast<float>(swapWidth_) - 0.5f ||
             vp.Height < static_cast<float>(swapHeight_) - 0.5f);

        ID3D11RenderTargetView* rtv = backBufferRtv_.Get();
        context_->OMSetRenderTargets(1, &rtv, nullptr);
        if (needsClear) {
            constexpr float kBlack[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            context_->ClearRenderTargetView(rtv, kBlack);
        }

        context_->RSSetViewports(1, &vp);
        context_->RSSetState(shader_.rasterizer.Get());
        context_->OMSetBlendState(shader_.blend.Get(), nullptr, 0xFFFFFFFFu);
        context_->OMSetDepthStencilState(shader_.depthStencil.Get(), 0);
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(shader_.vs.Get(), nullptr, 0);
        context_->PSSetShader(shader_.ps.Get(), nullptr, 0);

        ID3D11ShaderResourceView* srv = sharedSrv_[slotIndex].Get();
        ID3D11SamplerState* samp = shader_.sampler.Get();
        context_->PSSetShaderResources(0, 1, &srv);
        context_->PSSetSamplers(0, 1, &samp);

        context_->Draw(3, 0);

        ID3D11ShaderResourceView* nullSrv = nullptr;
        context_->PSSetShaderResources(0, 1, &nullSrv);
        context_->OMSetRenderTargets(0, nullptr, nullptr);

        usedShaderPathLastFrame_ = true;
        if (!loggedPresentPath_) {
            loggedPresentPath_ = true;
            Logger::Info("PresentPath = Shader (%s, %ux%u -> %ux%u)",
                         FormatName(swapFormat_), sharedWidth_, sharedHeight_, swapWidth_, swapHeight_);
        }
    }

    if (recordReadFence && readQueries_[slotIndex]) {
        context_->End(readQueries_[slotIndex].Get());
        slotReadIssued_[slotIndex] = true;
    }

    if (outTimings) {
        QueryPerformanceCounter(&t1);
    }

    const UINT syncInterval = desc_.forceVsyncOff ? 0u : syncIntervalFromGame;
    const UINT presentFlags = (!desc_.exclusiveFullscreen && syncInterval == 0 && tearingActive_)
                                  ? DXGI_PRESENT_ALLOW_TEARING
                                  : 0u;

    hr = swapChain_->Present(syncInterval, presentFlags);
    if (outTimings) {
        QueryPerformanceCounter(&t2);
        if (qpcFreq_.QuadPart > 0) {
            const double toUs = 1000000.0 / static_cast<double>(qpcFreq_.QuadPart);
            outTimings->copyOrDrawUs = static_cast<double>(t1.QuadPart - t0.QuadPart) * toUs;
            outTimings->presentUs = static_cast<double>(t2.QuadPart - t1.QuadPart) * toUs;
        }
    }
    if (FAILED(hr) && !loggedPresentError_) {
        loggedPresentError_ = true;
        HR_LOG(hr, "IDXGISwapChain1::Present");
    }
    return hr;
}

void DX11Presenter::Shutdown() noexcept {
    ReleaseSharedResources();
    if (swapChain_) {
        BOOL isFullscreen = FALSE;
        if (SUCCEEDED(swapChain_->GetFullscreenState(&isFullscreen, nullptr)) && isFullscreen) {
            swapChain_->SetFullscreenState(FALSE, nullptr);
        }
    }
    shader_.Shutdown();
    shaderInitialized_ = false;
    swapChain_.Reset();
    context_.Reset();
    device_.Reset();
    swapWidth_ = 0;
    swapHeight_ = 0;
    tearingActive_ = false;
    usedShaderPathLastFrame_ = false;
    loggedPresentPath_ = false;
    loggedPresentError_ = false;
}

} // namespace bridge
