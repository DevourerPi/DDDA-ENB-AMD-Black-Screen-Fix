#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>

namespace {

static INIT_ONCE g_d3d9InitOnce = INIT_ONCE_STATIC_INIT;
static HMODULE g_selfModule = nullptr;
static HMODULE g_realD3D9 = nullptr;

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

static PFN_Direct3DCreate9 pfnDirect3DCreate9 = nullptr;
static PFN_Direct3DCreate9Ex pfnDirect3DCreate9Ex = nullptr;
static PFN_D3DPERF_BeginEvent pfnD3DPERF_BeginEvent = nullptr;
static PFN_D3DPERF_EndEvent pfnD3DPERF_EndEvent = nullptr;
static PFN_D3DPERF_GetStatus pfnD3DPERF_GetStatus = nullptr;
static PFN_D3DPERF_QueryRepeatFrame pfnD3DPERF_QueryRepeatFrame = nullptr;
static PFN_D3DPERF_SetMarker pfnD3DPERF_SetMarker = nullptr;
static PFN_D3DPERF_SetOptions pfnD3DPERF_SetOptions = nullptr;
static PFN_D3DPERF_SetRegion pfnD3DPERF_SetRegion = nullptr;
static PFN_DebugSetLevel pfnDebugSetLevel = nullptr;
static PFN_DebugSetMute pfnDebugSetMute = nullptr;

static HMODULE TryLoadChainProxy() {
    if (!g_selfModule) return nullptr;

    char modDir[MAX_PATH] = {};
    DWORD dirLen = GetModuleFileNameA(g_selfModule, modDir, MAX_PATH);
    if (dirLen == 0 || dirLen >= MAX_PATH) return nullptr;

    char* slash = std::strrchr(modDir, '\\');
    char* fslash = std::strrchr(modDir, '/');
    char* sep = (slash && fslash) ? (slash > fslash ? slash : fslash) : (slash ? slash : fslash);
    if (!sep) return nullptr;
    *(sep + 1) = '\0';

    char iniPath[MAX_PATH] = {};
    _snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%senb_amd_fix.ini", modDir);
    if (GetFileAttributesA(iniPath) == INVALID_FILE_ATTRIBUTES) return nullptr;

    char rawVal[MAX_PATH] = {};
    GetPrivateProfileStringA("Proxy", "NextProxy", "", rawVal, MAX_PATH, iniPath);

    // Trim whitespace and optional surrounding quotes.
    char* p = rawVal;
    while (*p == ' ' || *p == '\t' || *p == '"') ++p;
    size_t len = std::strlen(p);
    while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' || p[len - 1] == '"')) {
        p[--len] = '\0';
    }
    if (len == 0) return nullptr;

    char targetPath[MAX_PATH] = {};
    bool isAbsolute = (len >= 2 && p[1] == ':') || p[0] == '\\' || p[0] == '/';
    if (isAbsolute) {
        _snprintf_s(targetPath, sizeof(targetPath), _TRUNCATE, "%s", p);
    } else {
        _snprintf_s(targetPath, sizeof(targetPath), _TRUNCATE, "%s%s", modDir, p);
    }

    HMODULE loaded = LoadLibraryA(targetPath);
    if (!loaded) return nullptr;

    // Prevent self-recursion if NextProxy points back to enb_amd_fix.dll.
    if (loaded == g_selfModule || !GetProcAddress(loaded, "Direct3DCreate9")) {
        FreeLibrary(loaded);
        return nullptr;
    }
    return loaded;
}

static BOOL CALLBACK InitRealD3D9Once(PINIT_ONCE, PVOID, PVOID*) {
    g_realD3D9 = TryLoadChainProxy();
    if (!g_realD3D9) {
        char sysDir[MAX_PATH] = {};
        UINT len = GetSystemDirectoryA(sysDir, MAX_PATH);
        if (len == 0 || len >= MAX_PATH - 16) return FALSE;

        char path[MAX_PATH] = {};
        _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\d3d9.dll", sysDir);
        g_realD3D9 = LoadLibraryA(path);
    }
    if (!g_realD3D9) return FALSE;

    pfnDirect3DCreate9 = reinterpret_cast<PFN_Direct3DCreate9>(GetProcAddress(g_realD3D9, "Direct3DCreate9"));
    pfnDirect3DCreate9Ex = reinterpret_cast<PFN_Direct3DCreate9Ex>(GetProcAddress(g_realD3D9, "Direct3DCreate9Ex"));
    pfnD3DPERF_BeginEvent = reinterpret_cast<PFN_D3DPERF_BeginEvent>(GetProcAddress(g_realD3D9, "D3DPERF_BeginEvent"));
    pfnD3DPERF_EndEvent = reinterpret_cast<PFN_D3DPERF_EndEvent>(GetProcAddress(g_realD3D9, "D3DPERF_EndEvent"));
    pfnD3DPERF_GetStatus = reinterpret_cast<PFN_D3DPERF_GetStatus>(GetProcAddress(g_realD3D9, "D3DPERF_GetStatus"));
    pfnD3DPERF_QueryRepeatFrame = reinterpret_cast<PFN_D3DPERF_QueryRepeatFrame>(GetProcAddress(g_realD3D9, "D3DPERF_QueryRepeatFrame"));
    pfnD3DPERF_SetMarker = reinterpret_cast<PFN_D3DPERF_SetMarker>(GetProcAddress(g_realD3D9, "D3DPERF_SetMarker"));
    pfnD3DPERF_SetOptions = reinterpret_cast<PFN_D3DPERF_SetOptions>(GetProcAddress(g_realD3D9, "D3DPERF_SetOptions"));
    pfnD3DPERF_SetRegion = reinterpret_cast<PFN_D3DPERF_SetRegion>(GetProcAddress(g_realD3D9, "D3DPERF_SetRegion"));
    pfnDebugSetLevel = reinterpret_cast<PFN_DebugSetLevel>(GetProcAddress(g_realD3D9, "DebugSetLevel"));
    pfnDebugSetMute = reinterpret_cast<PFN_DebugSetMute>(GetProcAddress(g_realD3D9, "DebugSetMute"));
    return TRUE;
}

static bool EnsureRealD3D9Loaded() {
    InitOnceExecuteOnce(&g_d3d9InitOnce, InitRealD3D9Once, nullptr, nullptr);
    return g_realD3D9 != nullptr;
}

// AMD's DXNAVI D3D9 UMD (AMDXN32.DLL) indexes internal lookup tables directly
// with fixed-enum render state values without bounds checking (notably
// D3DRS_CULLMODE, D3DRS_FILLMODE, D3DRS_ALPHAFUNC). ENB v0476 passes an
// out-of-range DWORD to D3DRS_CULLMODE during startup, causing an access
// violation in AMDXN32.DLL. Drop out-of-range enum values cleanly.
static __forceinline bool IsOutOfRangeEnumRenderState(D3DRENDERSTATETYPE state, DWORD value) {
    switch (state) {
        case D3DRS_FILLMODE:
        case D3DRS_SHADEMODE:
        case D3DRS_CULLMODE:
            return value < 1 || value > 3;
        case D3DRS_ZFUNC:
        case D3DRS_ALPHAFUNC:
        case D3DRS_STENCILFAIL:
        case D3DRS_STENCILZFAIL:
        case D3DRS_STENCILPASS:
        case D3DRS_STENCILFUNC:
        case D3DRS_CCW_STENCILFAIL:
        case D3DRS_CCW_STENCILZFAIL:
        case D3DRS_CCW_STENCILPASS:
        case D3DRS_CCW_STENCILFUNC:
            return value < 1 || value > 8;
        case D3DRS_SRCBLEND:
        case D3DRS_DESTBLEND:
        case D3DRS_SRCBLENDALPHA:
        case D3DRS_DESTBLENDALPHA:
            return value < 1 || value > 17;
        case D3DRS_BLENDOP:
        case D3DRS_BLENDOPALPHA:
            return value < 1 || value > 5;
        default:
            return false;
    }
}

class FixD3D9;

class FixDevice9 final : public IDirect3DDevice9Ex {
public:
    FixDevice9(IDirect3DDevice9* real, FixD3D9* parent, bool isEx);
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
        if (IsOutOfRangeEnumRenderState(State, Value)) return D3D_OK;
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
};

class FixD3D9 final : public IDirect3D9Ex {
public:
    FixD3D9(IDirect3D9* real, bool isEx) : m_real(real) {
        if (isEx) {
            m_real->QueryInterface(IID_IDirect3D9Ex, reinterpret_cast<void**>(&m_realEx));
        }
    }
    ~FixD3D9() {
        if (m_realEx) { m_realEx->Release(); m_realEx = nullptr; }
        if (m_real) { m_real->Release(); m_real = nullptr; }
    }

    STDMETHOD(QueryInterface)(REFIID riid, void** ppvObj) override {
        if (!ppvObj) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3D9) {
            *ppvObj = static_cast<IDirect3D9*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IDirect3D9Ex) {
            if (!m_realEx) {
                IDirect3D9Ex* ex = nullptr;
                HRESULT hr = m_real->QueryInterface(IID_IDirect3D9Ex, reinterpret_cast<void**>(&ex));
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
            *ppReturnedDeviceInterface = new FixDevice9(realDev, this, false);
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
            *ppReturnedDeviceInterface = new FixDevice9(realDevEx, this, true);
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
};

FixDevice9::FixDevice9(IDirect3DDevice9* real, FixD3D9* parent, bool isEx)
    : m_real(real), m_parent(parent) {
    if (m_parent) m_parent->AddRef();
    if (isEx) {
        m_real->QueryInterface(IID_IDirect3DDevice9Ex, reinterpret_cast<void**>(&m_realEx));
    }
}

FixDevice9::~FixDevice9() {
    if (m_realEx) { m_realEx->Release(); m_realEx = nullptr; }
    if (m_real) { m_real->Release(); m_real = nullptr; }
    if (m_parent) { m_parent->Release(); m_parent = nullptr; }
}

STDMETHODIMP FixDevice9::QueryInterface(REFIID riid, void** ppvObj) {
    if (!ppvObj) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) {
        *ppvObj = static_cast<IDirect3DDevice9*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IDirect3DDevice9Ex) {
        if (!m_realEx) {
            HRESULT hr = m_real->QueryInterface(IID_IDirect3DDevice9Ex, reinterpret_cast<void**>(&m_realEx));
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

IDirect3D9* WINAPI Direct3DCreate9(UINT SDKVersion) {
    if (!EnsureRealD3D9Loaded() || !pfnDirect3DCreate9) return nullptr;
    IDirect3D9* real = pfnDirect3DCreate9(SDKVersion);
    return real ? new FixD3D9(real, false) : nullptr;
}

HRESULT WINAPI Direct3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** ppD3D) {
    if (!EnsureRealD3D9Loaded() || !pfnDirect3DCreate9Ex) return E_NOTIMPL;
    IDirect3D9Ex* realEx = nullptr;
    HRESULT hr = pfnDirect3DCreate9Ex(SDKVersion, &realEx);
    if (SUCCEEDED(hr) && realEx && ppD3D) {
        *ppD3D = new FixD3D9(realEx, true);
    } else if (ppD3D) {
        *ppD3D = realEx;
    }
    return hr;
}

int WINAPI D3DPERF_BeginEvent(D3DCOLOR col, LPCWSTR wszName) {
    return (EnsureRealD3D9Loaded() && pfnD3DPERF_BeginEvent) ? pfnD3DPERF_BeginEvent(col, wszName) : 0;
}

int WINAPI D3DPERF_EndEvent(void) {
    return (EnsureRealD3D9Loaded() && pfnD3DPERF_EndEvent) ? pfnD3DPERF_EndEvent() : 0;
}

DWORD WINAPI D3DPERF_GetStatus(void) {
    return (EnsureRealD3D9Loaded() && pfnD3DPERF_GetStatus) ? pfnD3DPERF_GetStatus() : 0;
}

BOOL WINAPI D3DPERF_QueryRepeatFrame(void) {
    return (EnsureRealD3D9Loaded() && pfnD3DPERF_QueryRepeatFrame) ? pfnD3DPERF_QueryRepeatFrame() : FALSE;
}

void WINAPI D3DPERF_SetMarker(D3DCOLOR col, LPCWSTR wszName) {
    if (EnsureRealD3D9Loaded() && pfnD3DPERF_SetMarker) pfnD3DPERF_SetMarker(col, wszName);
}

void WINAPI D3DPERF_SetOptions(DWORD dwOptions) {
    if (EnsureRealD3D9Loaded() && pfnD3DPERF_SetOptions) pfnD3DPERF_SetOptions(dwOptions);
}

void WINAPI D3DPERF_SetRegion(D3DCOLOR col, LPCWSTR wszName) {
    if (EnsureRealD3D9Loaded() && pfnD3DPERF_SetRegion) pfnD3DPERF_SetRegion(col, wszName);
}

void WINAPI DebugSetLevel(void) {
    if (EnsureRealD3D9Loaded() && pfnDebugSetLevel) pfnDebugSetLevel();
}

void WINAPI DebugSetMute(void) {
    if (EnsureRealD3D9Loaded() && pfnDebugSetMute) pfnDebugSetMute();
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        DisableThreadLibraryCalls(hModule);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH && !lpReserved) {
        if (g_realD3D9) {
            FreeLibrary(g_realD3D9);
            g_realD3D9 = nullptr;
        }
    }
    return TRUE;
}
