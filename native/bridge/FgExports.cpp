#ifndef UT_FG_EXPORTS
#define UT_FG_EXPORTS
#endif
#include "../include/FgBridgeApi.h"
#include "FgConfig.h"
#include "FgLog.h"
#include "FgProxyFactory.h"
#include "FgProxySwapChain.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

using Microsoft::WRL::ComPtr;

namespace utfg
{
    bool            IsProxyBridgeEnabled();
    FgRuntimeConfig GetLiveRuntimeConfig();
    uint32_t        GetLiveRuntimeConfigVersion();
    bool            HasActiveSwapChain();
    void            SetSuppressUnityUiBlitFast(bool suppress);

    namespace
    {
        std::mutex            g_StateMutex;
        FgPersistentConfig    g_Config = MakeDefaultConfig();
        std::atomic<uint32_t> g_ConfigVersion{ 1 };
        FgProxySwapChain*     g_ActiveSwapChain = nullptr;
        std::atomic<bool>   g_SuppressUiFast{ false };
        HMODULE             g_RealDxgiModule = nullptr;
        HMODULE             g_SelfModule = nullptr;

        // COM VTable hook state for real IDXGIFactory::CreateSwapChain[10] & IDXGIFactory2::CreateSwapChainForHwnd[15]
        using PfnCreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
        using PfnCreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(
            IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);

        std::mutex                  g_HookMutex;
        bool                        g_VTableHooked = false;
        PfnCreateSwapChain          g_OrigCreateSwapChain = nullptr;
        PfnCreateSwapChainForHwnd   g_OrigCreateSwapChainForHwnd = nullptr;
        thread_local bool           t_InInternalCreate = false;

        bool TryCreateBridge(
            IDXGIFactory* realFactory,
            IUnknown* pDevice,
            HWND hWnd,
            const DXGI_SWAP_CHAIN_DESC1& desc1,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fsDesc,
            IDXGISwapChain1** ppSwapChain)
        {
            if (t_InInternalCreate || !IsProxyBridgeEnabled() || !realFactory || !pDevice || !hWnd)
                return false;

            if (HasActiveSwapChain())
            {
                ComPtr<ID3D11Device> probe11;
                if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&probe11))))
                {
                    RECT prc{};
                    GetClientRect(hWnd, &prc);
                    UINT pw = desc1.Width  != 0 ? desc1.Width  : static_cast<UINT>(prc.right - prc.left);
                    UINT ph = desc1.Height != 0 ? desc1.Height : static_cast<UINT>(prc.bottom - prc.top);
                    if (pw >= 320 && ph >= 240)
                        LogWarn("TryCreateBridge: skipped concurrent D3D11 SwapChain (%ux%u, hwnd=%p) while active proxy exists", pw, ph, hWnd);
                }
                return false;
            }

            // Only intercept D3D11 devices (never D3D12 queues)
            ComPtr<ID3D11Device> d3d11Dev;
            if (FAILED(pDevice->QueryInterface(IID_PPV_ARGS(&d3d11Dev))))
                return false;

            ComPtr<IDXGIFactory4> f4;
            if (FAILED(realFactory->QueryInterface(IID_PPV_ARGS(&f4))))
                return false;

            RECT rc{};
            GetClientRect(hWnd, &rc);
            UINT w = desc1.Width  != 0 ? desc1.Width  : static_cast<UINT>(rc.right - rc.left);
            UINT h = desc1.Height != 0 ? desc1.Height : static_cast<UINT>(rc.bottom - rc.top);
            if (w < 320 || h < 240)
                return false;

            const FgRuntimeConfig cfg = GetLiveRuntimeConfig();
            if (cfg.preferredBackend == FG_BACKEND_NONE)
                return false;

            t_InInternalCreate = true;
            auto* proxySc = new FgProxySwapChain();
            bool ok = proxySc->Initialize(
                d3d11Dev.Get(),
                f4.Get(),
                hWnd,
                desc1,
                fsDesc,
                static_cast<FgBackendType>(cfg.preferredBackend),
                cfg.allowAsyncCompute != 0,
                GetFgDirectory());
            t_InInternalCreate = false;

            if (!ok)
            {
                proxySc->Release();
                LogWarn("VTable hook: FgProxySwapChain init failed, falling back to vanilla D3D11 SwapChain");
                return false;
            }

            *ppSwapChain = proxySc;
            return true;
        }

        HRESULT STDMETHODCALLTYPE Hook_CreateSwapChain(
            IDXGIFactory* self,
            IUnknown* pDevice,
            DXGI_SWAP_CHAIN_DESC* pDesc,
            IDXGISwapChain** ppSwapChain)
        {
            if (pDesc && ppSwapChain)
            {
                DXGI_SWAP_CHAIN_DESC1 d1{};
                d1.Width       = pDesc->BufferDesc.Width;
                d1.Height      = pDesc->BufferDesc.Height;
                d1.Format      = pDesc->BufferDesc.Format;
                d1.SampleDesc  = pDesc->SampleDesc;
                d1.BufferUsage = pDesc->BufferUsage;
                d1.BufferCount = pDesc->BufferCount;
                d1.Scaling     = DXGI_SCALING_STRETCH;
                d1.SwapEffect  = pDesc->SwapEffect;
                d1.AlphaMode   = DXGI_ALPHA_MODE_UNSPECIFIED;
                d1.Flags       = pDesc->Flags;

                DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs{};
                fs.RefreshRate      = pDesc->BufferDesc.RefreshRate;
                fs.ScanlineOrdering = pDesc->BufferDesc.ScanlineOrdering;
                fs.Scaling          = pDesc->BufferDesc.Scaling;
                fs.Windowed         = pDesc->Windowed;

                IDXGISwapChain1* sc1 = nullptr;
                if (TryCreateBridge(self, pDevice, pDesc->OutputWindow, d1, &fs, &sc1))
                {
                    *ppSwapChain = sc1;
                    return S_OK;
                }
            }
            return g_OrigCreateSwapChain(self, pDevice, pDesc, ppSwapChain);
        }

        HRESULT STDMETHODCALLTYPE Hook_CreateSwapChainForHwnd(
            IDXGIFactory2* self,
            IUnknown* pDevice,
            HWND hWnd,
            const DXGI_SWAP_CHAIN_DESC1* pDesc,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
            IDXGIOutput* pRestrictToOutput,
            IDXGISwapChain1** ppSwapChain)
        {
            if (pDesc && ppSwapChain)
            {
                if (TryCreateBridge(self, pDevice, hWnd, *pDesc, pFullscreenDesc, ppSwapChain))
                    return S_OK;
            }
            return g_OrigCreateSwapChainForHwnd(self, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
        }

        void InstallFactoryVTableHooks(IUnknown* factoryUnk)
        {
            std::lock_guard<std::mutex> lock(g_HookMutex);
            if (g_VTableHooked || !factoryUnk)
                return;

            ComPtr<IDXGIFactory2> f2;
            if (FAILED(factoryUnk->QueryInterface(IID_PPV_ARGS(&f2))))
                return;

            void** vtbl = *reinterpret_cast<void***>(f2.Get());
            if (!vtbl)
                return;

            DWORD oldProt = 0;
            if (!VirtualProtect(&vtbl[10], sizeof(void*) * 6, PAGE_EXECUTE_READWRITE, &oldProt))
            {
                LogError("VirtualProtect on IDXGIFactory2 vtable failed (err=%lu)", GetLastError());
                return;
            }

            g_OrigCreateSwapChain        = reinterpret_cast<PfnCreateSwapChain>(vtbl[10]);
            g_OrigCreateSwapChainForHwnd = reinterpret_cast<PfnCreateSwapChainForHwnd>(vtbl[15]);
            vtbl[10] = reinterpret_cast<void*>(&Hook_CreateSwapChain);
            vtbl[15] = reinterpret_cast<void*>(&Hook_CreateSwapChainForHwnd);

            DWORD dummy = 0;
            VirtualProtect(&vtbl[10], sizeof(void*) * 6, oldProt, &dummy);
            FlushInstructionCache(GetCurrentProcess(), &vtbl[10], sizeof(void*) * 6);

            g_VTableHooked = true;
            LogInfo("Installed IDXGIFactory::CreateSwapChain[10] & CreateSwapChainForHwnd[15] VTable hooks");
        }

        FgProxySwapChain* AcquireActiveSwapChain()
        {
            std::lock_guard<std::mutex> lock(g_StateMutex);
            if (g_ActiveSwapChain && g_ActiveSwapChain->TryAddRef())
                return g_ActiveSwapChain;
            return nullptr;
        }

        void __stdcall UnityRenderEventCallback(int eventId, void* data)
        {
            if (eventId == UT_FG_EVENT_CAPTURE_FRAME_ACK && data)
            {
                auto* pkt = static_cast<FgTrackedFramePacket*>(data);
                if (pkt->input.structSize >= sizeof(FgFrameInput))
                {
                    FgProxySwapChain* sc = AcquireActiveSwapChain();
                    if (sc)
                    {
                        sc->CaptureUnityFrameOnRenderThread(pkt->input, pkt->reserved);
                        sc->Release();
                    }
                }
                // Release-barrier acknowledgment so Main Thread knows this unmanaged packet slot is safe to reuse or free
                InterlockedExchange(&pkt->state, 2);
                return;
            }

            if (eventId != UT_FG_EVENT_CAPTURE_FRAME || !data)
                return;

            const auto* input = static_cast<const FgFrameInput*>(data);
            if (input->structSize < sizeof(FgFrameInput))
                return;

            FgProxySwapChain* sc = AcquireActiveSwapChain();
            if (sc)
            {
                sc->CaptureUnityFrameOnRenderThread(*input);
                sc->Release();
            }
        }
    }

    bool IsProxyBridgeEnabled()
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        return g_Config.proxyEnabled;
    }

    FgRuntimeConfig GetLiveRuntimeConfig()
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        return g_Config.runtime;
    }

    uint32_t GetLiveRuntimeConfigVersion()
    {
        return g_ConfigVersion.load(std::memory_order_acquire);
    }

    bool HasActiveSwapChain()
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        return g_ActiveSwapChain != nullptr;
    }

    void RegisterActiveSwapChain(FgProxySwapChain* sc)
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        g_ActiveSwapChain = sc;
    }

    void UnregisterActiveSwapChain(FgProxySwapChain* sc)
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        if (g_ActiveSwapChain == sc)
        {
            g_ActiveSwapChain = nullptr;
            g_SuppressUiFast.store(false, std::memory_order_relaxed);
        }
    }

    void SetSuppressUnityUiBlitFast(bool suppress)
    {
        g_SuppressUiFast.store(suppress, std::memory_order_relaxed);
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    (void)lpReserved;
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hModule);
        utfg::g_SelfModule = hModule;

        wchar_t pathBuf[MAX_PATH]{};
        GetModuleFileNameW(hModule, pathBuf, MAX_PATH);
        std::wstring dir(pathBuf);
        size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dir = dir.substr(0, slash);

        utfg::LogInit(dir);
        utfg::g_Config = utfg::LoadConfigIni(dir);
        utfg::g_ConfigVersion.fetch_add(1, std::memory_order_release);
        utfg::LogInfo("UpscalerTunerFG.dll attached (ABI v%u)", UT_FG_ABI_VERSION);
    }
    else if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        utfg::LogShutdown();
    }
    return TRUE;
}

extern "C"
{
    UT_FG_API uint32_t __cdecl UtFg_GetAbiVersion(void)
    {
        return UT_FG_ABI_VERSION;
    }

    UT_FG_API uint32_t __cdecl UtFg_GetCapabilities(void)
    {
        return UT_FG_CAP_TRACKED_CAPTURE_ACK | UT_FG_CAP_UI_FALLBACK;
    }

    UT_FG_API void __cdecl UtFg_SetConfig(const FgRuntimeConfig* cfg)
    {
        if (!cfg || cfg->structSize < sizeof(FgRuntimeConfig))
            return;
        std::lock_guard<std::mutex> lock(utfg::g_StateMutex);
        utfg::g_Config.runtime = *cfg;
        // Persist ProxyEnabled=0 when user selects Upscaler-Only / Off backend so next launch has 0 DXGI bridge overhead
        utfg::g_Config.proxyEnabled = (utfg::g_Config.runtime.preferredBackend != FG_BACKEND_NONE);
        if (utfg::g_Config.runtime.dlssgMultiplier < 2) utfg::g_Config.runtime.dlssgMultiplier = 2;
        if (utfg::g_Config.runtime.dlssgMultiplier > 4) utfg::g_Config.runtime.dlssgMultiplier = 4;
        utfg::g_ConfigVersion.fetch_add(1, std::memory_order_release);
    }

    UT_FG_API void __cdecl UtFg_GetConfig(FgRuntimeConfig* outCfg)
    {
        if (!outCfg || outCfg->structSize < sizeof(FgRuntimeConfig))
            return;
        std::lock_guard<std::mutex> lock(utfg::g_StateMutex);
        *outCfg = utfg::g_Config.runtime;
    }

    UT_FG_API void __cdecl UtFg_SaveConfigToIni(void)
    {
        utfg::FgPersistentConfig copy{};
        {
            std::lock_guard<std::mutex> lock(utfg::g_StateMutex);
            copy = utfg::g_Config;
        }
        utfg::SaveConfigIni(utfg::GetFgDirectory(), copy);
    }

    UT_FG_API void __cdecl UtFg_GetMetrics(FgMetrics* out)
    {
        if (!out || out->structSize != sizeof(FgMetrics)) return;
        *out = { sizeof(FgMetrics) };
        if (auto* sc = utfg::AcquireActiveSwapChain())
        {
            sc->FillMetrics(*out);
            sc->Release();
        }
    }

    UT_FG_API void __cdecl UtFg_GetStatus(FgStatus* outStatus)
    {
        if (!outStatus || outStatus->structSize < sizeof(FgStatus))
            return;

        uint32_t sz = outStatus->structSize;
        std::memset(outStatus, 0, sz);
        outStatus->structSize = sz;
        outStatus->abiVersion = UT_FG_ABI_VERSION;

        utfg::FgProxySwapChain* sc = utfg::AcquireActiveSwapChain();
        if (sc)
        {
            sc->FillStatus(*outStatus);
            sc->Release();
        }
    }

    UT_FG_API int32_t __cdecl UtFg_ShouldSuppressUnityUiBlit(void)
    {
        // Lock-free atomic fast path (zero mutex / AddRef / Release per frame!)
        return utfg::g_SuppressUiFast.load(std::memory_order_relaxed) ? 1 : 0;
    }

    UT_FG_API void __cdecl UtFg_NotifyMainThreadFrameStart(uint64_t frameIndex)
    {
        utfg::FgProxySwapChain* sc = utfg::AcquireActiveSwapChain();
        if (sc)
        {
            sc->OnMainThreadFrameStart(frameIndex);
            sc->Release();
        }
    }

    UT_FG_API void __cdecl UtFg_NotifyRenderSubmitPhase(int32_t phase)
    {
        utfg::FgProxySwapChain* sc = utfg::AcquireActiveSwapChain();
        if (sc)
        {
            sc->OnRenderSubmitPhase(phase);
            sc->Release();
        }
    }

    UT_FG_API PfnUnityRenderEventAndData __cdecl UtFg_GetRenderEventCallback(void)
    {
        return &utfg::UnityRenderEventCallback;
    }

    UT_FG_API void __cdecl UtFg_SetRealDxgiModule(void* hRealDxgi)
    {
        std::lock_guard<std::mutex> lock(utfg::g_StateMutex);
        utfg::g_RealDxgiModule = static_cast<HMODULE>(hRealDxgi);
    }

    UT_FG_API long __cdecl UtFg_WrapDxgiFactory(void** ppFactory)
    {
        if (!ppFactory || !*ppFactory)
            return S_OK;
        // Install COM VTable hooks on the real IDXGIFactory2 class so BOTH CreateDXGIFactory*
        // AND D3D11CreateDevice -> GetAdapter() -> GetParent() paths are intercepted cleanly!
        utfg::InstallFactoryVTableHooks(static_cast<IUnknown*>(*ppFactory));
        return S_OK;
    }
}
