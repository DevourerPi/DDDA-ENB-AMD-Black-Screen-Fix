#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace bridge {

using Microsoft::WRL::ComPtr;

void SetProxyModule(HMODULE hModule) noexcept;
HMODULE GetProxyModule() noexcept;
std::wstring GetProxyDirectory();

} // namespace bridge
