#include "window/dummy_window.h"
#include "bridge/common.h"
#include "bridge/logger.h"

#include <mutex>

namespace bridge {

namespace {

constexpr wchar_t kDummyClassName[] = L"D3D9PresentBridgeDummyWindowClass";
std::once_flag g_dummyClassOnce;
bool g_dummyClassRegistered = false;

LRESULT CALLBACK DummyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void EnsureDummyClassRegistered() {
    std::call_once(g_dummyClassOnce, []() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DummyWndProc;
        wc.hInstance = GetProxyModule();
        wc.lpszClassName = kDummyClassName;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_dummyClassRegistered = true;
        } else {
            Logger::Error("RegisterClassExW(DummyWindow) failed (err=%lu)",
                          static_cast<unsigned long>(GetLastError()));
        }
    });
}

} // namespace

DummyWindow::~DummyWindow() {
    Destroy();
}

bool DummyWindow::Create() {
    Destroy();
    EnsureDummyClassRegistered();
    if (!g_dummyClassRegistered) {
        return false;
    }

    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kDummyClassName,
        L"D3D9PresentBridgeDummy",
        WS_POPUP,
        0,
        0,
        1,
        1,
        nullptr,
        nullptr,
        GetProxyModule(),
        nullptr);

    if (!hwnd_) {
        Logger::Error("CreateWindowExW(DummyWindow) failed (err=%lu)",
                      static_cast<unsigned long>(GetLastError()));
        return false;
    }

    Logger::Debug("Created hidden 1x1 DummyWindow HWND=0x%p", static_cast<void*>(hwnd_));
    return true;
}

void DummyWindow::Destroy() noexcept {
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

} // namespace bridge
