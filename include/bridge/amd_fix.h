#pragma once

#include <d3d9.h>

namespace bridge {

// AMD's DXNAVI D3D9 UMD (AMDXN32.DLL) indexes internal lookup tables directly
// with fixed-enum render state values without bounds checking (notably
// D3DRS_CULLMODE, D3DRS_FILLMODE, D3DRS_ALPHAFUNC). ENB v0476 passes an
// out-of-range DWORD to D3DRS_CULLMODE during startup, causing an access
// violation in AMDXN32.DLL. Drop out-of-range enum values cleanly.
static __forceinline bool IsOutOfRangeEnumRenderState(D3DRENDERSTATETYPE state, DWORD value) noexcept {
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

} // namespace bridge
