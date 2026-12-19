#include "window/window_mode.h"
#include "bridge/logger.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <vector>

#ifndef QDC_VIRTUAL_REFRESH_RATE_AWARE
#define QDC_VIRTUAL_REFRESH_RATE_AWARE 0x00000040u
#endif

namespace bridge {

bool ApplyBorderlessFullscreen(HWND hwnd, UINT& outWidth, UINT& outHeight, SavedWindowState* savedState) {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }

    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        Logger::Error("GetMonitorInfoW failed (err=%lu)", static_cast<unsigned long>(GetLastError()));
        return false;
    }

    const LONG left = mi.rcMonitor.left;
    const LONG top = mi.rcMonitor.top;
    const LONG width = mi.rcMonitor.right - mi.rcMonitor.left;
    const LONG height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    if (width <= 0 || height <= 0) {
        return false;
    }

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (savedState && (!savedState->valid || savedState->hwnd != hwnd)) {
        savedState->hwnd = hwnd;
        savedState->style = style;
        savedState->exStyle = exStyle;
        if (!GetWindowRect(hwnd, &savedState->rect)) {
            savedState->rect = { left, top, left + width, top + height };
        }
        savedState->valid = true;
    }

    style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_BORDER);
    style |= (WS_POPUP | WS_VISIBLE);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);

    exStyle &= ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle);

    SetWindowPos(
        hwnd,
        HWND_TOP,
        left,
        top,
        width,
        height,
        SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);

    outWidth = static_cast<UINT>(width);
    outHeight = static_cast<UINT>(height);

    Logger::Info("Applied borderless fullscreen on HWND=0x%p (%ux%u at %ld,%ld)",
                 static_cast<void*>(hwnd), outWidth, outHeight, left, top);
    return true;
}

bool RestoreWindowedStyle(HWND hwnd, SavedWindowState& savedState, UINT clientW, UINT clientH) {
    if (!hwnd || !IsWindow(hwnd) || !savedState.valid || savedState.hwnd != hwnd) {
        savedState.valid = false;
        return false;
    }

    SetWindowLongPtrW(hwnd, GWL_STYLE, savedState.style);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, savedState.exStyle);

    LONG winX = savedState.rect.left;
    LONG winY = savedState.rect.top;
    LONG winW = savedState.rect.right - savedState.rect.left;
    LONG winH = savedState.rect.bottom - savedState.rect.top;

    if (clientW > 0 && clientH > 0) {
        RECT adj{ 0, 0, static_cast<LONG>(clientW), static_cast<LONG>(clientH) };
        const BOOL hasMenu = (GetMenu(hwnd) != nullptr) ? TRUE : FALSE;
        if (AdjustWindowRectEx(&adj, static_cast<DWORD>(savedState.style), hasMenu, static_cast<DWORD>(savedState.exStyle))) {
            winW = adj.right - adj.left;
            winH = adj.bottom - adj.top;
        } else {
            winW = static_cast<LONG>(clientW);
            winH = static_cast<LONG>(clientH);
        }
    }

    SetWindowPos(
        hwnd,
        HWND_NOTOPMOST,
        winX,
        winY,
        winW,
        winH,
        SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);

    Logger::Info("Restored windowed style on HWND=0x%p (client=%ux%u, win=%ldx%ld)",
                 static_cast<void*>(hwnd), clientW, clientH, winW, winH);
    savedState.valid = false;
    return true;
}

void QueryClientSize(HWND hwnd, UINT fallbackWidth, UINT fallbackHeight, UINT& outWidth, UINT& outHeight) {
    RECT rc{};
    if (hwnd && IsWindow(hwnd) && GetClientRect(hwnd, &rc)) {
        const LONG w = rc.right - rc.left;
        const LONG h = rc.bottom - rc.top;
        if (w > 0 && h > 0) {
            outWidth = static_cast<UINT>(w);
            outHeight = static_cast<UINT>(h);
            return;
        }
    }
    outWidth = fallbackWidth;
    outHeight = fallbackHeight;
}

double QueryMonitorRefreshHz(HWND hwnd) noexcept {
    HMONITOR monitor = (hwnd && IsWindow(hwnd))
                           ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
                           : MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (!monitor) {
        return 0.0;
    }
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        return 0.0;
    }

    double bestHz = 0.0;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0) &&
        dm.dmDisplayFrequency >= 30u && dm.dmDisplayFrequency <= 1000u) {
        bestHz = static_cast<double>(dm.dmDisplayFrequency);
    }

    const UINT32 flagCandidates[] = {
        QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_REFRESH_RATE_AWARE,
        QDC_ONLY_ACTIVE_PATHS,
    };
    for (UINT32 flags : flagCandidates) {
        bool queried = false;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths;
        std::vector<DISPLAYCONFIG_MODE_INFO> modes;

        for (int attempt = 0; attempt < 3; ++attempt) {
            UINT32 numPaths = 0;
            UINT32 numModes = 0;
            if (GetDisplayConfigBufferSizes(flags, &numPaths, &numModes) != ERROR_SUCCESS || numPaths == 0) {
                break;
            }
            paths.resize(numPaths);
            modes.resize(numModes);
            const LONG qrc = QueryDisplayConfig(flags, &numPaths, paths.data(), &numModes, modes.data(), nullptr);
            if (qrc == ERROR_SUCCESS) {
                paths.resize(numPaths);
                modes.resize(numModes);
                queried = true;
                break;
            }
            if (qrc != ERROR_INSUFFICIENT_BUFFER) {
                break;
            }
        }

        if (!queried) {
            continue;
        }

        bool matchedPath = false;
        for (const auto& path : paths) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
            srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            srcName.header.size = sizeof(srcName);
            srcName.header.adapterId = path.sourceInfo.adapterId;
            srcName.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS) {
                continue;
            }
            if (_wcsicmp(srcName.viewGdiDeviceName, mi.szDevice) != 0) {
                continue;
            }
            matchedPath = true;

            if (path.targetInfo.refreshRate.Denominator > 0) {
                const double pathHz = static_cast<double>(path.targetInfo.refreshRate.Numerator) /
                                      static_cast<double>(path.targetInfo.refreshRate.Denominator);
                if (pathHz >= 30.0 && pathHz <= 1000.0 && pathHz > bestHz) {
                    bestHz = pathHz;
                }
            }

            const UINT32 modeIdx = path.targetInfo.modeInfoIdx;
            if (modeIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
                modeIdx < modes.size() &&
                modes[modeIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
                const auto& vSync = modes[modeIdx].targetMode.targetVideoSignalInfo.vSyncFreq;
                if (vSync.Denominator > 0) {
                    const double physHz = static_cast<double>(vSync.Numerator) /
                                          static_cast<double>(vSync.Denominator);
                    if (physHz >= 30.0 && physHz <= 1000.0 && physHz > bestHz) {
                        bestHz = physHz;
                    }
                }
            }
        }
        if (matchedPath) {
            break;
        }
    }

    return bestHz;
}

double ComputeAutoVrrTargetFps(double monitorHz) noexcept {
    if (monitorHz < 100.0) {
        return 0.0;
    }
    const double margin = (std::max)(4.0, monitorHz * 0.05);
    return std::floor((monitorHz - margin) * 0.5);
}

} // namespace bridge
