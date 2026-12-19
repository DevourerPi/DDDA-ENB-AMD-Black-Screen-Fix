#pragma once

#include <windows.h>

namespace bridge {

enum class LogLevel : int {
    Off = 0,
    Error = 1,
    Info = 2,
    Debug = 3
};

class Logger {
public:
    static void Error(const char* fmt, ...);
    static void Info(const char* fmt, ...);
    static void Debug(const char* fmt, ...);
    static void LogHr(const char* methodName, HRESULT hr);
};

} // namespace bridge

#define HR_LOG(hrExpr, methodName)                                       \
    do {                                                                 \
        const HRESULT hr_val_ = (hrExpr);                                \
        if (FAILED(hr_val_)) {                                           \
            ::bridge::Logger::LogHr((methodName), hr_val_);              \
        }                                                                \
    } while (0)
