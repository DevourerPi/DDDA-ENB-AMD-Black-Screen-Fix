# DDDA ENB AMD Black Screen Fix + D3D9PresentBridge (`enb_amd_fix.dll`)

[中文说明 (Chinese README)](README_ZH.md)

Fixes the permanent startup black screen in **Dragon's Dogma: Dark Arisen** when using **ENBSeries** on modern **AMD Radeon** graphics cards (RDNA2 / RDNA3 / RDNA4 with Adrenalin DXNAVI drivers) — **without needing DXVK** — and seamlessly integrates **D3D9PresentBridge** (zero-translation `D3D9Ex` → `DX11` Flip-Model presentation bridge):

- **Zero Rendering Translation:** All game and ENB shaders continue executing 100% natively on DirectX 9.
- **Out-of-the-Box AFMF 2.1 / Independent Flip / VRR:** Hands the final backbuffer at `Present()` via GPU-to-GPU shared surface zero-copy to a DX11 `DXGI_SWAP_EFFECT_FLIP_DISCARD` swap chain, unlocking **AMD Fluid Motion Frames 2.1 (AFMF 2.1)**, **Independent Flip**, **FreeSync / VRR**, and **AllowTearing**.
- **Single-DLL Integration:** Both the AMD `SetRenderState` fix and the DX11 Present Bridge live inside the same `WrappedDevice9` layer (zero double-wrapping overhead), and `EnableBridge = false` in `enb_amd_fix.ini` lets you revert to pure native DX9 fix-only mode at any time.

---

## Requirements

- **Dragon's Dogma: Dark Arisen** (Steam, 32-bit DX9)
- **ENBSeries for Dragon's Dogma** (`WrapperVersion` downloaded separately from [enbdev.com](http://enbdev.com/))

> **Note:** This project does **not** include any ENBSeries files. Please download ENBSeries directly from its official site.

---

## Installation (3 Steps)

1. Install your preferred **ENBSeries** (`WrapperVersion`, containing `d3d9.dll`, `enbhost.exe`, `enblocal.ini`, etc.) into your game root folder (where `DDDA.exe` is located).
2. Download `enb_amd_fix.dll` (and optionally `enb_amd_fix.ini`) from Releases and copy them into the **same game root folder** (next to `DDDA.exe`).
3. Open `enblocal.ini` in the game folder and edit the `[PROXY]` section as follows:
   ```ini
   [PROXY]
   EnableProxyLibrary=true
   InitProxyFunctions=true
   ProxyLibrary=enb_amd_fix.dll
   ```
4. Launch the game normally.

### Enabling AMD AFMF 2.1 (Optional)

> Even if AFMF 2.1 is enabled globally, **AMD Adrenalin only activates AFMF 2.1 for executables registered in its Games list**.

1. Open **AMD Software: Adrenalin Edition** -> **Gaming** -> **Games**.
2. If *Dragon's Dogma: Dark Arisen* is not listed, click **Add a Game...** and select `DDDA.exe`.
3. Enable **AMD Fluid Motion Frames 2.1** in the game's profile, and turn off in-game V-Sync.
4. Press `Alt+R` or `Ctrl+Shift+O` in-game to confirm AFMF 2.1 is active.

---

## Configuration (`enb_amd_fix.ini`, Optional)

If `enb_amd_fix.ini` (or fallback `dx9_afmf_bridge.ini`) is present next to `enb_amd_fix.dll`, settings are loaded from it; otherwise built-in defaults apply (both the DX11 bridge and the AMD black-screen fix enabled).

| Section | Key | Default | Description |
| :--- | :--- | :--- | :--- |
| `[Proxy]` | `NextProxy` | empty | Optional downstream 32-bit `d3d9.dll` wrapper (e.g., `reshade_d3d9.dll`). Automatically bypasses the built-in DX11 bridge so the downstream proxy can own `Present()`, while keeping the AMD `SetRenderState` fix active. |
| `[General]` | `EnableBridge` | `true` | Set to `false` to disable D3D9Ex/DX11 bridging and run pure native DX9 with the AMD fix only. |
| `[General]` | `LogLevel` | `1` | `0`=Off, `1`=Error (default, no log output when error-free), `2`=Info + 300-frame telemetry (`enb_amd_fix.log`), `3`=Debug. |
| `[General]` | `ForceBorderlessFullscreen` | `true` | Converts fullscreen requests to borderless fullscreen for reliable Independent Flip & AFMF 2.1. |
| `[General]` | `MinBridgeWidth` / `MinBridgeHeight` | `320` / `240` | Skips DX11 bridging for small helper/launcher windows below this size. |
| `[Sync]` | `SyncMode` | `Pipelined` | `Pipelined` (default, 2-slot ring), `EventWait`, or `FlushOnly`. |
| `[Sync]` | `MaxWaitMicroseconds` | `250000` | Cross-API sync wait timeout in microseconds (`250 ms` prevents false timeouts during loading hitches while avoiding deadlocks). |
| `[Sync]` | `LowLatencyPacing` | `true` | Anti-Lag-style pre-input pacing: shifts GPU backpressure wait to right before the next frame's input sampling to reduce input latency without losing GPU utilization. |
| `[Sync]` | `TargetFps` | `0` | Precision QPC frame-rate limiter (`0` = uncapped, `Auto` = automatic VRR + AFMF 2.1 sweet spot on `>= 100 Hz` displays, or `10`–`1000`). E.g. `Auto` picks `95` on `200 Hz`, `68` on `144 Hz`, `114` on `240 Hz` (disabled below `100 Hz`). |
| `[DX11]` | `BufferCount` | `3` | DX11 Flip-Model swap chain buffer count (`2`–`8`). |
| `[DX11]` | `MaxFrameLatency` | `1` | DXGI max frame latency (`1`–`3`). |
| `[DX11]` | `AllowTearing` | `true` | Enables tearing presentation when borderless and V-Sync is off. |
| `[DX11]` | `ForceVsyncOff` | `true` | Forces DX11 `Present` sync interval to `0`. |
| `[DX11]` | `PresentPath` | `Auto` | `Auto` (zero-shader `CopyResource` when sizes match) or `Shader`. |
| `[Compatibility]` | `FilterInvalidRenderStates` | `true` | Drops out-of-range fixed-enum `SetRenderState` values (AMD DXNAVI black screen fix). |
| `[Compatibility]` | `EmulateManagedPool` | `true` | Emulates `D3DPOOL_MANAGED` textures and vertex/index buffers on `D3D9Ex`. |
| `[Compatibility]` | `ExposeD3D9ExToGame` | `false` | Keeps standard `IDirect3D9` / `IDirect3DDevice9` identity when launched via `Direct3DCreate9`. |
| `[Compatibility]` | `UpgradeX8R8G8B8ToA8R8G8B8` | `true` | Upgrades `X8R8G8B8` backbuffers to `A8R8G8B8` for shared-surface compatibility. |
| `[Compatibility]` | `ForceMultithreadedDevice` | `false` | Forces `D3DCREATE_MULTITHREADED` on the underlying `D3D9Ex` device. |

---

## Uninstallation

1. Open `enblocal.ini` and restore:
   ```ini
   [PROXY]
   EnableProxyLibrary=false
   InitProxyFunctions=true
   ProxyLibrary=
   ```
2. Delete `enb_amd_fix.dll` (and `enb_amd_fix.ini` / `enb_amd_fix.log` if present).

---

## Optional: Chaining Another D3D9 Proxy (e.g., ReShade)

If you want to stack another 32-bit `d3d9.dll` wrapper (such as ReShade) behind `enb_amd_fix.dll`:

1. Rename the other wrapper's `d3d9.dll` (for example to `reshade_d3d9.dll`) and place it next to `DDDA.exe`.
2. Set `NextProxy` in `enb_amd_fix.ini`:
   ```ini
   [Proxy]
   NextProxy=reshade_d3d9.dll
   ```
When `NextProxy` is configured, the built-in DX11 bridge steps aside so the downstream proxy handles `Present()`, while the AMD `SetRenderState` fix remains active.

---

## Root Cause & How the Integrated Fix Works

- **Root Cause:** During the first few startup frames, ENBSeries passes an out-of-range/uninitialized value (`0x1B31C459`) to `IDirect3DDevice9::SetRenderState(D3DRS_CULLMODE, ...)`. In modern AMD Adrenalin DXNAVI drivers (`AMDXN32.DLL`), the `SetRenderState` handler uses fixed-enum render state values to index internal lookup tables without bounds checking, causing an immediate `0xC0000005` access violation on the driver thread and leaving the game frozen on a black screen.
- **AMD Fix:** `enb_amd_fix.dll` validates fixed-enum `SetRenderState` values (`D3DRS_CULLMODE`, `D3DRS_FILLMODE`, `D3DRS_SHADEMODE`, `D3DRS_ALPHAFUNC`, `D3DRS_ZFUNC`, blend/stencil enums) and safely drops out-of-range values by returning `D3D_OK`.
- **D3D9PresentBridge Integration:** Inside the same COM wrapper layer, `Direct3DCreate9` is transparently upgraded to `D3D9Ex` (with `D3DPOOL_MANAGED` emulation), all rendering stays on native DX9, and `Present()` copies the final frame via shared VRAM handles to a DX11 `DXGI_SWAP_EFFECT_FLIP_DISCARD` swap chain to enable AFMF 2.1 and Independent Flip.

---

## Building from Source

Requires Visual Studio (2019 / 2022 / 2026) with the **Desktop development with C++** (x86 MSVC C++20 tools and Windows 10/11 SDK) workload installed.

```bat
build.bat
```

The compiled 32-bit DLL and default INI will be output to `build\enb_amd_fix.dll` and `build\enb_amd_fix.ini` (linked with `/MT` static CRT; zero third-party dependencies).

---

## License

Released under the [MIT License](LICENSE).
