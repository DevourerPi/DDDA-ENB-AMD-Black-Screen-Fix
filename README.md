# DDDA ENB AMD Black Screen Fix (`enb_amd_fix.dll`)

[中文说明 (Chinese README)](README_ZH.md)

Fixes the permanent startup black screen in **Dragon's Dogma: Dark Arisen** when using **ENBSeries** on modern **AMD Radeon** graphics cards (RDNA2 / RDNA3 / RDNA4 with Adrenalin DXNAVI drivers) — **without needing DXVK**.

Running natively through DirectX 9 instead of DXVK also avoids Vulkan translation overhead.

---

## Requirements

- **Dragon's Dogma: Dark Arisen** (Steam, 32-bit DX9)
- **ENBSeries for Dragon's Dogma** (`WrapperVersion` downloaded separately from [enbdev.com](http://enbdev.com/))

> **Note:** This project does **not** include any ENBSeries files. Please download ENBSeries directly from its official site.

---

## Installation (3 Steps)

1. Install your preferred **ENBSeries** (`WrapperVersion`, containing `d3d9.dll`, `enbhost.exe`, `enblocal.ini`, etc.) into your game root folder (where `DDDA.exe` is located).
2. Download `enb_amd_fix.dll` from Releases and copy it into the **same game root folder** (next to `DDDA.exe`).
3. Open `enblocal.ini` in the game folder and edit the `[PROXY]` section as follows:
   ```ini
   [PROXY]
   EnableProxyLibrary=true
   InitProxyFunctions=true
   ProxyLibrary=enb_amd_fix.dll
   ```
4. Launch the game normally.

---

## Uninstallation

1. Open `enblocal.ini` and restore:
   ```ini
   [PROXY]
   EnableProxyLibrary=false
   InitProxyFunctions=true
   ProxyLibrary=
   ```
2. Delete `enb_amd_fix.dll` (and `enb_amd_fix.ini` if you created one).

---

## Optional: Chaining Another D3D9 Proxy (e.g., ReShade)

If you want to stack another 32-bit `d3d9.dll` wrapper (such as ReShade) behind `enb_amd_fix.dll`:

1. Rename the other wrapper's `d3d9.dll` (for example to `reshade_d3d9.dll`) and place it next to `DDDA.exe`.
2. Create a file named `enb_amd_fix.ini` next to `enb_amd_fix.dll` with:
   ```ini
   [Proxy]
   NextProxy=reshade_d3d9.dll
   ```
If `enb_amd_fix.ini` is absent, `enb_amd_fix.dll` forwards directly to Windows' system `d3d9.dll` with zero extra overhead.

---

## What Caused the Black Screen & How This Fix Works

- **Root Cause:** During the first few startup frames, ENBSeries passes an out-of-range/uninitialized value (`0x1B31C459`) to `IDirect3DDevice9::SetRenderState(D3DRS_CULLMODE, ...)`. In modern AMD Adrenalin DXNAVI drivers (`AMDXN32.DLL`), the `SetRenderState` handler uses fixed-enum render state values to index internal lookup tables without bounds checking, causing an immediate `0xC0000005` access violation on the driver thread and leaving the game frozen on a black screen.
- **Why DXVK Worked:** DXVK ignores invalid enum values instead of indexing raw memory with them, which masked ENB's bug at the cost of DX9-to-Vulkan translation overhead.
- **What `enb_amd_fix.dll` Does:** Loaded via ENB's official `[PROXY]` slot between ENB and `SysWOW64\d3d9.dll`, it validates fixed-enum `SetRenderState` values (`D3DRS_CULLMODE`, `D3DRS_FILLMODE`, `D3DRS_SHADEMODE`, `D3DRS_ALPHAFUNC`, `D3DRS_ZFUNC`, blend/stencil enums) and safely drops out-of-range values by returning `D3D_OK`. All other D3D9 calls pass straight through untouched.

---

## FAQ

- **Does this change any graphics, shaders, or ENB preset look?**
  No. The invalid `D3DRS_CULLMODE` call only happens during startup initialization before any scene geometry is drawn, and all normal rendering calls pass through unmodified.
- **Why does my antivirus flag an unsigned DLL?**
  Small unsigned `.dll` mods can occasionally trigger heuristic warnings. You can inspect the full source code in [`src/enb_amd_fix.cpp`](src/enb_amd_fix.cpp) and build it yourself or download builds generated directly by GitHub Actions.

---

## Building from Source

Requires Visual Studio (2019 / 2022 / 2026) with the **Desktop development with C++** (x86 MSVC tools) workload installed.

```bat
build.bat
```

The compiled 32-bit DLL will be output to `build\enb_amd_fix.dll` (linked with `/MT` static CRT; depends only on `KERNEL32.dll`).

---

## License

Released under the [MIT License](LICENSE).
