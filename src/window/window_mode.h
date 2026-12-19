#pragma once

#include <windows.h>

namespace bridge {

struct SavedWindowState {
    HWND hwnd = nullptr;
    LONG_PTR style = 0;
    LONG_PTR exStyle = 0;
    RECT rect{};
    bool valid = false;
};

bool ApplyBorderlessFullscreen(HWND hwnd, UINT& outWidth, UINT& outHeight, SavedWindowState* savedState = nullptr);
bool RestoreWindowedStyle(HWND hwnd, SavedWindowState& savedState, UINT clientW, UINT clientH);
void QueryClientSize(HWND hwnd, UINT fallbackWidth, UINT fallbackHeight, UINT& outWidth, UINT& outHeight);
double QueryMonitorRefreshHz(HWND hwnd) noexcept;
double ComputeAutoVrrTargetFps(double monitorHz) noexcept;

} // namespace bridge
