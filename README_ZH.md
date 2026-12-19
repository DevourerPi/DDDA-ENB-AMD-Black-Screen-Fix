# 《龙之信条：黑暗觉者》ENB AMD 显卡黑屏修复补丁 + D3D9PresentBridge (`enb_amd_fix.dll`)

[English README](README.md)

彻底解决 **AMD Radeon 显卡**（RX 6000 / 7000 / 9000 等 RDNA 架构及新版 Adrenalin DXNAVI 驱动）在《龙之信条：黑暗觉者》（*Dragon's Dogma: Dark Arisen*）中安装 **ENBSeries** 后**启动即永久黑屏**的问题，并已无缝内置 **[D3D9PresentBridge](https://github.com/DevourerPi/D3D9PresentBridge)**（零渲染转译 D3D9Ex → DX11 Flip-Model 呈现桥接）：

- **无需配置 DXVK 转译**：全部游戏与 ENB 着色器仍在原生 DX9 管线运行。
- **开箱即用支持 AFMF 2.1 / Independent Flip / VRR**：在 `Present()` 阶段通过显存共享表面零拷贝交接给 DX11 `DXGI_SWAP_EFFECT_FLIP_DISCARD` 交换链，可原生激活 **AMD Fluid Motion Frames 2.1 (AFMF 2.1)**、**独立翻转（Independent Flip）**、**FreeSync / VRR** 与 **AllowTearing**。
- **单 DLL 零双层包装开销**：修复与桥接合并在同一个 `WrappedDevice9` 内完成，`enb_amd_fix.ini` 也支持随时将 `EnableBridge` 设为 `false` 切回纯原生 DX9 修复模式。

---

## 前置要求

- 《龙之信条：黑暗觉者》（Steam 版，32 位 DX9）
- 已从 [enbdev.com](http://enbdev.com/) 下载并安装对应游戏的 **ENBSeries（WrapperVersion）**

> **注意：** 本项目**不包含**任何 ENB 本体文件，请自行前往 ENB 官网下载。

---

## 安装方法（仅需 3 步）

1. 按常规方式将 ENB（WrapperVersion 中的 `d3d9.dll`、`enbhost.exe`、`enblocal.ini` 等）放入游戏根目录（`DDDA.exe` 所在目录）。
2. 从 Release 下载 `enb_amd_fix.dll`（以及可选的 `enb_amd_fix.ini`），放入**游戏根目录**（与 `DDDA.exe`、`d3d9.dll` 同级）。
3. 用记事本打开游戏目录下的 `enblocal.ini`，将 `[PROXY]` 段落修改为：
   ```ini
   [PROXY]
   EnableProxyLibrary=true
   InitProxyFunctions=true
   ProxyLibrary=enb_amd_fix.dll
   ```
4. 正常启动游戏即可。

### 启用 AMD AFMF 2.1（可选）

> 即使在 AMD 驱动全局设置中开启了 AFMF 2.1，**AMD 驱动依然只对已加入游戏列表的 `.exe` 生效**。

1. 打开 **AMD Software: Adrenalin Edition** -> **游戏（Gaming）** -> **游戏（Games）**。
2. 若列表中没有《龙之信条：黑暗觉者》，点击 **添加游戏...** 手动选中游戏目录下的 `DDDA.exe`。
3. 在该游戏的独立配置中开启 **AMD Fluid Motion Frames 2.1**，并在游戏设置中关闭游戏自带垂直同步。
4. 进入游戏后按 `Alt+R` 或 `Ctrl+Shift+O` 查看 AMD 浮窗，确认 AFMF 2.1 已激活。

---

## 配置说明（`enb_amd_fix.ini`，可选）

若游戏目录中存在 `enb_amd_fix.ini`（也可兼容读取 `dx9_afmf_bridge.ini`），补丁会按配置运行；若不放配置文件，则全部使用内置默认值（默认开启 DX11 桥接与 AMD 黑屏修复）。

| 段落 | 配置项 | 默认值 | 说明 |
| :--- | :--- | :--- | :--- |
| `[Proxy]` | `NextProxy` | 空 | 可选：串联下游 32 位 `d3d9.dll` 代理（如 `reshade_d3d9.dll`）。设置后将自动旁路内置 DX11 桥接以把 `Present()` 交给下游代理，同时保留 AMD 黑屏修复。 |
| `[General]` | `EnableBridge` | `true` | 设为 `false` 可关闭 D3D9Ex/DX11 呈现桥接，切回纯原生 DX9 + AMD 黑屏修复模式。 |
| `[General]` | `LogLevel` | `1` | `0`=关闭，`1`=仅错误（默认，正常无日志输出），`2`=常规信息与 300 帧遥测（输出至 `enb_amd_fix.log`），`3`=调试日志。 |
| `[General]` | `ForceBorderlessFullscreen` | `true` | 将全屏请求转为无边框全屏，确保稳定激活 Independent Flip 与 AFMF 2.1。 |
| `[General]` | `MinBridgeWidth` / `MinBridgeHeight` | `320` / `240` | 低于此尺寸的小窗口/辅助设备不启用 DX11 桥接。 |
| `[Sync]` | `SyncMode` | `Pipelined` | `Pipelined`（默认，2 槽流水线）、`EventWait`、`FlushOnly`。 |
| `[Sync]` | `MaxWaitMicroseconds` | `250000` | 同步等待超时上限（微秒）。默认 `250 ms` 可避免加载卡顿误超时导致 AFMF 退出，同时防止极端挂起死锁。 |
| `[Sync]` | `LowLatencyPacing` | `true` | 类 Anti-Lag 前置延迟控帧：将 GPU 反压等待挪到下一帧采样输入之前，在不损失 GPU 占用率的前提下降低输入延迟。 |
| `[Sync]` | `TargetFps` | `0` | 高精度 QPC 帧率上限（`0` = 不限帧，`Auto` = 在 `>= 100 Hz` 显示器上自动匹配 VRR + AFMF 2.1 甜蜜区，低于 `100 Hz` 自动禁用；或手填 `10`–`1000`）。例如 `Auto` 在 `200 Hz` 自动设为 `95`，`144 Hz` 设为 `68`，`240 Hz` 设为 `114`。 |
| `[DX11]` | `BufferCount` | `3` | DX11 交换链缓冲数量（`2`–`8`）。 |
| `[DX11]` | `MaxFrameLatency` | `1` | DXGI 最大排队帧数（`1`–`3`）。 |
| `[DX11]` | `AllowTearing` | `true` | 无边框且关闭垂直同步时允许 Tearing 无阻呈现。 |
| `[DX11]` | `ForceVsyncOff` | `true` | 强制将 DX11 呈现同步间隔设为 `0`。 |
| `[DX11]` | `PresentPath` | `Auto` | `Auto`（尺寸匹配时使用零着色器 `CopyResource`）或 `Shader`。 |
| `[Compatibility]` | `FilterInvalidRenderStates` | `true` | 过滤越界固定枚举 `SetRenderState`（AMD DXNAVI 黑屏修复核心开关）。 |
| `[Compatibility]` | `EmulateManagedPool` | `true` | 为 D3D9Ex 模拟 `D3DPOOL_MANAGED` 纹理与缓冲。 |
| `[Compatibility]` | `ExposeD3D9ExToGame` | `false` | 向通过 `Direct3DCreate9` 启动的游戏维持普通 D3D9 接口身份。 |
| `[Compatibility]` | `UpgradeX8R8G8B8ToA8R8G8B8` | `true` | 自动将 `X8R8G8B8` 后缓冲升级为 `A8R8G8B8` 以兼容共享表面。 |
| `[Compatibility]` | `ForceMultithreadedDevice` | `false` | 是否强制附加 `D3DCREATE_MULTITHREADED` 标志。 |

---

## 卸载方法

1. 打开 `enblocal.ini`，将 `[PROXY]` 改回：
   ```ini
   [PROXY]
   EnableProxyLibrary=false
   InitProxyFunctions=true
   ProxyLibrary=
   ```
2. 删除游戏目录下的 `enb_amd_fix.dll`（以及如有使用的 `enb_amd_fix.ini`、`enb_amd_fix.log`）。

---

## 可选：串联其他 D3D9 代理（例如 ReShade）

如果你还需要同时叠加另一个 32 位 `d3d9.dll` 插件（例如 ReShade）：

1. 将另一个插件的 `d3d9.dll` 重命名（例如改为 `reshade_d3d9.dll`）放到游戏根目录。
2. 在 `enb_amd_fix.ini` 的 `[Proxy]` 段设置：
   ```ini
   [Proxy]
   NextProxy=reshade_d3d9.dll
   ```
当配置了 `NextProxy` 时，内置 DX11 桥接会自动让位给下游代理处理 `Present()`，而 `SetRenderState` 越界枚举过滤依然全程生效。

---

## 黑屏原因与整合原理

- **黑屏根因：** 在游戏启动初始化的第 0~5 帧，ENB 会向 `IDirect3DDevice9::SetRenderState(D3DRS_CULLMODE, ...)` 传入一个越界/未初始化的数值（`0x1B31C459`，合法枚举仅为 `1`~`3`）。现代 AMD Adrenalin DXNAVI 驱动（`AMDXN32.DLL`）在处理该状态时直接以该值作为偏移查表，未做边界检查，导致驱动后台线程发生 `0xC0000005` 内存访问冲突，游戏随之卡死在黑屏状态。
- **AMD 修复机制：** `enb_amd_fix.dll` 在 `SetRenderState` 中校验固定枚举状态（`D3DRS_CULLMODE`、`D3DRS_FILLMODE`、`D3DRS_SHADEMODE`、`D3DRS_ALPHAFUNC`、`D3DRS_ZFUNC` 及混合/模板枚举），越界值直接返回 `D3D_OK`，其余调用原样直通。
- **D3D9PresentBridge 桥接机制：** 在同一个 COM 包装层内将游戏 `Direct3DCreate9` 升级为 `D3D9Ex`（并完整模拟 `D3DPOOL_MANAGED` 资源），渲染仍在原生 DX9 执行，仅在 `Present()` 时通过 `StretchRect` -> 显存共享句柄 -> DX11 `CopyResource` 交接给 `DXGI_SWAP_EFFECT_FLIP_DISCARD` 交换链呈现，从而解锁 AFMF 2.1 与现代独立翻转管线。

---

## 从源码编译

需要安装带有 **“使用 C++ 的桌面开发”**（x86 MSVC C++20 工具链与 Windows 10/11 SDK）的 Visual Studio（2019 / 2022 / 2026）：

```bat
build.bat
```

编译产物位于 `build\enb_amd_fix.dll` 与 `build\enb_amd_fix.ini`（采用 `/MT` 静态链接 CRT，无第三方运行库依赖）。

---

## 开源协议

基于 [MIT License](LICENSE) 开源。
