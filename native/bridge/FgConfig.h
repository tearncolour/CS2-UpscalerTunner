#pragma once

#include "../include/FgBridgeApi.h"
#include <string>

namespace utfg
{
    struct FgPersistentConfig
    {
        FgRuntimeConfig runtime{};
        bool proxyEnabled = true;
    };

    FgPersistentConfig MakeDefaultConfig();
    FgPersistentConfig LoadConfigIni(const std::wstring& fgDir);
    void SaveConfigIni(const std::wstring& fgDir, const FgPersistentConfig& cfg);
}
