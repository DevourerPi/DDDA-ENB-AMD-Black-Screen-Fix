#pragma once

#include <windows.h>

namespace bridge {

class DummyWindow {
public:
    DummyWindow() = default;
    ~DummyWindow();

    DummyWindow(const DummyWindow&) = delete;
    DummyWindow& operator=(const DummyWindow&) = delete;

    bool Create();
    void Destroy() noexcept;

    HWND Hwnd() const noexcept { return hwnd_; }

private:
    HWND hwnd_ = nullptr;
};

} // namespace bridge
