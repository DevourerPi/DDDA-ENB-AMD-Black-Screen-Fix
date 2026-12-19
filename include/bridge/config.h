#pragma once

#include <cstdint>
#include <string>

namespace bridge {

enum class SyncMode {
    Pipelined,
    EventWait,
    FlushOnly
};

enum class PresentPathMode {
    Auto,
    Shader
};

struct BridgeConfig {
    // [Proxy]
    std::wstring NextProxy;

    // [General]
    bool EnableBridge = true;
    int LogLevel = 1; // 0=Off, 1=Error, 2=Info, 3=Debug
    bool ForceBorderlessFullscreen = true;
    uint32_t MinBridgeWidth = 320;
    uint32_t MinBridgeHeight = 240;

    // [Sync]
    SyncMode Sync = SyncMode::Pipelined;
    uint32_t MaxWaitMicroseconds = 250000;
    bool LowLatencyPacing = true;
    bool TargetFpsAuto = false;
    double TargetFps = 0.0;

    // [DX11]
    uint32_t BufferCount = 3;
    uint32_t MaxFrameLatency = 1;
    bool AllowTearing = true;
    bool ForceVsyncOff = true;
    PresentPathMode PresentPath = PresentPathMode::Auto;

    // [Compatibility]
    bool FilterInvalidRenderStates = true;
    bool EmulateManagedPool = true;
    bool ExposeD3D9ExToGame = false;
    bool UpgradeX8R8G8B8ToA8R8G8B8 = true;
    bool ForceMultithreadedDevice = false;

    // Diagnostic info
    bool LoadedFromFile = false;
    std::wstring LoadedConfigName;
};

const BridgeConfig& GetConfig() noexcept;

} // namespace bridge
