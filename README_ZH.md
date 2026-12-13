# 《龙之信条：黑暗觉者》ENB AMD 显卡黑屏修复补丁 (`enb_amd_fix.dll`)

[English README](README.md)

彻底解决 **AMD Radeon 显卡**（RX 6000 / 7000 / 9000 等 RDNA 架构及新版 Adrenalin DXNAVI 驱动）在《龙之信条：黑暗觉者》（*Dragon's Dogma: Dark Arisen*）中安装 **ENBSeries** 后**启动即永久黑屏**的问题。

**无需配置 DXVK 转译**，走原生 DX9 路径即可正常进入游戏并启用 ENB**。

---

## 前置要求

- 《龙之信条：黑暗觉者》（Steam 版，32 位 DX9）
- 已从 [enbdev.com](http://enbdev.com/) 下载并安装对应游戏的 **ENBSeries（WrapperVersion）**

> **注意：** 本项目**不包含**任何 ENB 本体文件，请自行前往 ENB 官网下载。

---

## 安装方法（仅需 3 步）

1. 按常规方式将 ENB（WrapperVersion 中的 `d3d9.dll`、`enbhost.exe`、`enblocal.ini` 等）放入游戏根目录（`DDDA.exe` 所在目录）。
2. 从 Release 下载 `enb_amd_fix.dll`，放入**游戏根目录**（与 `DDDA.exe`、`d3d9.dll` 同级）。
3. 用记事本打开游戏目录下的 `enblocal.ini`，将 `[PROXY]` 段落修改为：
   ```ini
   [PROXY]
   EnableProxyLibrary=true
   InitProxyFunctions=true
   ProxyLibrary=enb_amd_fix.dll
   ```
4. 正常启动游戏即可。

---

## 卸载方法

1. 打开 `enblocal.ini`，将 `[PROXY]` 改回：
   ```ini
   [PROXY]
   EnableProxyLibrary=false
   InitProxyFunctions=true
   ProxyLibrary=
   ```
2. 删除游戏目录下的 `enb_amd_fix.dll`（如有创建 `enb_amd_fix.ini` 一并删除）。

---

## 可选：串联其他 D3D9 代理（例如 ReShade）

如果你还需要同时叠加另一个 32 位 `d3d9.dll` 插件（例如 ReShade）：

1. 将另一个插件的 `d3d9.dll` 重命名（例如改为 `reshade_d3d9.dll`）放到游戏根目录。
2. 在 `enb_amd_fix.dll` 同目录新建文本文件 `enb_amd_fix.ini`，写入：
   ```ini
   [Proxy]
   NextProxy=reshade_d3d9.dll
   ```
如果不创建 `enb_amd_fix.ini`，补丁会直接加载 Windows 系统 `d3d9.dll`，没有任何额外开销。

---

## 黑屏原因与修复原理

- **黑屏根因：** 在游戏启动初始化的第 0~5 帧，ENB 会向 `IDirect3DDevice9::SetRenderState(D3DRS_CULLMODE, ...)` 传入一个越界/未初始化的数值（`0x1B31C459`，合法枚举仅为 `1`~`3`）。现代 AMD Adrenalin DXNAVI 驱动（`AMDXN32.DLL`）在处理该状态时直接以该值作为偏移查表，未做边界检查，导致驱动后台线程发生 `0xC0000005` 内存访问冲突，游戏随之卡死在黑屏状态。
- **为什么之前只有 DXVK 能进游戏：** DXVK 在翻译 DX9 状态时会自动忽略非法枚举值，从而绕过了驱动崩坏，但付出了整层 DX9→Vulkan 转译的性能与着色器编译开销。
- **本补丁的作用：** 利用 ENB 自带的 `[PROXY]` 机制挂载在 ENB 与系统 `d3d9.dll` 之间，仅拦截并过滤固定枚举渲染状态（`D3DRS_CULLMODE`、`D3DRS_FILLMODE`、`D3DRS_SHADEMODE`、`D3DRS_ALPHAFUNC`、`D3DRS_ZFUNC` 及混合/模板枚举）中的越界值（直接返回 `D3D_OK`），其余所有 D3D9 调用完全直通转发。

---

## 常见问题

- **会影响画面效果、ENB 预设或开额外性能开销吗？**
  不会。越界调用只发生在画面尚未绘制任何图元的启动帧，游戏正常渲染期间的所有合法调用均原样直通；本 DLL 无日志、无异常钩子、仅依赖 `KERNEL32.dll`，性能损耗几乎为零。
- **安全软件提示未知 DLL 怎么办？**
  未签名的轻量级 Mod DLL 偶尔会被启发式规则误报。本项目完全开源，你可以直接查看 [`src/enb_amd_fix.cpp`](src/enb_amd_fix.cpp) 并自行编译，或下载由 GitHub Actions 自动构建的 Release。

---

## 从源码编译

需要安装带有 **“使用 C++ 的桌面开发”**（x86 MSVC 工具链）的 Visual Studio（2019 / 2022 / 2026）：

```bat
build.bat
```

编译产物位于 `build\enb_amd_fix.dll`（采用 `/MT` 静态链接 CRT，无第三方运行库依赖）。

---

## 开源协议

基于 [MIT License](LICENSE) 开源。
