#pragma once

#include <string>

namespace utfg
{
    void LogInit(const std::wstring& fgDir);
    void LogShutdown();
    void LogInfo(const char* fmt, ...);
    void LogWarn(const char* fmt, ...);
    void LogError(const char* fmt, ...);
    std::wstring GetFgDirectory();
}
