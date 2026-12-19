#include "bridge/logger.h"
#include "bridge/common.h"
#include "bridge/config.h"

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace bridge {

namespace {

std::mutex g_logMutex;
FILE* g_logFile = nullptr;
bool g_logInitAttempted = false;
LARGE_INTEGER g_qpcFreq{};
LARGE_INTEGER g_qpcStart{};

void EnsureLogOpenedLocked() {
    if (g_logInitAttempted) {
        return;
    }
    g_logInitAttempted = true;
    QueryPerformanceFrequency(&g_qpcFreq);
    QueryPerformanceCounter(&g_qpcStart);

    const std::wstring dir = GetProxyDirectory();
    const std::wstring logPath = dir + L"\\enb_amd_fix.log";
    g_logFile = _wfsopen(logPath.c_str(), L"w", _SH_DENYWR);
}

const char* LevelTag(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Error: return "ERROR";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Debug: return "DEBUG";
        default:              return "NONE ";
    }
}

void WriteLogV(LogLevel level, const char* fmt, va_list args) {
    const int configuredLevel = GetConfig().LogLevel;
    if (configuredLevel <= 0 || static_cast<int>(level) > configuredLevel) {
        return;
    }

    char messageBuf[2048];
    const int written = std::vsnprintf(messageBuf, sizeof(messageBuf), fmt, args);
    if (written < 0) {
        return;
    }
    messageBuf[sizeof(messageBuf) - 1] = '\0';

    std::lock_guard<std::mutex> lock(g_logMutex);
    EnsureLogOpenedLocked();
    if (!g_logFile) {
        return;
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double elapsedMs = 0.0;
    if (g_qpcFreq.QuadPart > 0) {
        elapsedMs = static_cast<double>(now.QuadPart - g_qpcStart.QuadPart) * 1000.0 /
                    static_cast<double>(g_qpcFreq.QuadPart);
    }

    const DWORD tid = GetCurrentThreadId();
    std::fprintf(g_logFile, "[+%10.3f ms][TID %04lu][%s] %s\n",
                 elapsedMs, static_cast<unsigned long>(tid), LevelTag(level), messageBuf);

    if (level <= LogLevel::Info) {
        std::fflush(g_logFile);
    }
}

} // namespace

void Logger::Error(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLogV(LogLevel::Error, fmt, args);
    va_end(args);
}

void Logger::Info(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLogV(LogLevel::Info, fmt, args);
    va_end(args);
}

void Logger::Debug(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLogV(LogLevel::Debug, fmt, args);
    va_end(args);
}

void Logger::LogHr(const char* methodName, HRESULT hr) {
    Error("%s failed with HRESULT = 0x%08X",
          methodName ? methodName : "<unknown>",
          static_cast<unsigned int>(hr));
}

} // namespace bridge
