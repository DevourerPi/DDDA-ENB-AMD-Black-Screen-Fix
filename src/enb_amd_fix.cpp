#include "bridge/amd_fix.h"
#include "bridge/common.h"
#include "bridge/config.h"
#include "bridge/logger.h"
#include "d3d9_wrapper/wrapped_d3d9.h"

#include <d3d9.h>
#include <mutex>
#include <string>
#include <vector>

namespace {

using PFN_Direct3DCreate9 = IDirect3D9* (WINAPI*)(UINT);
using PFN_Direct3DCreate9Ex = HRESULT (WINAPI*)(UINT, IDirect3D9Ex**);
using PFN_D3DPERF_BeginEvent = int (WINAPI*)(D3DCOLOR, LPCWSTR);
using PFN_D3DPERF_EndEvent = int (WINAPI*)(void);
using PFN_D3DPERF_GetStatus = DWORD (WINAPI*)(void);
using PFN_D3DPERF_QueryRepeatFrame = BOOL (WINAPI*)(void);
using PFN_D3DPERF_SetMarker = void (WINAPI*)(D3DCOLOR, LPCWSTR);
using PFN_D3DPERF_SetOptions = void (WINAPI*)(DWORD);
using PFN_D3DPERF_SetRegion = void (WINAPI*)(D3DCOLOR, LPCWSTR);
using PFN_DebugSetLevel = void (WINAPI*)(void);
using PFN_DebugSetMute = void (WINAPI*)(void);
using PFN_Direct3DShaderValidatorCreate9 = void* (WINAPI*)(void);
using PFN_PSGPError = void (WINAPI*)(void*, UINT, UINT);
using PFN_PSGPSampleTexture = void (WINAPI*)(void*, UINT, float (*)[4], UINT, float (*)[4]);

struct RealD3D9Exports {
    HMODULE module = nullptr;
    bool usingNextProxy = false;
    PFN_Direct3DCreate9 Direct3DCreate9 = nullptr;
    PFN_Direct3DCreate9Ex Direct3DCreate9Ex = nullptr;
    PFN_D3DPERF_BeginEvent D3DPERF_BeginEvent = nullptr;
    PFN_D3DPERF_EndEvent D3DPERF_EndEvent = nullptr;
    PFN_D3DPERF_GetStatus D3DPERF_GetStatus = nullptr;
    PFN_D3DPERF_QueryRepeatFrame D3DPERF_QueryRepeatFrame = nullptr;
    PFN_D3DPERF_SetMarker D3DPERF_SetMarker = nullptr;
    PFN_D3DPERF_SetOptions D3DPERF_SetOptions = nullptr;
    PFN_D3DPERF_SetRegion D3DPERF_SetRegion = nullptr;
    PFN_DebugSetLevel DebugSetLevel = nullptr;
    PFN_DebugSetMute DebugSetMute = nullptr;
    PFN_Direct3DShaderValidatorCreate9 Direct3DShaderValidatorCreate9 = nullptr;
    PFN_PSGPError PSGPError = nullptr;
    PFN_PSGPSampleTexture PSGPSampleTexture = nullptr;
};

RealD3D9Exports g_real;
std::once_flag g_loadOnce;

template <typename Fn>
Fn ResolveExport(HMODULE mod, const char* name) {
    return reinterpret_cast<Fn>(GetProcAddress(mod, name));
}

HMODULE TryLoadNextProxy(const std::wstring& nextProxy, std::wstring& outLoadedPath) {
    if (nextProxy.empty()) {
        return nullptr;
    }

    const bool isAbsolute =
        (nextProxy.size() >= 2 && nextProxy[1] == L':') ||
        nextProxy[0] == L'\\' ||
        nextProxy[0] == L'/';
    std::wstring targetPath = isAbsolute
                                  ? nextProxy
                                  : (bridge::GetProxyDirectory() + L"\\" + nextProxy);

    HMODULE loaded = LoadLibraryW(targetPath.c_str());
    if (!loaded) {
        bridge::Logger::Error("Failed to load NextProxy (%ls), err=%lu; falling back to system d3d9.dll",
                              targetPath.c_str(),
                              static_cast<unsigned long>(GetLastError()));
        return nullptr;
    }

    if (loaded == bridge::GetProxyModule() || !GetProcAddress(loaded, "Direct3DCreate9")) {
        bridge::Logger::Error("Invalid NextProxy (%ls): self-reference or missing Direct3DCreate9; falling back to system d3d9.dll",
                              targetPath.c_str());
        FreeLibrary(loaded);
        return nullptr;
    }

    outLoadedPath = std::move(targetPath);
    return loaded;
}

void EnsureRealD3D9Loaded() {
    std::call_once(g_loadOnce, []() {
        const auto& cfg = bridge::GetConfig();
        std::wstring loadedPath;

        if (!cfg.NextProxy.empty()) {
            g_real.module = TryLoadNextProxy(cfg.NextProxy, loadedPath);
            g_real.usingNextProxy = (g_real.module != nullptr);
        }

        if (!g_real.module) {
            std::vector<wchar_t> sysDir(MAX_PATH);
            UINT len = GetSystemDirectoryW(sysDir.data(), static_cast<UINT>(sysDir.size()));
            if (len >= sysDir.size()) {
                sysDir.resize(len + 1);
                len = GetSystemDirectoryW(sysDir.data(), static_cast<UINT>(sysDir.size()));
            }

            if (len == 0) {
                bridge::Logger::Error("GetSystemDirectoryW failed (err=%lu)",
                                      static_cast<unsigned long>(GetLastError()));
                return;
            }

            loadedPath.assign(sysDir.data(), len);
            loadedPath += L"\\d3d9.dll";
            g_real.module = LoadLibraryW(loadedPath.c_str());
            if (!g_real.module) {
                bridge::Logger::Error("LoadLibraryW(%ls) failed (err=%lu)",
                                      loadedPath.c_str(),
                                      static_cast<unsigned long>(GetLastError()));
                return;
            }
        }

        g_real.Direct3DCreate9 = ResolveExport<PFN_Direct3DCreate9>(g_real.module, "Direct3DCreate9");
        g_real.Direct3DCreate9Ex = ResolveExport<PFN_Direct3DCreate9Ex>(g_real.module, "Direct3DCreate9Ex");
        g_real.D3DPERF_BeginEvent = ResolveExport<PFN_D3DPERF_BeginEvent>(g_real.module, "D3DPERF_BeginEvent");
        g_real.D3DPERF_EndEvent = ResolveExport<PFN_D3DPERF_EndEvent>(g_real.module, "D3DPERF_EndEvent");
        g_real.D3DPERF_GetStatus = ResolveExport<PFN_D3DPERF_GetStatus>(g_real.module, "D3DPERF_GetStatus");
        g_real.D3DPERF_QueryRepeatFrame = ResolveExport<PFN_D3DPERF_QueryRepeatFrame>(g_real.module, "D3DPERF_QueryRepeatFrame");
        g_real.D3DPERF_SetMarker = ResolveExport<PFN_D3DPERF_SetMarker>(g_real.module, "D3DPERF_SetMarker");
        g_real.D3DPERF_SetOptions = ResolveExport<PFN_D3DPERF_SetOptions>(g_real.module, "D3DPERF_SetOptions");
        g_real.D3DPERF_SetRegion = ResolveExport<PFN_D3DPERF_SetRegion>(g_real.module, "D3DPERF_SetRegion");
        g_real.DebugSetLevel = ResolveExport<PFN_DebugSetLevel>(g_real.module, "DebugSetLevel");
        g_real.DebugSetMute = ResolveExport<PFN_DebugSetMute>(g_real.module, "DebugSetMute");
        g_real.Direct3DShaderValidatorCreate9 = ResolveExport<PFN_Direct3DShaderValidatorCreate9>(g_real.module, "Direct3DShaderValidatorCreate9");
        g_real.PSGPError = ResolveExport<PFN_PSGPError>(g_real.module, "PSGPError");
        g_real.PSGPSampleTexture = ResolveExport<PFN_PSGPSampleTexture>(g_real.module, "PSGPSampleTexture");

#if defined(_WIN64)
        constexpr const char* kArch = "x64";
#else
        constexpr const char* kArch = "Win32(x86)";
#endif
        bridge::Logger::Info("enb_amd_fix + D3D9PresentBridge initialized (%s)", kArch);
        bridge::Logger::Info("Loaded downstream %s: %ls",
                             g_real.usingNextProxy ? "NextProxy" : "system d3d9.dll",
                             loadedPath.c_str());
        if (cfg.TargetFpsAuto) {
            bridge::Logger::Info(
                "Config loaded (fromIni=%s[%ls], EnableBridge=%s, FilterInvalidRenderStates=%s, LogLevel=%d, ForceBorderless=%s, BufferCount=%u, MaxFrameLatency=%u, AllowTearing=%s, ForceVsyncOff=%s, ForceMultithreadedDevice=%s, MaxWaitUs=%u, LowLatencyPacing=%s, TargetFps=Auto)",
                cfg.LoadedFromFile ? "true" : "false",
                cfg.LoadedFromFile ? cfg.LoadedConfigName.c_str() : L"defaults",
                cfg.EnableBridge ? "true" : "false",
                cfg.FilterInvalidRenderStates ? "true" : "false",
                cfg.LogLevel,
                cfg.ForceBorderlessFullscreen ? "true" : "false",
                cfg.BufferCount,
                cfg.MaxFrameLatency,
                cfg.AllowTearing ? "true" : "false",
                cfg.ForceVsyncOff ? "true" : "false",
                cfg.ForceMultithreadedDevice ? "true" : "false",
                cfg.MaxWaitMicroseconds,
                cfg.LowLatencyPacing ? "true" : "false");
        } else {
            bridge::Logger::Info(
                "Config loaded (fromIni=%s[%ls], EnableBridge=%s, FilterInvalidRenderStates=%s, LogLevel=%d, ForceBorderless=%s, BufferCount=%u, MaxFrameLatency=%u, AllowTearing=%s, ForceVsyncOff=%s, ForceMultithreadedDevice=%s, MaxWaitUs=%u, LowLatencyPacing=%s, TargetFps=%.2f)",
                cfg.LoadedFromFile ? "true" : "false",
                cfg.LoadedFromFile ? cfg.LoadedConfigName.c_str() : L"defaults",
                cfg.EnableBridge ? "true" : "false",
                cfg.FilterInvalidRenderStates ? "true" : "false",
                cfg.LogLevel,
                cfg.ForceBorderlessFullscreen ? "true" : "false",
                cfg.BufferCount,
                cfg.MaxFrameLatency,
                cfg.AllowTearing ? "true" : "false",
                cfg.ForceVsyncOff ? "true" : "false",
                cfg.ForceMultithreadedDevice ? "true" : "false",
                cfg.MaxWaitMicroseconds,
                cfg.LowLatencyPacing ? "true" : "false",
                cfg.TargetFps);
        }
        if (g_real.usingNextProxy && cfg.EnableBridge) {
            bridge::Logger::Info("NextProxy is configured (%ls); bypassing built-in DX11 bridge while keeping AMD SetRenderState fix active",
                                 loadedPath.c_str());
        }
    });
}

// Lightweight pass-through D3D9/Device9 wrappers with AMD DXNAVI SetRenderState fix.
// Used when EnableBridge=false, NextProxy chaining is active, or D3D9Ex upgrade fails.
class FixD3D9;

class FixDevice9 final : public IDirect3DDevice9Ex {
public:
    FixDevice9(IDirect3DDevice9* real, FixD3D9* parent, bool isEx, bool filterInvalidRenderStates);
    ~FixDevice9();

    STDMETHOD(QueryInterface)(REFIID riid, void** ppvObj) override;
    STDMETHOD_(ULONG, AddRef)() override;
    STDMETHOD_(ULONG, Release)() override;

    STDMETHOD(TestCooperativeLevel)() override { return m_real->TestCooperativeLevel(); }
    STDMETHOD_(UINT, GetAvailableTextureMem)() override { return m_real->GetAvailableTextureMem(); }
    STDMETHOD(EvictManagedResources)() override { return m_real->EvictManagedResources(); }
    STDMETHOD(GetDirect3D)(IDirect3D9** ppD3D9) override;
    STDMETHOD(GetDeviceCaps)(D3DCAPS9* pCaps) override { return m_real->GetDeviceCaps(pCaps); }
    STDMETHOD(GetDisplayMode)(UINT iSwapChain, D3DDISPLAYMODE* pMode) override { return m_real->GetDisplayMode(iSwapChain, pMode); }
    STDMETHOD(GetCreationParameters)(D3DDEVICE_CREATION_PARAMETERS* pParameters) override { return m_real->GetCreationParameters(pParameters); }
    STDMETHOD(SetCursorProperties)(UINT XHotSpot, UINT YHotSpot, IDirect3DSurface9* pCursorBitmap) override { return m_real->SetCursorProperties(XHotSpot, YHotSpot, pCursorBitmap); }
    STDMETHOD_(void, SetCursorPosition)(int X, int Y, DWORD Flags) override { m_real->SetCursorPosition(X, Y, Flags); }
    STDMETHOD_(BOOL, ShowCursor)(BOOL bShow) override { return m_real->ShowCursor(bShow); }
    STDMETHOD(CreateAdditionalSwapChain)(D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DSwapChain9** pSwapChain) override { return m_real->CreateAdditionalSwapChain(pPresentationParameters, pSwapChain); }
    STDMETHOD(GetSwapChain)(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain) override { return m_real->GetSwapChain(iSwapChain, pSwapChain); }
    STDMETHOD_(UINT, GetNumberOfSwapChains)() override { return m_real->GetNumberOfSwapChains(); }
    STDMETHOD(Reset)(D3DPRESENT_PARAMETERS* pPresentationParameters) override { return m_real->Reset(pPresentationParameters); }
    STDMETHOD(Present)(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion) override { return m_real->Present(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion); }
    STDMETHOD(GetBackBuffer)(UINT iSwapChain, UINT iBackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface9** ppBackBuffer) override { return m_real->GetBackBuffer(iSwapChain, iBackBuffer, Type, ppBackBuffer); }
    STDMETHOD(GetRasterStatus)(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus) override { return m_real->GetRasterStatus(iSwapChain, pRasterStatus); }
    STDMETHOD(SetDialogBoxMode)(BOOL bEnableDialogs) override { return m_real->SetDialogBoxMode(bEnableDialogs); }
    STDMETHOD_(void, SetGammaRamp)(UINT iSwapChain, DWORD Flags, CONST D3DGAMMARAMP* pRamp) override { m_real->SetGammaRamp(iSwapChain, Flags, pRamp); }
    STDMETHOD_(void, GetGammaRamp)(UINT iSwapChain, D3DGAMMARAMP* pRamp) override { m_real->GetGammaRamp(iSwapChain, pRamp); }
    STDMETHOD(CreateTexture)(UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DTexture9** ppTexture, HANDLE* pSharedHandle) override { return m_real->CreateTexture(Width, Height, Levels, Usage, Format, Pool, ppTexture, pSharedHandle); }
    STDMETHOD(CreateVolumeTexture)(UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DVolumeTexture9** ppVolumeTexture, HANDLE* pSharedHandle) override { return m_real->CreateVolumeTexture(Width, Height, Depth, Levels, Usage, Format, Pool, ppVolumeTexture, pSharedHandle); }
    STDMETHOD(CreateCubeTexture)(UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DCubeTexture9** ppCubeTexture, HANDLE* pSharedHandle) override { return m_real->CreateCubeTexture(EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture, pSharedHandle); }
    STDMETHOD(CreateVertexBuffer)(UINT Length, DWORD Usage, DWORD FVF, D3DPOOL Pool, IDirect3DVertexBuffer9** ppVertexBuffer, HANDLE* pSharedHandle) override { return m_real->CreateVertexBuffer(Length, Usage, FVF, Pool, ppVertexBuffer, pSharedHandle); }
    STDMETHOD(CreateIndexBuffer)(UINT Length, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DIndexBuffer9** ppIndexBuffer, HANDLE* pSharedHandle) override { return m_real->CreateIndexBuffer(Length, Usage, Format, Pool, ppIndexBuffer, pSharedHandle); }
    STDMETHOD(CreateRenderTarget)(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override { return m_real->CreateRenderTarget(Width, Height, Format, MultiSample, MultisampleQuality, Lockable, ppSurface, pSharedHandle); }
    STDMETHOD(CreateDepthStencilSurface)(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override { return m_real->CreateDepthStencilSurface(Width, Height, Format, MultiSample, MultisampleQuality, Discard, ppSurface, pSharedHandle); }
    STDMETHOD(UpdateSurface)(IDirect3DSurface9* pSourceSurface, CONST RECT* pSourceRect, IDirect3DSurface9* pDestinationSurface, CONST POINT* pDestPoint) override { return m_real->UpdateSurface(pSourceSurface, pSourceRect, pDestinationSurface, pDestPoint); }
    STDMETHOD(UpdateTexture)(IDirect3DBaseTexture9* pSourceTexture, IDirect3DBaseTexture9* pDestinationTexture) override { return m_real->UpdateTexture(pSourceTexture, pDestinationTexture); }
    STDMETHOD(GetRenderTargetData)(IDirect3DSurface9* pRenderTarget, IDirect3DSurface9* pDestSurface) override { return m_real->GetRenderTargetData(pRenderTarget, pDestSurface); }
    STDMETHOD(GetFrontBufferData)(UINT iSwapChain, IDirect3DSurface9* pDestSurface) override { return m_real->GetFrontBufferData(iSwapChain, pDestSurface); }
    STDMETHOD(StretchRect)(IDirect3DSurface9* pSourceSurface, CONST RECT* pSourceRect, IDirect3DSurface9* pDestSurface, CONST RECT* pDestRect, D3DTEXTUREFILTERTYPE Filter) override { return m_real->StretchRect(pSourceSurface, pSourceRect, pDestSurface, pDestRect, Filter); }
    STDMETHOD(ColorFill)(IDirect3DSurface9* pSurface, CONST RECT* pRect, D3DCOLOR color) override { return m_real->ColorFill(pSurface, pRect, color); }
    STDMETHOD(CreateOffscreenPlainSurface)(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle) override { return m_real->CreateOffscreenPlainSurface(Width, Height, Format, Pool, ppSurface, pSharedHandle); }
    STDMETHOD(SetRenderTarget)(DWORD RenderTargetIndex, IDirect3DSurface9* pRenderTarget) override { return m_real->SetRenderTarget(RenderTargetIndex, pRenderTarget); }
    STDMETHOD(GetRenderTarget)(DWORD RenderTargetIndex, IDirect3DSurface9** ppRenderTarget) override { return m_real->GetRenderTarget(RenderTargetIndex, ppRenderTarget); }
    STDMETHOD(SetDepthStencilSurface)(IDirect3DSurface9* pNewZStencil) override { return m_real->SetDepthStencilSurface(pNewZStencil); }
    STDMETHOD(GetDepthStencilSurface)(IDirect3DSurface9** ppZStencilSurface) override { return m_real->GetDepthStencilSurface(ppZStencilSurface); }
    STDMETHOD(BeginScene)() override { return m_real->BeginScene(); }
    STDMETHOD(EndScene)() override { return m_real->EndScene(); }
    STDMETHOD(Clear)(DWORD Count, CONST D3DRECT* pRects, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil) override { return m_real->Clear(Count, pRects, Flags, Color, Z, Stencil); }
    STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX* pMatrix) override { return m_real->SetTransform(State, pMatrix); }
    STDMETHOD(GetTransform)(D3DTRANSFORMSTATETYPE State, D3DMATRIX* pMatrix) override { return m_real->GetTransform(State, pMatrix); }
    STDMETHOD(MultiplyTransform)(D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX* pMatrix) override { return m_real->MultiplyTransform(State, pMatrix); }
    STDMETHOD(SetViewport)(CONST D3DVIEWPORT9* pViewport) override { return m_real->SetViewport(pViewport); }
    STDMETHOD(GetViewport)(D3DVIEWPORT9* pViewport) override { return m_real->GetViewport(pViewport); }
    STDMETHOD(SetMaterial)(CONST D3DMATERIAL9* pMaterial) override { return m_real->SetMaterial(pMaterial); }
    STDMETHOD(GetMaterial)(D3DMATERIAL9* pMaterial) override { return m_real->GetMaterial(pMaterial); }
    STDMETHOD(SetLight)(DWORD Index, CONST D3DLIGHT9* pLight) override { return m_real->SetLight(Index, pLight); }
    STDMETHOD(GetLight)(DWORD Index, D3DLIGHT9* pLight) override { return m_real->GetLight(Index, pLight); }
    STDMETHOD(LightEnable)(DWORD Index, BOOL Enable) override { return m_real->LightEnable(Index, Enable); }
    STDMETHOD(GetLightEnable)(DWORD Index, BOOL* pEnable) override { return m_real->GetLightEnable(Index, pEnable); }
    STDMETHOD(SetClipPlane)(DWORD Index, CONST float* pPlane) override { return m_real->SetClipPlane(Index, pPlane); }
    STDMETHOD(GetClipPlane)(DWORD Index, float* pPlane) override { return m_real->GetClipPlane(Index, pPlane); }
    STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE State, DWORD Value) override {
        if (m_filterInvalidRenderStates && bridge::IsOutOfRangeEnumRenderState(State, Value)) {
            return D3D_OK;
        }
        return m_real->SetRenderState(State, Value);
    }
    STDMETHOD(GetRenderState)(D3DRENDERSTATETYPE State, DWORD* pValue) override { return m_real->GetRenderState(State, pValue); }
    STDMETHOD(CreateStateBlock)(D3DSTATEBLOCKTYPE Type, IDirect3DStateBlock9** ppSB) override { return m_real->CreateStateBlock(Type, ppSB); }
    STDMETHOD(BeginStateBlock)() override { return m_real->BeginStateBlock(); }
    STDMETHOD(EndStateBlock)(IDirect3DStateBlock9** ppSB) override { return m_real->EndStateBlock(ppSB); }
    STDMETHOD(SetClipStatus)(CONST D3DCLIPSTATUS9* pClipStatus) override { return m_real->SetClipStatus(pClipStatus); }
    STDMETHOD(GetClipStatus)(D3DCLIPSTATUS9* pClipStatus) override { return m_real->GetClipStatus(pClipStatus); }
    STDMETHOD(GetTexture)(DWORD Stage, IDirect3DBaseTexture9** ppTexture) override { return m_real->GetTexture(Stage, ppTexture); }
    STDMETHOD(SetTexture)(DWORD Stage, IDirect3DBaseTexture9* pTexture) override { return m_real->SetTexture(Stage, pTexture); }
    STDMETHOD(GetTextureStageState)(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD* pValue) override { return m_real->GetTextureStageState(Stage, Type, pValue); }
    STDMETHOD(SetTextureStageState)(DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD Value) override { return m_real->SetTextureStageState(Stage, Type, Value); }
    STDMETHOD(GetSamplerState)(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD* pValue) override { return m_real->GetSamplerState(Sampler, Type, pValue); }
    STDMETHOD(SetSamplerState)(DWORD Sampler, D3DSAMPLERSTATETYPE Type, DWORD Value) override { return m_real->SetSamplerState(Sampler, Type, Value); }
    STDMETHOD(ValidateDevice)(DWORD* pNumPasses) override { return m_real->ValidateDevice(pNumPasses); }
    STDMETHOD(SetPaletteEntries)(UINT PaletteNumber, CONST PALETTEENTRY* pEntries) override { return m_real->SetPaletteEntries(PaletteNumber, pEntries); }
    STDMETHOD(GetPaletteEntries)(UINT PaletteNumber, PALETTEENTRY* pEntries) override { return m_real->GetPaletteEntries(PaletteNumber, pEntries); }
    STDMETHOD(SetCurrentTexturePalette)(UINT PaletteNumber) override { return m_real->SetCurrentTexturePalette(PaletteNumber); }
    STDMETHOD(GetCurrentTexturePalette)(UINT* PaletteNumber) override { return m_real->GetCurrentTexturePalette(PaletteNumber); }
    STDMETHOD(SetScissorRect)(CONST RECT* pRect) override { return m_real->SetScissorRect(pRect); }
    STDMETHOD(GetScissorRect)(RECT* pRect) override { return m_real->GetScissorRect(pRect); }
    STDMETHOD(SetSoftwareVertexProcessing)(BOOL bSoftware) override { return m_real->SetSoftwareVertexProcessing(bSoftware); }
    STDMETHOD_(BOOL, GetSoftwareVertexProcessing)() override { return m_real->GetSoftwareVertexProcessing(); }
    STDMETHOD(SetNPatchMode)(float nSegments) override { return m_real->SetNPatchMode(nSegments); }
    STDMETHOD_(float, GetNPatchMode)() override { return m_real->GetNPatchMode(); }
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE PrimitiveType, UINT StartVertex, UINT PrimitiveCount) override { return m_real->DrawPrimitive(PrimitiveType, StartVertex, PrimitiveCount); }
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE PrimitiveType, INT BaseVertexIndex, UINT MinVertexIndex, UINT NumVertices, UINT startIndex, UINT primCount) override { return m_real->DrawIndexedPrimitive(PrimitiveType, BaseVertexIndex, MinVertexIndex, NumVertices, startIndex, primCount); }
    STDMETHOD(DrawPrimitiveUP)(D3DPRIMITIVETYPE PrimitiveType, UINT PrimitiveCount, CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride) override { return m_real->DrawPrimitiveUP(PrimitiveType, PrimitiveCount, pVertexStreamZeroData, VertexStreamZeroStride); }
    STDMETHOD(DrawIndexedPrimitiveUP)(D3DPRIMITIVETYPE PrimitiveType, UINT MinVertexIndex, UINT NumVertices, UINT PrimitiveCount, CONST void* pIndexData, D3DFORMAT IndexDataFormat, CONST void* pVertexStreamZeroData, UINT VertexStreamZeroStride) override { return m_real->DrawIndexedPrimitiveUP(PrimitiveType, MinVertexIndex, NumVertices, PrimitiveCount, pIndexData, IndexDataFormat, pVertexStreamZeroData, VertexStreamZeroStride); }
    STDMETHOD(ProcessVertices)(UINT SrcStartIndex, UINT DestIndex, UINT VertexCount, IDirect3DVertexBuffer9* pDestBuffer, IDirect3DVertexDeclaration9* pVertexDecl, DWORD Flags) override { return m_real->ProcessVertices(SrcStartIndex, DestIndex, VertexCount, pDestBuffer, pVertexDecl, Flags); }
    STDMETHOD(CreateVertexDeclaration)(CONST D3DVERTEXELEMENT9* pVertexElements, IDirect3DVertexDeclaration9** ppDecl) override { return m_real->CreateVertexDeclaration(pVertexElements, ppDecl); }
    STDMETHOD(SetVertexDeclaration)(IDirect3DVertexDeclaration9* pDecl) override { return m_real->SetVertexDeclaration(pDecl); }
    STDMETHOD(GetVertexDeclaration)(IDirect3DVertexDeclaration9** ppDecl) override { return m_real->GetVertexDeclaration(ppDecl); }
    STDMETHOD(SetFVF)(DWORD FVF) override { return m_real->SetFVF(FVF); }
    STDMETHOD(GetFVF)(DWORD* pFVF) override { return m_real->GetFVF(pFVF); }
    STDMETHOD(CreateVertexShader)(CONST DWORD* pFunction, IDirect3DVertexShader9** ppShader) override { return m_real->CreateVertexShader(pFunction, ppShader); }
    STDMETHOD(SetVertexShader)(IDirect3DVertexShader9* pShader) override { return m_real->SetVertexShader(pShader); }
    STDMETHOD(GetVertexShader)(IDirect3DVertexShader9** ppShader) override { return m_real->GetVertexShader(ppShader); }
    STDMETHOD(SetVertexShaderConstantF)(UINT StartRegister, CONST float* pConstantData, UINT Vector4fCount) override { return m_real->SetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
    STDMETHOD(GetVertexShaderConstantF)(UINT StartRegister, float* pConstantData, UINT Vector4fCount) override { return m_real->GetVertexShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
    STDMETHOD(SetVertexShaderConstantI)(UINT StartRegister, CONST int* pConstantData, UINT Vector4iCount) override { return m_real->SetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
    STDMETHOD(GetVertexShaderConstantI)(UINT StartRegister, int* pConstantData, UINT Vector4iCount) override { return m_real->GetVertexShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
    STDMETHOD(SetVertexShaderConstantB)(UINT StartRegister, CONST BOOL* pConstantData, UINT BoolCount) override { return m_real->SetVertexShaderConstantB(StartRegister, pConstantData, BoolCount); }
    STDMETHOD(GetVertexShaderConstantB)(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) override { return m_real->GetVertexShaderConstantB(StartRegister, pConstantData, BoolCount); }
    STDMETHOD(SetStreamSource)(UINT StreamNumber, IDirect3DVertexBuffer9* pStreamData, UINT OffsetInBytes, UINT Stride) override { return m_real->SetStreamSource(StreamNumber, pStreamData, OffsetInBytes, Stride); }
    STDMETHOD(GetStreamSource)(UINT StreamNumber, IDirect3DVertexBuffer9** ppStreamData, UINT* pOffsetInBytes, UINT* pStride) override { return m_real->GetStreamSource(StreamNumber, ppStreamData, pOffsetInBytes, pStride); }
    STDMETHOD(SetStreamSourceFreq)(UINT StreamNumber, UINT Setting) override { return m_real->SetStreamSourceFreq(StreamNumber, Setting); }
    STDMETHOD(GetStreamSourceFreq)(UINT StreamNumber, UINT* pSetting) override { return m_real->GetStreamSourceFreq(StreamNumber, pSetting); }
    STDMETHOD(SetIndices)(IDirect3DIndexBuffer9* pIndexData) override { return m_real->SetIndices(pIndexData); }
    STDMETHOD(GetIndices)(IDirect3DIndexBuffer9** ppIndexData) override { return m_real->GetIndices(ppIndexData); }
    STDMETHOD(CreatePixelShader)(CONST DWORD* pFunction, IDirect3DPixelShader9** ppShader) override { return m_real->CreatePixelShader(pFunction, ppShader); }
    STDMETHOD(SetPixelShader)(IDirect3DPixelShader9* pShader) override { return m_real->SetPixelShader(pShader); }
    STDMETHOD(GetPixelShader)(IDirect3DPixelShader9** ppShader) override { return m_real->GetPixelShader(ppShader); }
    STDMETHOD(SetPixelShaderConstantF)(UINT StartRegister, CONST float* pConstantData, UINT Vector4fCount) override { return m_real->SetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
    STDMETHOD(GetPixelShaderConstantF)(UINT StartRegister, float* pConstantData, UINT Vector4fCount) override { return m_real->GetPixelShaderConstantF(StartRegister, pConstantData, Vector4fCount); }
    STDMETHOD(SetPixelShaderConstantI)(UINT StartRegister, CONST int* pConstantData, UINT Vector4iCount) override { return m_real->SetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
    STDMETHOD(GetPixelShaderConstantI)(UINT StartRegister, int* pConstantData, UINT Vector4iCount) override { return m_real->GetPixelShaderConstantI(StartRegister, pConstantData, Vector4iCount); }
    STDMETHOD(SetPixelShaderConstantB)(UINT StartRegister, CONST BOOL* pConstantData, UINT BoolCount) override { return m_real->SetPixelShaderConstantB(StartRegister, pConstantData, BoolCount); }
    STDMETHOD(GetPixelShaderConstantB)(UINT StartRegister, BOOL* pConstantData, UINT BoolCount) override { return m_real->GetPixelShaderConstantB(StartRegister, pConstantData, BoolCount); }
    STDMETHOD(DrawRectPatch)(UINT Handle, CONST float* pNumSegs, CONST D3DRECTPATCH_INFO* pRectPatchInfo) override { return m_real->DrawRectPatch(Handle, pNumSegs, pRectPatchInfo); }
    STDMETHOD(DrawTriPatch)(UINT Handle, CONST float* pNumSegs, CONST D3DTRIPATCH_INFO* pTriPatchInfo) override { return m_real->DrawTriPatch(Handle, pNumSegs, pTriPatchInfo); }
    STDMETHOD(DeletePatch)(UINT Handle) override { return m_real->DeletePatch(Handle); }
    STDMETHOD(CreateQuery)(D3DQUERYTYPE Type, IDirect3DQuery9** ppQuery) override { return m_real->CreateQuery(Type, ppQuery); }

    // IDirect3DDevice9Ex
    STDMETHOD(SetConvolutionMonoKernel)(UINT width, UINT height, float* rows, float* columns) override { return m_realEx ? m_realEx->SetConvolutionMonoKernel(width, height, rows, columns) : E_NOTIMPL; }
    STDMETHOD(ComposeRects)(IDirect3DSurface9* pSrc, IDirect3DSurface9* pDst, IDirect3DVertexBuffer9* pSrcRectDescs, UINT NumRects, IDirect3DVertexBuffer9* pDstRectDescs, D3DCOMPOSERECTSOP Operation, int Xoffset, int Yoffset) override { return m_realEx ? m_realEx->ComposeRects(pSrc, pDst, pSrcRectDescs, NumRects, pDstRectDescs, Operation, Xoffset, Yoffset) : E_NOTIMPL; }
    STDMETHOD(PresentEx)(CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags) override { return m_realEx ? m_realEx->PresentEx(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags) : E_NOTIMPL; }
    STDMETHOD(GetGPUThreadPriority)(INT* pPriority) override { return m_realEx ? m_realEx->GetGPUThreadPriority(pPriority) : E_NOTIMPL; }
    STDMETHOD(SetGPUThreadPriority)(INT Priority) override { return m_realEx ? m_realEx->SetGPUThreadPriority(Priority) : E_NOTIMPL; }
    STDMETHOD(WaitForVBlank)(UINT iSwapChain) override { return m_realEx ? m_realEx->WaitForVBlank(iSwapChain) : E_NOTIMPL; }
    STDMETHOD(CheckResourceResidency)(IDirect3DResource9** pResourceArray, UINT32 NumResources) override { return m_realEx ? m_realEx->CheckResourceResidency(pResourceArray, NumResources) : E_NOTIMPL; }
    STDMETHOD(SetMaximumFrameLatency)(UINT MaxLatency) override { return m_realEx ? m_realEx->SetMaximumFrameLatency(MaxLatency) : E_NOTIMPL; }
    STDMETHOD(GetMaximumFrameLatency)(UINT* pMaxLatency) override { return m_realEx ? m_realEx->GetMaximumFrameLatency(pMaxLatency) : E_NOTIMPL; }
    STDMETHOD(CheckDeviceState)(HWND hDestinationWindow) override { return m_realEx ? m_realEx->CheckDeviceState(hDestinationWindow) : E_NOTIMPL; }
    STDMETHOD(CreateRenderTargetEx)(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Lockable, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) override { return m_realEx ? m_realEx->CreateRenderTargetEx(Width, Height, Format, MultiSample, MultisampleQuality, Lockable, ppSurface, pSharedHandle, Usage) : E_NOTIMPL; }
    STDMETHOD(CreateOffscreenPlainSurfaceEx)(UINT Width, UINT Height, D3DFORMAT Format, D3DPOOL Pool, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) override { return m_realEx ? m_realEx->CreateOffscreenPlainSurfaceEx(Width, Height, Format, Pool, ppSurface, pSharedHandle, Usage) : E_NOTIMPL; }
    STDMETHOD(CreateDepthStencilSurfaceEx)(UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, DWORD MultisampleQuality, BOOL Discard, IDirect3DSurface9** ppSurface, HANDLE* pSharedHandle, DWORD Usage) override { return m_realEx ? m_realEx->CreateDepthStencilSurfaceEx(Width, Height, Format, MultiSample, MultisampleQuality, Discard, ppSurface, pSharedHandle, Usage) : E_NOTIMPL; }
    STDMETHOD(ResetEx)(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode) override { return m_realEx ? m_realEx->ResetEx(pPresentationParameters, pFullscreenDisplayMode) : E_NOTIMPL; }
    STDMETHOD(GetDisplayModeEx)(UINT iSwapChain, D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) override { return m_realEx ? m_realEx->GetDisplayModeEx(iSwapChain, pMode, pRotation) : E_NOTIMPL; }

private:
    LONG m_refCount = 1;
    IDirect3DDevice9* m_real = nullptr;
    IDirect3DDevice9Ex* m_realEx = nullptr;
    FixD3D9* m_parent = nullptr;
    bool m_filterInvalidRenderStates = true;
};

class FixD3D9 final : public IDirect3D9Ex {
public:
    FixD3D9(IDirect3D9* real, bool isEx, bool filterInvalidRenderStates)
        : m_real(real), m_filterInvalidRenderStates(filterInvalidRenderStates) {
        if (isEx) {
            m_real->QueryInterface(__uuidof(IDirect3D9Ex), reinterpret_cast<void**>(&m_realEx));
        }
    }
    ~FixD3D9() {
        if (m_realEx) { m_realEx->Release(); m_realEx = nullptr; }
        if (m_real) { m_real->Release(); m_real = nullptr; }
    }

    STDMETHOD(QueryInterface)(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3D9)) {
            *ppvObj = static_cast<IDirect3D9*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == __uuidof(IDirect3D9Ex)) {
            if (!m_realEx) {
                IDirect3D9Ex* ex = nullptr;
                HRESULT hr = m_real->QueryInterface(__uuidof(IDirect3D9Ex), reinterpret_cast<void**>(&ex));
                if (FAILED(hr)) return hr;
                m_realEx = ex;
            }
            *ppvObj = static_cast<IDirect3D9Ex*>(this);
            AddRef();
            return S_OK;
        }
        return m_real->QueryInterface(riid, ppvObj);
    }
    STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&m_refCount); }
    STDMETHOD_(ULONG, Release)() override {
        ULONG r = InterlockedDecrement(&m_refCount);
        if (r == 0) delete this;
        return r;
    }

    STDMETHOD(RegisterSoftwareDevice)(void* pInitializeFunction) override { return m_real->RegisterSoftwareDevice(pInitializeFunction); }
    STDMETHOD_(UINT, GetAdapterCount)() override { return m_real->GetAdapterCount(); }
    STDMETHOD(GetAdapterIdentifier)(UINT Adapter, DWORD Flags, D3DADAPTER_IDENTIFIER9* pIdentifier) override { return m_real->GetAdapterIdentifier(Adapter, Flags, pIdentifier); }
    STDMETHOD_(UINT, GetAdapterModeCount)(UINT Adapter, D3DFORMAT Format) override { return m_real->GetAdapterModeCount(Adapter, Format); }
    STDMETHOD(EnumAdapterModes)(UINT Adapter, D3DFORMAT Format, UINT Mode, D3DDISPLAYMODE* pMode) override { return m_real->EnumAdapterModes(Adapter, Format, Mode, pMode); }
    STDMETHOD(GetAdapterDisplayMode)(UINT Adapter, D3DDISPLAYMODE* pMode) override { return m_real->GetAdapterDisplayMode(Adapter, pMode); }
    STDMETHOD(CheckDeviceType)(UINT Adapter, D3DDEVTYPE DevType, D3DFORMAT AdapterFormat, D3DFORMAT BackBufferFormat, BOOL bWindowed) override { return m_real->CheckDeviceType(Adapter, DevType, AdapterFormat, BackBufferFormat, bWindowed); }
    STDMETHOD(CheckDeviceFormat)(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, DWORD Usage, D3DRESOURCETYPE RType, D3DFORMAT CheckFormat) override { return m_real->CheckDeviceFormat(Adapter, DeviceType, AdapterFormat, Usage, RType, CheckFormat); }
    STDMETHOD(CheckDeviceMultiSampleType)(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SurfaceFormat, BOOL Windowed, D3DMULTISAMPLE_TYPE MultiSampleType, DWORD* pQualityLevels) override { return m_real->CheckDeviceMultiSampleType(Adapter, DeviceType, SurfaceFormat, Windowed, MultiSampleType, pQualityLevels); }
    STDMETHOD(CheckDepthStencilMatch)(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, D3DFORMAT RenderTargetFormat, D3DFORMAT DepthStencilFormat) override { return m_real->CheckDepthStencilMatch(Adapter, DeviceType, AdapterFormat, RenderTargetFormat, DepthStencilFormat); }
    STDMETHOD(CheckDeviceFormatConversion)(UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SourceFormat, D3DFORMAT TargetFormat) override { return m_real->CheckDeviceFormatConversion(Adapter, DeviceType, SourceFormat, TargetFormat); }
    STDMETHOD(GetDeviceCaps)(UINT Adapter, D3DDEVTYPE DeviceType, D3DCAPS9* pCaps) override { return m_real->GetDeviceCaps(Adapter, DeviceType, pCaps); }
    STDMETHOD_(HMONITOR, GetAdapterMonitor)(UINT Adapter) override { return m_real->GetAdapterMonitor(Adapter); }
    STDMETHOD(CreateDevice)(UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DDevice9** ppReturnedDeviceInterface) override {
        IDirect3DDevice9* realDev = nullptr;
        HRESULT hr = m_real->CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters, &realDev);
        if (SUCCEEDED(hr) && realDev && ppReturnedDeviceInterface) {
            *ppReturnedDeviceInterface = new FixDevice9(realDev, this, false, m_filterInvalidRenderStates);
        } else if (ppReturnedDeviceInterface) {
            *ppReturnedDeviceInterface = realDev;
        }
        return hr;
    }

    // IDirect3D9Ex
    STDMETHOD_(UINT, GetAdapterModeCountEx)(UINT Adapter, CONST D3DDISPLAYMODEFILTER* pFilter) override { return m_realEx ? m_realEx->GetAdapterModeCountEx(Adapter, pFilter) : 0; }
    STDMETHOD(EnumAdapterModesEx)(UINT Adapter, CONST D3DDISPLAYMODEFILTER* pFilter, UINT Mode, D3DDISPLAYMODEEX* pMode) override { return m_realEx ? m_realEx->EnumAdapterModesEx(Adapter, pFilter, Mode, pMode) : E_NOTIMPL; }
    STDMETHOD(GetAdapterDisplayModeEx)(UINT Adapter, D3DDISPLAYMODEEX* pMode, D3DDISPLAYROTATION* pRotation) override { return m_realEx ? m_realEx->GetAdapterDisplayModeEx(Adapter, pMode, pRotation) : E_NOTIMPL; }
    STDMETHOD(CreateDeviceEx)(UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode, IDirect3DDevice9Ex** ppReturnedDeviceInterface) override {
        if (!m_realEx) return E_NOTIMPL;
        IDirect3DDevice9Ex* realDevEx = nullptr;
        HRESULT hr = m_realEx->CreateDeviceEx(Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters, pFullscreenDisplayMode, &realDevEx);
        if (SUCCEEDED(hr) && realDevEx && ppReturnedDeviceInterface) {
            *ppReturnedDeviceInterface = new FixDevice9(realDevEx, this, true, m_filterInvalidRenderStates);
        } else if (ppReturnedDeviceInterface) {
            *ppReturnedDeviceInterface = realDevEx;
        }
        return hr;
    }
    STDMETHOD(GetAdapterLUID)(UINT Adapter, LUID* pLUID) override { return m_realEx ? m_realEx->GetAdapterLUID(Adapter, pLUID) : E_NOTIMPL; }

private:
    LONG m_refCount = 1;
    IDirect3D9* m_real = nullptr;
    IDirect3D9Ex* m_realEx = nullptr;
    bool m_filterInvalidRenderStates = true;
};

FixDevice9::FixDevice9(IDirect3DDevice9* real, FixD3D9* parent, bool isEx, bool filterInvalidRenderStates)
    : m_real(real), m_parent(parent), m_filterInvalidRenderStates(filterInvalidRenderStates) {
    if (m_parent) m_parent->AddRef();
    if (isEx) {
        m_real->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&m_realEx));
    }
}

FixDevice9::~FixDevice9() {
    if (m_realEx) { m_realEx->Release(); m_realEx = nullptr; }
    if (m_real) { m_real->Release(); m_real = nullptr; }
    if (m_parent) { m_parent->Release(); m_parent = nullptr; }
}

STDMETHODIMP FixDevice9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DDevice9)) {
        *ppvObj = static_cast<IDirect3DDevice9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == __uuidof(IDirect3DDevice9Ex)) {
        if (!m_realEx) {
            HRESULT hr = m_real->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&m_realEx));
            if (FAILED(hr)) return hr;
        }
        *ppvObj = static_cast<IDirect3DDevice9Ex*>(this);
        AddRef();
        return S_OK;
    }
    return m_real->QueryInterface(riid, ppvObj);
}

STDMETHODIMP_(ULONG) FixDevice9::AddRef() { return InterlockedIncrement(&m_refCount); }

STDMETHODIMP_(ULONG) FixDevice9::Release() {
    ULONG r = InterlockedDecrement(&m_refCount);
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP FixDevice9::GetDirect3D(IDirect3D9** ppD3D9) {
    if (!ppD3D9) return E_POINTER;
    *ppD3D9 = static_cast<IDirect3D9*>(m_parent);
    if (m_parent) m_parent->AddRef();
    return S_OK;
}

} // namespace

extern "C" {

IDirect3D9* WINAPI Proxy_Direct3DCreate9(UINT SDKVersion) {
    EnsureRealD3D9Loaded();
    const auto& cfg = bridge::GetConfig();
    const bool useBridge = cfg.EnableBridge && !g_real.usingNextProxy;

    if (!useBridge) {
        static std::once_flag s_bypassLogOnce;
        std::call_once(s_bypassLogOnce, [&]() {
            bridge::Logger::Info(
                "DX11 bridge inactive (EnableBridge=%s, usingNextProxy=%s); using native D3D9 passthrough with AMD SetRenderState fix (%s)",
                cfg.EnableBridge ? "true" : "false",
                g_real.usingNextProxy ? "true" : "false",
                cfg.FilterInvalidRenderStates ? "enabled" : "disabled");
        });
        IDirect3D9* real = g_real.Direct3DCreate9 ? g_real.Direct3DCreate9(SDKVersion) : nullptr;
        return real ? new FixD3D9(real, false, cfg.FilterInvalidRenderStates) : nullptr;
    }

    bridge::Logger::Info("Intercepted Direct3DCreate9(SDKVersion=%u) -> upgrading to D3D9Ex + DX11 PresentBridge", SDKVersion);
    if (!g_real.Direct3DCreate9Ex) {
        if (g_real.Direct3DCreate9) {
            bridge::Logger::Error("Real Direct3DCreate9Ex not resolved; falling back to Direct3DCreate9 with AMD fix");
            IDirect3D9* real = g_real.Direct3DCreate9(SDKVersion);
            return real ? new FixD3D9(real, false, cfg.FilterInvalidRenderStates) : nullptr;
        }
        return nullptr;
    }

    bridge::ComPtr<IDirect3D9Ex> realEx;
    const HRESULT hr = g_real.Direct3DCreate9Ex(D3D_SDK_VERSION, &realEx);
    if (FAILED(hr) || !realEx) {
        HR_LOG(hr, "Direct3DCreate9Ex(entry upgrade)");
        if (g_real.Direct3DCreate9) {
            IDirect3D9* real = g_real.Direct3DCreate9(SDKVersion);
            return real ? new FixD3D9(real, false, cfg.FilterInvalidRenderStates) : nullptr;
        }
        return nullptr;
    }

    return static_cast<IDirect3D9*>(new bridge::WrappedDirect3D9(realEx.Get(), cfg.ExposeD3D9ExToGame));
}

HRESULT WINAPI Proxy_Direct3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** ppD3D) {
    EnsureRealD3D9Loaded();
    if (!ppD3D) {
        return E_POINTER;
    }
    *ppD3D = nullptr;

    if (!g_real.Direct3DCreate9Ex) {
        bridge::Logger::Error("Real Direct3DCreate9Ex export not resolved");
        return E_NOINTERFACE;
    }

    const auto& cfg = bridge::GetConfig();
    const bool useBridge = cfg.EnableBridge && !g_real.usingNextProxy;

    if (!useBridge) {
        static std::once_flag s_bypassExLogOnce;
        std::call_once(s_bypassExLogOnce, [&]() {
            bridge::Logger::Info(
                "DX11 bridge inactive for Direct3DCreate9Ex (EnableBridge=%s, usingNextProxy=%s); using native D3D9Ex passthrough with AMD SetRenderState fix (%s)",
                cfg.EnableBridge ? "true" : "false",
                g_real.usingNextProxy ? "true" : "false",
                cfg.FilterInvalidRenderStates ? "enabled" : "disabled");
        });
        IDirect3D9Ex* realEx = nullptr;
        const HRESULT hr = g_real.Direct3DCreate9Ex(SDKVersion, &realEx);
        if (SUCCEEDED(hr) && realEx) {
            *ppD3D = new FixD3D9(realEx, true, cfg.FilterInvalidRenderStates);
        } else {
            *ppD3D = realEx;
        }
        return hr;
    }

    bridge::Logger::Info("Intercepted Direct3DCreate9Ex(SDKVersion=%u)", SDKVersion);
    bridge::ComPtr<IDirect3D9Ex> realEx;
    const HRESULT hr = g_real.Direct3DCreate9Ex(SDKVersion, &realEx);
    if (FAILED(hr) || !realEx) {
        HR_LOG(hr, "Direct3DCreate9Ex");
        return hr;
    }

    *ppD3D = new bridge::WrappedDirect3D9(realEx.Get(), true);
    return S_OK;
}

int WINAPI Proxy_D3DPERF_BeginEvent(D3DCOLOR col, LPCWSTR wszName) {
    EnsureRealD3D9Loaded();
    return g_real.D3DPERF_BeginEvent ? g_real.D3DPERF_BeginEvent(col, wszName) : 0;
}

int WINAPI Proxy_D3DPERF_EndEvent(void) {
    EnsureRealD3D9Loaded();
    return g_real.D3DPERF_EndEvent ? g_real.D3DPERF_EndEvent() : 0;
}

DWORD WINAPI Proxy_D3DPERF_GetStatus(void) {
    EnsureRealD3D9Loaded();
    return g_real.D3DPERF_GetStatus ? g_real.D3DPERF_GetStatus() : 0;
}

BOOL WINAPI Proxy_D3DPERF_QueryRepeatFrame(void) {
    EnsureRealD3D9Loaded();
    return g_real.D3DPERF_QueryRepeatFrame ? g_real.D3DPERF_QueryRepeatFrame() : FALSE;
}

void WINAPI Proxy_D3DPERF_SetMarker(D3DCOLOR col, LPCWSTR wszName) {
    EnsureRealD3D9Loaded();
    if (g_real.D3DPERF_SetMarker) {
        g_real.D3DPERF_SetMarker(col, wszName);
    }
}

void WINAPI Proxy_D3DPERF_SetOptions(DWORD dwOptions) {
    EnsureRealD3D9Loaded();
    if (g_real.D3DPERF_SetOptions) {
        g_real.D3DPERF_SetOptions(dwOptions);
    }
}

void WINAPI Proxy_D3DPERF_SetRegion(D3DCOLOR col, LPCWSTR wszName) {
    EnsureRealD3D9Loaded();
    if (g_real.D3DPERF_SetRegion) {
        g_real.D3DPERF_SetRegion(col, wszName);
    }
}

void WINAPI Proxy_DebugSetLevel(void) {
    EnsureRealD3D9Loaded();
    if (g_real.DebugSetLevel) {
        g_real.DebugSetLevel();
    }
}

void WINAPI Proxy_DebugSetMute(void) {
    EnsureRealD3D9Loaded();
    if (g_real.DebugSetMute) {
        g_real.DebugSetMute();
    }
}

void* WINAPI Proxy_Direct3DShaderValidatorCreate9(void) {
    EnsureRealD3D9Loaded();
    return g_real.Direct3DShaderValidatorCreate9 ? g_real.Direct3DShaderValidatorCreate9() : nullptr;
}

void WINAPI Proxy_PSGPError(void* pProcessVertices, UINT errorId, UINT message) {
    EnsureRealD3D9Loaded();
    if (g_real.PSGPError) {
        g_real.PSGPError(pProcessVertices, errorId, message);
    }
}

void WINAPI Proxy_PSGPSampleTexture(void* pProcessVertices, UINT stage, float (*coord)[4], UINT count, float (*result)[4]) {
    EnsureRealD3D9Loaded();
    if (g_real.PSGPSampleTexture) {
        g_real.PSGPSampleTexture(pProcessVertices, stage, coord, count, result);
    }
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        bridge::SetProxyModule(hModule);
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
