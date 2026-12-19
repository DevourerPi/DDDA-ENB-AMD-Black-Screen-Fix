#include "bridge/common.h"
#include "bridge/config.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace bridge {

namespace {

std::atomic<HMODULE> g_proxyModule{nullptr};

std::string Trim(std::string s) {
    auto isSpace = [](unsigned char ch) { return std::isspace(ch) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), isSpace));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), isSpace).base(), s.end());
    return s;
}

std::string StripSurroundingQuotes(std::string s) {
    s = Trim(std::move(s));
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = Trim(s.substr(1, s.size() - 2));
    } else {
        while (!s.empty() && s.front() == '"') {
            s.erase(s.begin());
        }
        while (!s.empty() && s.back() == '"') {
            s.pop_back();
        }
        s = Trim(std::move(s));
    }
    return s;
}

std::wstring MultiByteToWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (len <= 0) {
        cp = CP_ACP;
        flags = 0;
        len = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (len <= 0) {
            return {};
        }
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return s;
}

std::string StripComment(const std::string& line) {
    const size_t semi = line.find(';');
    const size_t hash = line.find('#');
    size_t pos = std::string::npos;
    if (semi != std::string::npos && hash != std::string::npos) {
        pos = (semi < hash) ? semi : hash;
    } else if (semi != std::string::npos) {
        pos = semi;
    } else {
        pos = hash;
    }
    return (pos == std::string::npos) ? line : line.substr(0, pos);
}

bool ParseBool(const std::string& val, bool fallback) {
    const std::string lower = ToLower(Trim(val));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
        return false;
    }
    return fallback;
}

uint32_t ParseUInt(const std::string& val, uint32_t fallback) {
    const std::string trimmed = Trim(val);
    if (trimmed.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(trimmed.c_str(), &end, 10);
    if (end == trimmed.c_str() || *end != '\0') {
        return fallback;
    }
    return static_cast<uint32_t>(parsed);
}

int ParseInt(const std::string& val, int fallback) {
    const std::string trimmed = Trim(val);
    if (trimmed.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long parsed = std::strtol(trimmed.c_str(), &end, 10);
    if (end == trimmed.c_str() || *end != '\0') {
        return fallback;
    }
    return static_cast<int>(parsed);
}

double ParseDouble(const std::string& val, double fallback) {
    const std::string trimmed = Trim(val);
    if (trimmed.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const double parsed = std::strtod(trimmed.c_str(), &end);
    if (end == trimmed.c_str() || *end != '\0') {
        return fallback;
    }
    return parsed;
}

void ApplySetting(BridgeConfig& cfg, const std::string& section, const std::string& key, const std::string& val) {
    const std::string sec = ToLower(section);
    const std::string k = ToLower(key);

    if (sec == "proxy") {
        if (k == "nextproxy") {
            cfg.NextProxy = MultiByteToWide(StripSurroundingQuotes(val));
        }
    } else if (sec == "general") {
        if (k == "enablebridge") {
            cfg.EnableBridge = ParseBool(val, cfg.EnableBridge);
        } else if (k == "loglevel") {
            const int lvl = ParseInt(val, cfg.LogLevel);
            cfg.LogLevel = std::clamp(lvl, 0, 3);
        } else if (k == "forceborderlessfullscreen") {
            cfg.ForceBorderlessFullscreen = ParseBool(val, cfg.ForceBorderlessFullscreen);
        } else if (k == "minbridgewidth") {
            cfg.MinBridgeWidth = ParseUInt(val, cfg.MinBridgeWidth);
        } else if (k == "minbridgeheight") {
            cfg.MinBridgeHeight = ParseUInt(val, cfg.MinBridgeHeight);
        }
    } else if (sec == "sync") {
        if (k == "syncmode") {
            const std::string lower = ToLower(Trim(val));
            if (lower == "pipelined") {
                cfg.Sync = SyncMode::Pipelined;
            } else if (lower == "flushonly") {
                cfg.Sync = SyncMode::FlushOnly;
            } else if (lower == "eventwait") {
                cfg.Sync = SyncMode::EventWait;
            }
        } else if (k == "maxwaitmicroseconds") {
            cfg.MaxWaitMicroseconds = ParseUInt(val, cfg.MaxWaitMicroseconds);
        } else if (k == "lowlatencypacing") {
            cfg.LowLatencyPacing = ParseBool(val, cfg.LowLatencyPacing);
        } else if (k == "targetfps") {
            const std::string lower = ToLower(Trim(val));
            if (lower == "auto") {
                cfg.TargetFpsAuto = true;
                cfg.TargetFps = 0.0;
            } else {
                cfg.TargetFpsAuto = false;
                const double parsed = ParseDouble(val, cfg.TargetFps);
                cfg.TargetFps = (parsed <= 0.0) ? 0.0 : std::clamp(parsed, 10.0, 1000.0);
            }
        }
    } else if (sec == "dx11") {
        if (k == "buffercount") {
            cfg.BufferCount = std::clamp(ParseUInt(val, cfg.BufferCount), 2u, 8u);
        } else if (k == "maxframelatency") {
            cfg.MaxFrameLatency = std::clamp(ParseUInt(val, cfg.MaxFrameLatency), 1u, 3u);
        } else if (k == "allowtearing") {
            cfg.AllowTearing = ParseBool(val, cfg.AllowTearing);
        } else if (k == "forcevsyncoff") {
            cfg.ForceVsyncOff = ParseBool(val, cfg.ForceVsyncOff);
        } else if (k == "presentpath") {
            const std::string lower = ToLower(Trim(val));
            if (lower == "shader") {
                cfg.PresentPath = PresentPathMode::Shader;
            } else if (lower == "auto") {
                cfg.PresentPath = PresentPathMode::Auto;
            }
        }
    } else if (sec == "compatibility") {
        if (k == "filterinvalidrenderstates") {
            cfg.FilterInvalidRenderStates = ParseBool(val, cfg.FilterInvalidRenderStates);
        } else if (k == "emulatemanagedpool") {
            cfg.EmulateManagedPool = ParseBool(val, cfg.EmulateManagedPool);
        } else if (k == "exposed3d9extogame") {
            cfg.ExposeD3D9ExToGame = ParseBool(val, cfg.ExposeD3D9ExToGame);
        } else if (k == "upgradex8r8g8b8toa8r8g8b8") {
            cfg.UpgradeX8R8G8B8ToA8R8G8B8 = ParseBool(val, cfg.UpgradeX8R8G8B8ToA8R8G8B8);
        } else if (k == "forcemultithreadeddevice") {
            cfg.ForceMultithreadedDevice = ParseBool(val, cfg.ForceMultithreadedDevice);
        }
    }
}

void LoadConfigFile(BridgeConfig& cfg) {
    const std::wstring dir = GetProxyDirectory();
    if (dir.empty()) {
        return;
    }

    const wchar_t* const kCandidateNames[] = {
        L"enb_amd_fix.ini",
        L"dx9_afmf_bridge.ini",
    };

    std::ifstream file;
    for (const wchar_t* name : kCandidateNames) {
        const std::wstring iniPath = dir + L"\\" + name;
        file.open(iniPath, std::ios::in);
        if (file.is_open()) {
            cfg.LoadedFromFile = true;
            cfg.LoadedConfigName = name;
            break;
        }
    }
    if (!file.is_open()) {
        return;
    }
    std::string currentSection;
    std::string rawLine;
    while (std::getline(file, rawLine)) {
        std::string line = Trim(StripComment(rawLine));
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            currentSection = Trim(line.substr(1, line.size() - 2));
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = Trim(line.substr(0, eq));
        const std::string val = Trim(line.substr(eq + 1));
        ApplySetting(cfg, currentSection, key, val);
    }
}

} // namespace

void SetProxyModule(HMODULE hModule) noexcept {
    g_proxyModule.store(hModule, std::memory_order_release);
}

HMODULE GetProxyModule() noexcept {
    return g_proxyModule.load(std::memory_order_acquire);
}

std::wstring GetProxyDirectory() {
    HMODULE mod = GetProxyModule();
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&GetProxyDirectory),
            &mod);
    }

    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        const DWORD len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return L".";
        }
        if (len < buf.size() - 1) {
            std::wstring full(buf.data(), len);
            const size_t slash = full.find_last_of(L"\\/");
            if (slash == std::wstring::npos) {
                return L".";
            }
            return full.substr(0, slash);
        }
        buf.resize(buf.size() * 2);
    }
}

const BridgeConfig& GetConfig() noexcept {
    static BridgeConfig config;
    static std::once_flag once;
    std::call_once(once, []() {
        LoadConfigFile(config);
    });
    return config;
}

} // namespace bridge
