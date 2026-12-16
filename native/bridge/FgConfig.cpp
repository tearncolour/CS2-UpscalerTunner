#include "FgConfig.h"
#include "FgLog.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace utfg
{
    FgPersistentConfig MakeDefaultConfig()
    {
        FgPersistentConfig cfg{};
        cfg.proxyEnabled               = true;
        cfg.runtime.structSize         = sizeof(FgRuntimeConfig);
        cfg.runtime.enabled            = 1;
        cfg.runtime.preferredBackend   = FG_BACKEND_AUTO;
        cfg.runtime.hudMode            = FG_HUD_HUDLESS_DIFF;
        cfg.runtime.dlssgMultiplier    = 2;
        cfg.runtime.reflexMode         = FG_REFLEX_ON;
        cfg.runtime.allowAsyncCompute  = 1;
        cfg.runtime.flipMotionVectorY  = 0;
        cfg.runtime.debugFlags         = FG_DEBUG_NONE;
        cfg.runtime.pacingMode         = FG_PACING_CS2_ANTI_STALL;
        cfg.runtime.baseFpsCap         = 0;
        cfg.runtime.uiPremulAlpha      = 1;
        cfg.runtime.dlssgDynamicMode   = FG_DLSSG_MODE_FIXED;
        return cfg;
    }

    FgPersistentConfig LoadConfigIni(const std::wstring& fgDir)
    {
        FgPersistentConfig cfg = MakeDefaultConfig();
        std::wstring iniPath = fgDir + L"\\UpscalerTunerFG.ini";

        if (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            SaveConfigIni(fgDir, cfg);
            return cfg;
        }

        const wchar_t* sec = L"FrameGeneration";
        cfg.proxyEnabled              = GetPrivateProfileIntW(sec, L"ProxyEnabled", 1, iniPath.c_str()) != 0;
        cfg.runtime.enabled           = GetPrivateProfileIntW(sec, L"Enabled", 1, iniPath.c_str()) != 0 ? 1 : 0;
        cfg.runtime.preferredBackend  = GetPrivateProfileIntW(sec, L"PreferredBackend", FG_BACKEND_AUTO, iniPath.c_str());
        cfg.runtime.hudMode           = GetPrivateProfileIntW(sec, L"HudMode", FG_HUD_HUDLESS_DIFF, iniPath.c_str());
        cfg.runtime.dlssgMultiplier   = GetPrivateProfileIntW(sec, L"DlssgMultiplier", 2, iniPath.c_str());
        cfg.runtime.reflexMode        = GetPrivateProfileIntW(sec, L"ReflexMode", FG_REFLEX_ON, iniPath.c_str());
        cfg.runtime.allowAsyncCompute = GetPrivateProfileIntW(sec, L"AllowAsyncCompute", 1, iniPath.c_str()) != 0 ? 1 : 0;
        cfg.runtime.flipMotionVectorY = GetPrivateProfileIntW(sec, L"FlipMotionVectorY", 0, iniPath.c_str()) != 0 ? 1 : 0;
        cfg.runtime.debugFlags        = static_cast<uint32_t>(GetPrivateProfileIntW(sec, L"DebugFlags", 0, iniPath.c_str()));
        cfg.runtime.pacingMode        = GetPrivateProfileIntW(sec, L"PacingMode", FG_PACING_CS2_ANTI_STALL, iniPath.c_str());
        cfg.runtime.baseFpsCap        = GetPrivateProfileIntW(sec, L"BaseFpsCap", 0, iniPath.c_str());
        cfg.runtime.uiPremulAlpha     = GetPrivateProfileIntW(sec, L"UiPremulAlpha", 1, iniPath.c_str()) != 0 ? 1 : 0;
        cfg.runtime.dlssgDynamicMode  = GetPrivateProfileIntW(sec, L"DlssgDynamicMode", FG_DLSSG_MODE_FIXED, iniPath.c_str());

        if (cfg.runtime.dlssgMultiplier < 2) cfg.runtime.dlssgMultiplier = 2;
        if (cfg.runtime.dlssgMultiplier > 4) cfg.runtime.dlssgMultiplier = 4;
        if (cfg.runtime.pacingMode < 0 || cfg.runtime.pacingMode > 3) cfg.runtime.pacingMode = FG_PACING_CS2_ANTI_STALL;

        LogInfo("Loaded INI: ProxyEnabled=%d Enabled=%d Backend=%d HudMode=%d DLSSG=%dx Reflex=%d Async=%d Pacing=%d BaseCap=%d",
            cfg.proxyEnabled ? 1 : 0, cfg.runtime.enabled, cfg.runtime.preferredBackend,
            cfg.runtime.hudMode, cfg.runtime.dlssgMultiplier, cfg.runtime.reflexMode, cfg.runtime.allowAsyncCompute,
            cfg.runtime.pacingMode, cfg.runtime.baseFpsCap);
        return cfg;
    }

    void SaveConfigIni(const std::wstring& fgDir, const FgPersistentConfig& cfg)
    {
        std::wstring iniPath = fgDir + L"\\UpscalerTunerFG.ini";
        FILE* f = nullptr;
        _wfopen_s(&f, iniPath.c_str(), L"wt");
        if (!f)
        {
            LogWarn("Failed to write INI file");
            return;
        }
        fprintf(f,
            "; UpscalerTuner Frame Generation Configuration\n"
            "; PreferredBackend: 0=Off, 1=Auto, 2=FSR_FG, 3=DLSS_G\n"
            "; HudMode: 0=HudlessDiff, 1=ExplicitUiTexture, 2=None\n"
            "[FrameGeneration]\n"
            "ProxyEnabled=%d\n"
            "Enabled=%d\n"
            "PreferredBackend=%d\n"
            "HudMode=%d\n"
            "DlssgMultiplier=%d\n"
            "ReflexMode=%d\n"
            "AllowAsyncCompute=%d\n"
            "FlipMotionVectorY=%d\n"
            "DebugFlags=%u\n"
            "PacingMode=%d\n"
            "BaseFpsCap=%d\n"
            "UiPremulAlpha=%d\n"
            "DlssgDynamicMode=%d\n",
            cfg.proxyEnabled ? 1 : 0,
            cfg.runtime.enabled,
            cfg.runtime.preferredBackend,
            cfg.runtime.hudMode,
            cfg.runtime.dlssgMultiplier,
            cfg.runtime.reflexMode,
            cfg.runtime.allowAsyncCompute,
            cfg.runtime.flipMotionVectorY,
            cfg.runtime.debugFlags,
            cfg.runtime.pacingMode,
            cfg.runtime.baseFpsCap,
            cfg.runtime.uiPremulAlpha,
            cfg.runtime.dlssgDynamicMode);
        fclose(f);
    }
}
