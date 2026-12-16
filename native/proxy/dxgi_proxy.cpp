// Thin dxgi.dll proxy placed in the game root directory.
// - Exports all 20 Windows System32\dxgi.dll functions with matching ordinals (@1..@20).
// - Compiled with /MT (zero external VCRUNTIME/MSVCP140 dependency).
// - Loads <GameRoot>\UpscalerTuner_FG\UpscalerTunerFG.dll on first factory creation.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_6.h>
#include <atomic>

#include "../include/FgBridgeApi.h"

namespace
{
    SRWLOCK           g_Lock          = SRWLOCK_INIT;
    HMODULE           g_SelfModule    = nullptr;
    HMODULE           g_RealDxgi      = nullptr;
    HMODULE           g_BridgeModule  = nullptr;
    std::atomic<bool> g_RealDxgiReady{ false };
    std::atomic<bool> g_BridgeReady{ false };

    using PfnCreateDXGIFactory          = HRESULT(WINAPI*)(REFIID, void**);
    using PfnCreateDXGIFactory1         = HRESULT(WINAPI*)(REFIID, void**);
    using PfnCreateDXGIFactory2         = HRESULT(WINAPI*)(UINT, REFIID, void**);
    using PfnGeneric6                   = INT_PTR(WINAPI*)(INT_PTR, INT_PTR, INT_PTR, INT_PTR, INT_PTR, INT_PTR);
    using PfnWrapFactory                = long(__cdecl*)(void**);
    using PfnSetRealDxgi                = void(__cdecl*)(void*);

    PfnCreateDXGIFactory  g_CreateDXGIFactory  = nullptr;
    PfnCreateDXGIFactory1 g_CreateDXGIFactory1 = nullptr;
    PfnCreateDXGIFactory2 g_CreateDXGIFactory2 = nullptr;

    PfnWrapFactory g_WrapFactory = nullptr;
    PfnSetRealDxgi g_SetRealDxgi = nullptr;

    void EnsureRealDxgiLoaded()
    {
        if (g_RealDxgiReady.load(std::memory_order_acquire)) return;
        AcquireSRWLockExclusive(&g_Lock);
        if (!g_RealDxgiReady.load(std::memory_order_relaxed))
        {
            wchar_t sysDir[MAX_PATH]{};
            GetSystemDirectoryW(sysDir, MAX_PATH);
            wchar_t realPath[MAX_PATH]{};
            lstrcpynW(realPath, sysDir, MAX_PATH);
            lstrcatW(realPath, L"\\dxgi.dll");
            HMODULE mod = LoadLibraryW(realPath);
            if (mod)
            {
                g_RealDxgi           = mod;
                g_CreateDXGIFactory  = reinterpret_cast<PfnCreateDXGIFactory>(GetProcAddress(mod, "CreateDXGIFactory"));
                g_CreateDXGIFactory1 = reinterpret_cast<PfnCreateDXGIFactory1>(GetProcAddress(mod, "CreateDXGIFactory1"));
                g_CreateDXGIFactory2 = reinterpret_cast<PfnCreateDXGIFactory2>(GetProcAddress(mod, "CreateDXGIFactory2"));
            }
            g_RealDxgiReady.store(true, std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&g_Lock);
    }

    FARPROC GetRealProc(const char* name)
    {
        EnsureRealDxgiLoaded();
        return g_RealDxgi ? GetProcAddress(g_RealDxgi, name) : nullptr;
    }

    void EnsureBridgeLoaded()
    {
        if (g_BridgeReady.load(std::memory_order_acquire)) return;
        AcquireSRWLockExclusive(&g_Lock);
        if (!g_BridgeReady.load(std::memory_order_relaxed))
        {
            wchar_t pathBuf[MAX_PATH]{};
            GetModuleFileNameW(g_SelfModule, pathBuf, MAX_PATH);
            int lastSlash = -1;
            for (int i = 0; pathBuf[i] != L'\0'; ++i)
                if (pathBuf[i] == L'\\' || pathBuf[i] == L'/') lastSlash = i;
            if (lastSlash >= 0) pathBuf[lastSlash] = L'\0';

            wchar_t bridgePath[MAX_PATH]{};
            lstrcpynW(bridgePath, pathBuf, MAX_PATH);
            lstrcatW(bridgePath, L"\\UpscalerTuner_FG\\UpscalerTunerFG.dll");
            HMODULE bridge = LoadLibraryExW(bridgePath, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!bridge)
            {
                lstrcpynW(bridgePath, pathBuf, MAX_PATH);
                lstrcatW(bridgePath, L"\\UpscalerTunerFG.dll");
                bridge = LoadLibraryExW(bridgePath, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            }
            if (bridge)
            {
                g_BridgeModule = bridge;
                g_SetRealDxgi  = reinterpret_cast<PfnSetRealDxgi>(GetProcAddress(bridge, "UtFg_SetRealDxgiModule"));
                g_WrapFactory  = reinterpret_cast<PfnWrapFactory>(GetProcAddress(bridge, "UtFg_WrapDxgiFactory"));
                if (g_SetRealDxgi && g_RealDxgi)
                    g_SetRealDxgi(g_RealDxgi);
            }
            g_BridgeReady.store(true, std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&g_Lock);
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved)
{
    (void)lpReserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hModule);
        g_SelfModule = hModule;
    }
    return TRUE;
}

#define FORWARD_STUB(NAME) \
    INT_PTR WINAPI Proxy_##NAME(INT_PTR a1, INT_PTR a2, INT_PTR a3, INT_PTR a4, INT_PTR a5, INT_PTR a6) \
    { \
        auto fn = reinterpret_cast<PfnGeneric6>(GetRealProc(#NAME)); \
        return fn ? fn(a1, a2, a3, a4, a5, a6) : 0; \
    }

extern "C"
{
    HRESULT WINAPI Proxy_CreateDXGIFactory(REFIID riid, void** ppFactory)
    {
        EnsureRealDxgiLoaded();
        if (!g_CreateDXGIFactory) return E_FAIL;
        HRESULT hr = g_CreateDXGIFactory(riid, ppFactory);
        if (SUCCEEDED(hr) && ppFactory && *ppFactory)
        {
            EnsureBridgeLoaded();
            if (g_WrapFactory) g_WrapFactory(ppFactory);
        }
        return hr;
    }

    HRESULT WINAPI Proxy_CreateDXGIFactory1(REFIID riid, void** ppFactory)
    {
        EnsureRealDxgiLoaded();
        if (!g_CreateDXGIFactory1) return E_FAIL;
        HRESULT hr = g_CreateDXGIFactory1(riid, ppFactory);
        if (SUCCEEDED(hr) && ppFactory && *ppFactory)
        {
            EnsureBridgeLoaded();
            if (g_WrapFactory) g_WrapFactory(ppFactory);
        }
        return hr;
    }

    HRESULT WINAPI Proxy_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory)
    {
        EnsureRealDxgiLoaded();
        if (!g_CreateDXGIFactory2) return E_FAIL;
        HRESULT hr = g_CreateDXGIFactory2(Flags, riid, ppFactory);
        if (SUCCEEDED(hr) && ppFactory && *ppFactory)
        {
            EnsureBridgeLoaded();
            if (g_WrapFactory) g_WrapFactory(ppFactory);
        }
        return hr;
    }

    FORWARD_STUB(ApplyCompatResolutionQuirking)
    FORWARD_STUB(CompatString)
    FORWARD_STUB(CompatValue)
    FORWARD_STUB(DXGIDumpJournal)
    FORWARD_STUB(PIXBeginCapture)
    FORWARD_STUB(PIXEndCapture)
    FORWARD_STUB(PIXGetCaptureState)
    FORWARD_STUB(SetAppCompatStringPointer)
    FORWARD_STUB(UpdateHMDEmulationStatus)
    FORWARD_STUB(DXGID3D10CreateDevice)
    FORWARD_STUB(DXGID3D10CreateLayeredDevice)
    FORWARD_STUB(DXGID3D10GetLayeredDeviceSize)
    FORWARD_STUB(DXGID3D10RegisterLayers)
    FORWARD_STUB(DXGIDeclareAdapterRemovalSupport)
    FORWARD_STUB(DXGIDisableVBlankVirtualization)
    FORWARD_STUB(DXGIGetDebugInterface1)
    FORWARD_STUB(DXGIReportAdapterConfiguration)
}
