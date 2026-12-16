#include "FgLog.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <share.h>

namespace utfg
{
    namespace
    {
        std::mutex   g_LogMutex;
        FILE*        g_LogFile = nullptr;
        std::wstring g_FgDir;
        uint32_t     g_InfoFlushCount = 0;

        void WriteLine(const char* level, bool urgentFlush, const char* fmt, va_list args)
        {
            char msg[2048];
            vsnprintf(msg, sizeof(msg), fmt, args);
            msg[sizeof(msg) - 1] = '\0';

            SYSTEMTIME st{};
            GetLocalTime(&st);

            char line[2340];
            const int prefixLen = 18; // "[UpscalerTunerFG] "
            snprintf(line, sizeof(line), "[UpscalerTunerFG] [%02u:%02u:%02u.%03u] [%s] %s\n",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level, msg);

            OutputDebugStringA(line);

            std::lock_guard<std::mutex> lock(g_LogMutex);
            if (g_LogFile)
            {
                fputs(line + prefixLen, g_LogFile);
                if (urgentFlush || g_InfoFlushCount < 32u)
                {
                    if (!urgentFlush)
                        ++g_InfoFlushCount;
                    fflush(g_LogFile);
                }
            }
        }
    }

    void LogInit(const std::wstring& fgDir)
    {
        std::lock_guard<std::mutex> lock(g_LogMutex);
        g_FgDir = fgDir;
        if (g_LogFile)
        {
            fclose(g_LogFile);
            g_LogFile = nullptr;
        }

        std::wstring logPath = fgDir + L"\\UpscalerTunerFG.log";
        g_InfoFlushCount = 0;
        g_LogFile = _wfsopen(logPath.c_str(), L"wt", _SH_DENYWR);
        if (g_LogFile)
        {
            fputs("=== UpscalerTunerFG Session Start ===\n", g_LogFile);
            fflush(g_LogFile);
        }
    }

    void LogShutdown()
    {
        std::lock_guard<std::mutex> lock(g_LogMutex);
        if (g_LogFile)
        {
            fputs("=== UpscalerTunerFG Session End ===\n", g_LogFile);
            fclose(g_LogFile);
            g_LogFile = nullptr;
        }
    }

    void LogInfo(const char* fmt, ...)
    {
        va_list args;
        va_start(args, fmt);
        WriteLine("INFO", false, fmt, args);
        va_end(args);
    }

    void LogWarn(const char* fmt, ...)
    {
        va_list args;
        va_start(args, fmt);
        WriteLine("WARN", true, fmt, args);
        va_end(args);
    }

    void LogError(const char* fmt, ...)
    {
        va_list args;
        va_start(args, fmt);
        WriteLine("ERR ", true, fmt, args);
        va_end(args);
    }

    std::wstring GetFgDirectory()
    {
        std::lock_guard<std::mutex> lock(g_LogMutex);
        return g_FgDir;
    }
}
