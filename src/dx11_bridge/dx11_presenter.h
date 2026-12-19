#pragma once

#include "bridge/common.h"
#include "dx11_bridge/fullscreen_shader.h"

#include <d3d11_1.h>
#include <dxgi1_5.h>

namespace bridge {

struct PresentTimings {
    double copyOrDrawUs = 0.0;
    double presentUs = 0.0;
};

struct PresenterDesc {
    HWND targetHwnd = nullptr;
    LUID adapterLuid = {};
    UINT width = 0;
    UINT height = 0;
    UINT bufferCount = 3;
    UINT maxFrameLatency = 1;
    bool allowTearing = true;
    bool forceVsyncOff = true;
    bool forceShaderPath = false;
    bool exclusiveFullscreen = false;
};

class DX11Presenter {
public:
    static constexpr uint32_t kMaxSharedSlots = 3;

    DX11Presenter() = default;
    ~DX11Presenter();

    DX11Presenter(const DX11Presenter&) = delete;
    DX11Presenter& operator=(const DX11Presenter&) = delete;

    HRESULT Initialize(const PresenterDesc& desc);
    HRESULT BindSharedTextures(const HANDLE* sharedHandles, uint32_t count, UINT width, UINT height);
    void ReleaseSharedResources() noexcept;
    HRESULT Resize(UINT width, UINT height);
    bool WaitSlotReadComplete(uint32_t slotIndex, uint32_t maxWaitMicroseconds) noexcept;
    HRESULT Present(uint32_t slotIndex, const RECT* srcRect, const RECT* dstRect, UINT syncIntervalFromGame, bool recordReadFence, PresentTimings* outTimings = nullptr);
    void Shutdown() noexcept;

    bool IsTearingActive() const noexcept { return tearingActive_; }
    bool IsExclusiveFullscreen() const noexcept { return desc_.exclusiveFullscreen; }
    HWND TargetHwnd() const noexcept { return desc_.targetHwnd; }
    bool UsedShaderPathLastFrame() const noexcept { return usedShaderPathLastFrame_; }
    UINT SwapWidth() const noexcept { return swapWidth_; }
    UINT SwapHeight() const noexcept { return swapHeight_; }

private:
    HRESULT AcquireBackBuffer();
    HRESULT CreateBackBufferRtv();

    PresenterDesc desc_{};
    DXGI_FORMAT swapFormat_ = DXGI_FORMAT_B8G8R8A8_UNORM;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11Texture2D> backBufferTex_;
    ComPtr<ID3D11RenderTargetView> backBufferRtv_;
    ComPtr<ID3D11Texture2D> sharedTex_[kMaxSharedSlots];
    ComPtr<ID3D11ShaderResourceView> sharedSrv_[kMaxSharedSlots];
    ComPtr<ID3D11Query> readQueries_[kMaxSharedSlots];
    bool slotReadIssued_[kMaxSharedSlots]{};
    FullscreenShaderPipeline shader_;
    bool shaderInitialized_ = false;
    LARGE_INTEGER qpcFreq_{};

    uint32_t sharedSlotCount_ = 0;
    UINT sharedWidth_ = 0;
    UINT sharedHeight_ = 0;
    UINT swapWidth_ = 0;
    UINT swapHeight_ = 0;
    bool tearingActive_ = false;
    bool usedShaderPathLastFrame_ = false;
    bool loggedPresentPath_ = false;
    bool loggedPresentError_ = false;
};

} // namespace bridge
