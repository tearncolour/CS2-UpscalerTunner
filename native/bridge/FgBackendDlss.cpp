#include "FgBackendDlss.h"
#include "FgLog.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace utfg
{
    void FgBackendDlss::SlLogCallback(sl::LogType type, const char* msg)
    {
        if (!msg) return;
        if (type == sl::LogType::eError)
        {
            LogError("[SL] %s", msg);
            return;
        }
        if (type == sl::LogType::eWarn)
        {
            LogWarn("[SL] %s", msg);
            return;
        }

        // Suppress high-frequency Streamline INFO spam (eDynamic flips SetMaximumFrameLatency ~20-30x/sec,
        // which would otherwise trigger synchronous fflush() stalls on the Present thread and bloat logs to 7000+ lines).
        if (std::strstr(msg, "throttleFlipQueue") != nullptr
            || std::strstr(msg, "SetMaximumFrameLatency") != nullptr
            || std::strstr(msg, "NGXLoadConfig") != nullptr
            || std::strstr(msg, "NGXSecureLoadFeature") != nullptr
            || std::strstr(msg, "IsFeatureDenied") != nullptr)
        {
            return;
        }

        LogInfo("[SL] %s", msg);
    }

    void FgBackendDlss::SlApiErrorCallback(const sl::APIError& err)
    {
        static int s_ApiErrCount = 0;
        if (s_ApiErrCount++ < 15)
            LogWarn("FgBackendDlss: Streamline deferred API error hr=0x%08X", (uint32_t)err.hres);
    }

    bool FgBackendDlss::LoadStreamline(const std::wstring& fgDir)
    {
        std::wstring slPath = fgDir + L"\\sl.interposer.dll";
        m_SlMod = LoadLibraryExW(
            slPath.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!m_SlMod)
        {
            DWORD err = ::GetLastError();
            char buf[160];
            snprintf(buf, sizeof(buf), "sl.interposer.dll not found or failed to load (err=%lu)", err);
            m_LastError = buf;
            LogWarn("%s", m_LastError.c_str());
            return false;
        }

        m_slInit               = reinterpret_cast<PFun_slInit*>(GetProcAddress(m_SlMod, "slInit"));
        m_slShutdown           = reinterpret_cast<PFun_slShutdown*>(GetProcAddress(m_SlMod, "slShutdown"));
        m_slIsFeatureSupported = reinterpret_cast<PFun_slIsFeatureSupported*>(GetProcAddress(m_SlMod, "slIsFeatureSupported"));
        m_slSetD3DDevice       = reinterpret_cast<PFun_slSetD3DDevice*>(GetProcAddress(m_SlMod, "slSetD3DDevice"));
        m_slUpgradeInterface   = reinterpret_cast<PFun_slUpgradeInterface*>(GetProcAddress(m_SlMod, "slUpgradeInterface"));
        m_slGetNewFrameToken   = reinterpret_cast<PFun_slGetNewFrameToken*>(GetProcAddress(m_SlMod, "slGetNewFrameToken"));
        m_slSetConstants       = reinterpret_cast<PFun_slSetConstants*>(GetProcAddress(m_SlMod, "slSetConstants"));
        m_slSetTagForFrame     = reinterpret_cast<PFun_slSetTagForFrame*>(GetProcAddress(m_SlMod, "slSetTagForFrame"));
        m_slGetFeatureFunction = reinterpret_cast<PFun_slGetFeatureFunction*>(GetProcAddress(m_SlMod, "slGetFeatureFunction"));
        m_slGetFeatureVersion  = reinterpret_cast<PFun_slGetFeatureVersion*>(GetProcAddress(m_SlMod, "slGetFeatureVersion"));
        m_slFreeResources      = reinterpret_cast<PFun_slFreeResources*>(GetProcAddress(m_SlMod, "slFreeResources"));

        if (!m_slInit || !m_slShutdown || !m_slIsFeatureSupported || !m_slSetD3DDevice
            || !m_slUpgradeInterface || !m_slGetNewFrameToken || !m_slSetConstants
            || !m_slSetTagForFrame || !m_slGetFeatureFunction)
        {
            m_LastError = "sl.interposer.dll missing required Streamline exports";
            LogError("%s", m_LastError.c_str());
            FreeLibrary(m_SlMod);
            m_SlMod = nullptr;
            return false;
        }
        return true;
    }

    bool FgBackendDlss::Initialize(const FgBackendInitParams& params)
    {
        Shutdown();
        m_LastError.clear();

        if (!params.hwnd || !params.adapter || !params.realFactory)
        {
            m_LastError = "Invalid init params for DLSS-G backend";
            return false;
        }

        DXGI_ADAPTER_DESC1 adapterDesc{};
        params.adapter->GetDesc1(&adapterDesc);
        if (adapterDesc.VendorId != 0x10DE)
        {
            m_LastError = "DLSS-G requires an NVIDIA RTX 40/50 GPU";
            return false;
        }

        if (!LoadStreamline(params.fgDir))
            return false;

        const wchar_t* pluginPaths[1] = { params.fgDir.c_str() };
        const sl::Feature features[3] = { sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };

        sl::Preferences pref{};
        pref.showConsole        = false;
        pref.logLevel           = sl::LogLevel::eDefault;
        pref.pathsToPlugins     = pluginPaths;
        pref.numPathsToPlugins  = 1;
        pref.pathToLogsAndData  = params.fgDir.c_str();
        pref.logMessageCallback = &FgBackendDlss::SlLogCallback;
        // eUseManualHooking avoids recursive DXGI hook conflict with our dxgi.dll proxy
        pref.flags              = sl::PreferenceFlags::eDisableCLStateTracking
                                | sl::PreferenceFlags::eUseManualHooking
                                | sl::PreferenceFlags::eUseFrameBasedResourceTagging;
        pref.featuresToLoad     = features;
        pref.numFeaturesToLoad  = 3;
        pref.applicationId      = 231313132u; // Same Unity/CS2 project ID used by DLSSUnityPlugin
        pref.engine             = sl::EngineType::eUnity;
        pref.engineVersion      = "2022.3.71f1";
        pref.renderAPI          = sl::RenderAPI::eD3D12;

        sl::Result sr = m_slInit(pref, sl::kSDKVersion);
        if (sr != sl::Result::eOk)
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "slInit failed (result=%d)", (int)sr);
            m_LastError = buf;
            LogWarn("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }
        m_SlInitialized = true;

        sl::AdapterInfo adapterInfo{};
        adapterInfo.deviceLUID            = reinterpret_cast<uint8_t*>(&adapterDesc.AdapterLuid);
        adapterInfo.deviceLUIDSizeInBytes = sizeof(adapterDesc.AdapterLuid);
        sr = m_slIsFeatureSupported(sl::kFeatureDLSS_G, adapterInfo);
        if (sr != sl::Result::eOk)
        {
            char buf[160];
            snprintf(buf, sizeof(buf), "DLSS-G unsupported on this GPU/OS (slResult=%d; requires RTX 40/50 + HAGS)", (int)sr);
            m_LastError = buf;
            LogWarn("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }

        // Create native D3D12 device; keep m_NativeDevice for cross-API D3D11<->D3D12 interop
        // (OpenSharedHandle, CreateFence(SHARED), CreateSharedHandle, CreateCommandAllocator/List)
        // while upgrading m_Device ONCE for Streamline manual hooking.
        ID3D12Device* rawDev = nullptr;
        HRESULT hr = D3D12CreateDevice(params.adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&rawDev));
        if (FAILED(hr) || !rawDev)
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "D3D12CreateDevice failed (hr=0x%08X)", (uint32_t)hr);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }
        m_NativeDevice = rawDev; // AddRefs native device

        sr = m_slSetD3DDevice(rawDev);
        if (sr != sl::Result::eOk)
        {
            m_NativeDevice.Reset();
            rawDev->Release();
            char buf[128];
            snprintf(buf, sizeof(buf), "slSetD3DDevice failed (result=%d)", (int)sr);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }

        void* devPtr = rawDev;
        sr = m_slUpgradeInterface(&devPtr);
        if (sr != sl::Result::eOk)
            LogWarn("FgBackendDlss: slUpgradeInterface(ID3D12Device) returned %d", (int)sr);
        m_Device.Attach(static_cast<ID3D12Device*>(devPtr));

        // Creating the queue via the SL-upgraded m_Device ALREADY wraps it in SL proxy and invokes
        // slHookCreateCommandQueue:after — do NOT call slUpgradeInterface a second time!
        D3D12_COMMAND_QUEUE_DESC qDesc{};
        qDesc.Type     = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        hr = m_Device->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&m_Queue));
        if (FAILED(hr) || !m_Queue)
        {
            m_LastError = "CreateCommandQueue failed on SL-upgraded D3D12Device";
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }

        // Upgrade a reference to the real DXGI factory ONCE so CreateSwapChainForHwnd
        // automatically returns an SL-wrapped SwapChain and invokes slHookCreateSwapChainForHwnd.
        IDXGIFactory4* factoryRaw = params.realFactory;
        factoryRaw->AddRef();
        void* factoryPtr = factoryRaw;
        sr = m_slUpgradeInterface(&factoryPtr);
        if (sr != sl::Result::eOk)
            LogWarn("FgBackendDlss: slUpgradeInterface(IDXGIFactory) returned %d", (int)sr);
        m_UpgradedFactory.Attach(static_cast<IDXGIFactory4*>(factoryPtr));

        DXGI_SWAP_CHAIN_DESC1 scDesc = params.swapChainDesc1;
        scDesc.Format             = StripSrgbFormat(scDesc.Format);
        scDesc.SampleDesc.Count   = 1;
        scDesc.SampleDesc.Quality = 0;
        scDesc.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        // Use 4 backbuffers for DLSS-G so RTX 50 3x/4x/Dynamic MFG (where Streamline raises SetMaximumFrameLatency
        // to 4-6 for flip metering) never stalls Present() waiting for interpolated scanout buffers.
        scDesc.BufferCount        = std::max<UINT>(scDesc.BufferCount, 4u);
        scDesc.SwapEffect         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.Flags             &= ~(DXGI_SWAP_CHAIN_FLAG_NONPREROTATED | DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE);
        const bool wantTearing = params.allowTearing && (!params.hasFullscreenDesc || params.fullscreenDesc.Windowed != FALSE);
        if (wantTearing)
            scDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        else
            scDesc.Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

        ComPtr<IDXGISwapChain1> sc1;
        hr = m_UpgradedFactory->CreateSwapChainForHwnd(
            m_Queue.Get(),
            params.hwnd,
            &scDesc,
            params.hasFullscreenDesc ? &params.fullscreenDesc : nullptr,
            nullptr,
            &sc1);
        if (FAILED(hr) && (scDesc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING))
        {
            LogWarn("FgBackendDlss: CreateSwapChainForHwnd with ALLOW_TEARING failed (hr=0x%08X); retrying without ALLOW_TEARING", (uint32_t)hr);
            scDesc.Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
            hr = m_UpgradedFactory->CreateSwapChainForHwnd(
                m_Queue.Get(),
                params.hwnd,
                &scDesc,
                params.hasFullscreenDesc ? &params.fullscreenDesc : nullptr,
                nullptr,
                &sc1);
        }
        if (FAILED(hr) || !sc1)
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "SL CreateSwapChainForHwnd failed (hr=0x%08X)", (uint32_t)hr);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }
        m_HasTearingFlag        = (scDesc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0;
        m_HasWaitableObjectFlag = (scDesc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0;

        // sc1 is ALREADY wrapped by Streamline via m_UpgradedFactory — do NOT call slUpgradeInterface a second time!
        hr = sc1.As(&m_SwapChain);
        if (FAILED(hr) || !m_SwapChain)
        {
            m_LastError = "SwapChain does not support IDXGISwapChain4";
            Shutdown();
            return false;
        }

        // Resolve DLSS-G, Reflex, and PCL functions
        void* fn = nullptr;
        if (m_slGetFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fn) == sl::Result::eOk)
            m_slDLSSGSetOptions = reinterpret_cast<PFun_slDLSSGSetOptions*>(fn);
        if (m_slGetFeatureFunction(sl::kFeatureDLSS_G, "slDLSSGGetState", fn) == sl::Result::eOk)
            m_slDLSSGGetState = reinterpret_cast<PFun_slDLSSGGetState*>(fn);
        if (m_slGetFeatureFunction(sl::kFeatureReflex, "slReflexSetOptions", fn) == sl::Result::eOk)
            m_slReflexSetOptions = reinterpret_cast<PFun_slReflexSetOptions*>(fn);
        if (m_slGetFeatureFunction(sl::kFeatureReflex, "slReflexSleep", fn) == sl::Result::eOk)
            m_slReflexSleep = reinterpret_cast<PFun_slReflexSleep*>(fn);
        if (m_slGetFeatureFunction(sl::kFeaturePCL, "slPCLSetOptions", fn) == sl::Result::eOk)
            m_slPCLSetOptions = reinterpret_cast<PFun_slPCLSetOptions*>(fn);
        if (m_slGetFeatureFunction(sl::kFeaturePCL, "slPCLSetMarker", fn) == sl::Result::eOk)
            m_slPCLSetMarker = reinterpret_cast<PFun_slPCLSetMarker*>(fn);

        if (!m_slDLSSGSetOptions || !m_slDLSSGGetState)
        {
            m_LastError = "Failed to obtain slDLSSGSetOptions/slDLSSGGetState from sl.dlss_g.dll";
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }

        if (m_slPCLSetOptions)
        {
            sl::PCLOptions pclOpts{};
            m_slPCLSetOptions(pclOpts);
        }

        // Query DLSS-G version and max multiplier (RTX 40 = 2x, RTX 50 = up to 4x+)
        if (m_slGetFeatureVersion)
        {
            sl::FeatureVersion fv{};
            if (m_slGetFeatureVersion(sl::kFeatureDLSS_G, fv) == sl::Result::eOk)
            {
                char ver[64];
                snprintf(ver, sizeof(ver), "DLSS-G %u.%u.%u", fv.versionNGX.major, fv.versionNGX.minor, fv.versionNGX.build);
                m_VersionStr = ver;
            }
        }

        sl::DLSSGState initState{};
        sl::ViewportHandle vp(0u);
        if (m_slDLSSGGetState(vp, initState, nullptr) == sl::Result::eOk)
        {
            if (initState.numFramesToGenerateMax >= 1)
                m_MaxMultiplier = static_cast<int32_t>(std::min<uint32_t>(initState.numFramesToGenerateMax + 1u, 4u));
            m_DynamicMfgSupported = (initState.bIsDynamicMFGSupported == sl::Boolean::eTrue);
        }

        m_Width       = scDesc.Width;
        m_Height      = scDesc.Height;
        m_Format      = scDesc.Format;
        m_BufferCount = scDesc.BufferCount;

        // Lightweight internal D3D12 fence used strictly during rare hard DLSS-G resurrection after Alt+Tab
        if (m_NativeDevice && SUCCEEDED(m_NativeDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_DrainFence))))
            m_DrainEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        LogInfo("FgBackendDlss initialized: %s (%ux%u, max=%dx, dynMFG=%d)",
            m_VersionStr.c_str(), m_Width, m_Height, m_MaxMultiplier, m_DynamicMfgSupported ? 1 : 0);
        return true;
    }

    bool FgBackendDlss::DrainQueue()
    {
        if (!m_Queue || !m_DrainFence || !m_DrainEvent)
            return false;
        if (m_DrainFence->GetCompletedValue() == UINT64_MAX)
            return false;
        const uint64_t target = ++m_DrainFenceVal;
        if (FAILED(m_Queue->Signal(m_DrainFence.Get(), target)))
            return false;
        uint64_t completed = m_DrainFence->GetCompletedValue();
        if (completed == UINT64_MAX)
            return false;
        if (completed < target)
        {
            if (FAILED(m_DrainFence->SetEventOnCompletion(target, m_DrainEvent)))
                return false;
            DWORD waitRes = WaitForSingleObject(m_DrainEvent, 2000);
            completed = m_DrainFence->GetCompletedValue();
            if (waitRes != WAIT_OBJECT_0 || completed == UINT64_MAX || completed < target)
            {
                LogWarn("FgBackendDlss::DrainQueue timed out or failed (wait=%lu, completed=%llu, target=%llu)",
                    waitRes, static_cast<unsigned long long>(completed), static_cast<unsigned long long>(target));
                return false;
            }
        }
        return true;
    }

    void FgBackendDlss::DisableDlssgForSkip(const sl::ViewportHandle& vp, bool retainResources)
    {
        if (m_LastFgEnabled.load(std::memory_order_relaxed) || !m_DlssgEverConfigured)
        {
            if (m_SlInitialized && m_slDLSSGSetOptions)
            {
                sl::DLSSGOptions off{};
                off.mode  = sl::DLSSGMode::eOff;
                off.flags = retainResources ? sl::DLSSGFlags::eRetainResourcesWhenOff : sl::DLSSGFlags{};
                m_slDLSSGSetOptions(vp, off);
            }
            m_LastFgEnabled.store(false, std::memory_order_relaxed);
            m_DlssgEverConfigured     = true;
            m_HasCachedOpts           = false;
            m_PrevHadExplicitUiTag    = false;
            m_PrevHadHudlessTag       = false;
            m_HostFramesSinceGetState = 0;
            m_SilentDropStreak        = 0;
        }
        m_PresentToken = nullptr;
    }

    void FgBackendDlss::AccumulateDlssgState(const sl::DLSSGState& state, uint32_t hostFramesSinceLastQuery, uint64_t currentPresentFrame)
    {
        if (state.numFramesToGenerateMax >= 1)
            m_MaxMultiplier = static_cast<int32_t>(std::min<uint32_t>(state.numFramesToGenerateMax + 1u, 4u));
        if (state.bIsDynamicMFGSupported == sl::Boolean::eTrue)
            m_DynamicMfgSupported = true;

        if (hostFramesSinceLastQuery > 0u)
        {
            if (state.numFramesActuallyPresented > hostFramesSinceLastQuery)
            {
                m_ActualGeneratedFrames.fetch_add(
                    static_cast<uint64_t>(state.numFramesActuallyPresented - hostFramesSinceLastQuery),
                    std::memory_order_relaxed);
            }
            // Only update live multiplier when window has enough host frames to avoid 1-frame config jitter
            if (hostFramesSinceLastQuery >= 15u)
            {
                const float measMult = std::clamp(
                    static_cast<float>(state.numFramesActuallyPresented) / static_cast<float>(hostFramesSinceLastQuery),
                    1.0f, 6.0f);
                m_MeasuredMultiplier.store(measMult, std::memory_order_relaxed);
                m_LastTelemetrySampleFrame.store(currentPresentFrame, std::memory_order_relaxed);
            }
        }
        m_HostFramesSinceGetState = 0;
    }

    void FgBackendDlss::HardResetDlssg(const char* reason)
    {
        sl::ViewportHandle vp(0u);
        if (m_SlInitialized && m_slDLSSGSetOptions)
        {
            // Explicitly transition Streamline to eOff WITHOUT retaining resources so internal swapchain clones,
            // RSYNC, and flip-metering state are torn down cleanly rather than no-oped on next eOn/eDynamic.
            sl::DLSSGOptions off{};
            off.mode = sl::DLSSGMode::eOff;
            m_slDLSSGSetOptions(vp, off);
            m_DlssgEverConfigured = true;
        }
        const bool drained = DrainQueue();
        if (drained && m_SlInitialized && m_slFreeResources)
        {
            sl::Result fr = m_slFreeResources(sl::kFeatureDLSS_G, vp);
            LogWarn("FgBackendDlss: HardResetDlssg(%s) -> slFreeResources returned %d", reason ? reason : "watchdog", (int)fr);
        }
        else if (!drained)
        {
            LogWarn("FgBackendDlss: HardResetDlssg(%s) skipped slFreeResources because D3D12 queue did not drain", reason ? reason : "watchdog");
        }
        m_LastFgEnabled.store(false, std::memory_order_relaxed);
        m_MeasuredMultiplier.store(0.0f, std::memory_order_relaxed);
        m_HasCachedOpts           = false;
        m_PrevHadExplicitUiTag    = false;
        m_PrevHadHudlessTag       = false;
        m_RequestedReflexMode     = -1;
        m_RequestedReflexLimitUs  = UINT32_MAX;
        m_AcceptedReflexLimitUs.store(0u, std::memory_order_relaxed);
        m_ReflexCapAccepted.store(false, std::memory_order_relaxed);
        m_ReflexRetryCooldown     = 0;
        m_ForceResetFrames        = 3;
        m_RearmCooldownFrames     = kPostFocusCooldown;
        m_HostFramesSinceGetState = 0;
        m_SilentDropStreak        = 0;
        m_PostFocusVerifyPending  = true;
        m_HasPrevWatchdogCam      = false;
        m_WindowCameraMoved       = false;
        m_LastConsumedFrameIndex  = 0;
        m_PresentToken            = nullptr;
        std::lock_guard<std::mutex> lock(m_TokenMutex);
        for (uint32_t i = 0; i < kTokenQueueSize; ++i)
            m_TokenQueue[i] = {};
        m_TokenHead  = 0;
        m_TokenCount = 0;
    }

    void FgBackendDlss::Shutdown()
    {
        if (m_DiagTokenMismatch || m_DiagSetConstantsFail || m_DiagSetTagFail || m_DiagSetOptionsFail || m_DiagReflexSetFail)
        {
            LogInfo("FgBackendDlss diagnostics summary: tokenMismatch=%llu setConstFail=%llu setTagFail=%llu setOptsFail=%llu reflexFail=%llu",
                static_cast<unsigned long long>(m_DiagTokenMismatch),
                static_cast<unsigned long long>(m_DiagSetConstantsFail),
                static_cast<unsigned long long>(m_DiagSetTagFail),
                static_cast<unsigned long long>(m_DiagSetOptionsFail),
                static_cast<unsigned long long>(m_DiagReflexSetFail));
        }
        DrainQueue();
        if (m_SlInitialized && m_slFreeResources)
        {
            sl::ViewportHandle vp(0u);
            m_slFreeResources(sl::kFeatureDLSS_G, vp);
        }
        m_DrainFence.Reset();
        if (m_DrainEvent)
        {
            CloseHandle(m_DrainEvent);
            m_DrainEvent = nullptr;
        }
        m_DrainFenceVal = 0;
        m_SwapChain.Reset();
        m_UpgradedFactory.Reset();
        m_Queue.Reset();
        m_NativeDevice.Reset();
        m_Device.Reset();
        m_HasTearingFlag        = false;
        m_HasWaitableObjectFlag = false;

        if (m_SlInitialized && m_slShutdown)
        {
            m_slShutdown();
            m_SlInitialized = false;
        }
        if (m_SlMod)
        {
            FreeLibrary(m_SlMod);
            m_SlMod = nullptr;
        }
        m_slDLSSGSetOptions       = nullptr;
        m_slDLSSGGetState         = nullptr;
        m_slReflexSetOptions      = nullptr;
        m_slReflexSleep           = nullptr;
        m_slPCLSetOptions         = nullptr;
        m_slPCLSetMarker          = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_TokenMutex);
            for (uint32_t i = 0; i < kTokenQueueSize; ++i)
                m_TokenQueue[i] = {};
            m_TokenHead  = 0;
            m_TokenCount = 0;
        }
        m_PresentToken            = nullptr;
        m_LastFgEnabled.store(false, std::memory_order_relaxed);
        m_DlssgEverConfigured     = false;
        m_HasCachedOpts           = false;
        m_DrsAutoDetected         = false;
        m_DrsLatchedOptWidth      = 0;
        m_DrsLatchedOptHeight     = 0;
        m_LastRenderWidth         = 0;
        m_LastRenderHeight        = 0;
        m_LastConsumedFrameIndex  = 0;
        m_PrevHadExplicitUiTag    = false;
        m_PrevHadHudlessTag       = false;
        m_RequestedReflexMode     = -1;
        m_RequestedReflexLimitUs  = UINT32_MAX;
        m_AcceptedReflexLimitUs.store(0u, std::memory_order_relaxed);
        m_ReflexCapAccepted.store(false, std::memory_order_relaxed);
        m_ReflexRetryCooldown     = 0;
        m_ForceResetFrames        = 0;
        m_RearmCooldownFrames     = 0;
        m_HostFramesSinceGetState = 0;
        m_SilentDropStreak        = 0;
        m_HardRecoveryAttempts    = 0;
        m_PostFocusVerifyPending  = false;
        m_HasPrevWatchdogCam      = false;
        m_WindowCameraMoved       = false;
        m_DiagTokenMismatch       = 0;
        m_DiagSetConstantsFail    = 0;
        m_DiagSetTagFail          = 0;
        m_DiagSetOptionsFail      = 0;
        m_DiagReflexSetFail       = 0;
        m_ActualGeneratedFrames.store(0, std::memory_order_relaxed);
        m_MeasuredMultiplier.store(0.0f, std::memory_order_relaxed);
        m_LastTelemetrySampleFrame.store(0, std::memory_order_relaxed);
    }

    void FgBackendDlss::OnMainThreadFrameStart(uint64_t frameIndex)
    {
        if (!m_SlInitialized || !m_slGetNewFrameToken)
            return;

        // slGetNewFrameToken & slReflexSleep are explicitly thread-safe per Streamline SDK headers.
        // CRITICAL: Invoke slReflexSleep OUTSIDE m_TokenMutex so Render Thread never blocks waiting
        // on a Main Thread Reflex sleep before submitting the previous frame's Present!
        sl::FrameToken* tok = nullptr;
        uint32_t idx32 = static_cast<uint32_t>(frameIndex & 0xFFFFFFFFu);
        if (m_slGetNewFrameToken(tok, &idx32) != sl::Result::eOk || !tok)
            return;

        if (m_slReflexSleep && m_LastFgEnabled.load(std::memory_order_relaxed))
            m_slReflexSleep(*tok);
        if (m_slPCLSetMarker)
            m_slPCLSetMarker(sl::PCLMarker::eSimulationStart, *tok);

        std::lock_guard<std::mutex> lock(m_TokenMutex);
        if (m_TokenCount >= kTokenQueueSize)
        {
            // Drop oldest unconsumed token if Main Thread ran ahead (e.g. loading screen / alt-tab)
            m_TokenHead = (m_TokenHead + 1u) % kTokenQueueSize;
            --m_TokenCount;
        }
        const uint32_t tail = (m_TokenHead + m_TokenCount) % kTokenQueueSize;
        m_TokenQueue[tail] = PendingFrameToken{ frameIndex, tok, false };
        ++m_TokenCount;
    }

    void FgBackendDlss::OnRenderSubmitPhase(int32_t phase)
    {
        if (!m_SlInitialized || !m_slPCLSetMarker || !m_LastFgEnabled.load(std::memory_order_relaxed))
            return;

        // Per NVIDIA Reflex SDK + sl.reflex Unity mode:
        // Main Thread marks ONLY eSimulationEnd when simulation finishes (beginCameraRendering).
        // eRenderSubmitStart / eRenderSubmitEnd are emitted on the actual D3D12 Render Thread
        // bracketing ExecuteCommandLists so Reflex tracks real GPU submission latency instead of
        // Main Thread command recording (~10-20ms earlier).
        if (phase != 0)
            return;

        sl::FrameToken* tok = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_TokenMutex);
            if (m_TokenCount > 0)
            {
                const uint32_t tail = (m_TokenHead + m_TokenCount - 1u) % kTokenQueueSize;
                PendingFrameToken& entry = m_TokenQueue[tail];
                if (entry.token && !entry.simEndMarked)
                {
                    tok = entry.token;
                    entry.simEndMarked = true;
                }
            }
        }

        if (tok)
            m_slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *tok);
    }

    void FgBackendDlss::PreResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat)
    {
        (void)newWidth;
        (void)newHeight;
        (void)newFormat;
        if (m_SlInitialized && m_slDLSSGSetOptions)
        {
            sl::ViewportHandle vp(0u);
            sl::DLSSGOptions off{};
            off.mode = sl::DLSSGMode::eOff;
            m_slDLSSGSetOptions(vp, off);
            m_LastFgEnabled.store(false, std::memory_order_relaxed);
            m_DlssgEverConfigured = true;
            m_HasCachedOpts       = false;
        }
        m_DrsAutoDetected         = false;
        m_DrsLatchedOptWidth      = 0;
        m_DrsLatchedOptHeight     = 0;
        m_LastRenderWidth         = 0;
        m_LastRenderHeight        = 0;
        m_LastConsumedFrameIndex  = 0;
        m_PrevHadExplicitUiTag    = false;
        m_PrevHadHudlessTag       = false;
        m_RequestedReflexMode     = -1;
        m_RequestedReflexLimitUs  = UINT32_MAX;
        m_AcceptedReflexLimitUs.store(0u, std::memory_order_relaxed);
        m_ReflexCapAccepted.store(false, std::memory_order_relaxed);
        m_ReflexRetryCooldown     = 0;
        m_ForceResetFrames        = 3;
        m_RearmCooldownFrames     = kPostResizeCooldown;
        m_HostFramesSinceGetState = 0;
        m_SilentDropStreak        = 0;
        m_PostFocusVerifyPending  = true;
        m_HasPrevWatchdogCam      = false;
        m_WindowCameraMoved       = false;
        m_PresentToken            = nullptr;
        std::lock_guard<std::mutex> lock(m_TokenMutex);
        for (uint32_t i = 0; i < kTokenQueueSize; ++i)
            m_TokenQueue[i] = {};
        m_TokenHead  = 0;
        m_TokenCount = 0;
    }

    void FgBackendDlss::PreFullscreenChange()
    {
        // Per sl.dlss_g: DLSS-G must be cleanly disabled before modifying window/fullscreen state to avoid
        // Present deadlocks or stale internal fullscreen state after Alt+Tab.
        if (m_SlInitialized && m_slDLSSGSetOptions)
        {
            sl::ViewportHandle vp(0u);
            sl::DLSSGOptions off{};
            off.mode  = sl::DLSSGMode::eOff;
            off.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
            m_slDLSSGSetOptions(vp, off);
            m_DlssgEverConfigured = true;
        }
        OnFocusOrModeReset();
    }

    void FgBackendDlss::OnFocusOrModeReset()
    {
        // CRITICAL: Always send an explicit DLSSGMode::eOff transition to Streamline on focus/mode reset!
        // When CS2 pauses synchronously on Alt+Tab before DoPresent runs unfocused, Streamline still holds
        // its old eOn/eDynamic options and would treat a direct re-send of identical options as a no-op,
        // leaving sl.dlss_g permanently stuck in "window not focused" / stale fullscreen passthrough.
        // Holding eOff for kPostFocusCooldown (~12) frames lets Windows DWM + Exclusive Fullscreen iFlip
        // settle completely before re-arming DLSS-G.
        if (m_SlInitialized && m_slDLSSGSetOptions && m_DlssgEverConfigured)
        {
            sl::ViewportHandle vp(0u);
            sl::DLSSGOptions off{};
            off.mode  = sl::DLSSGMode::eOff;
            off.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
            m_slDLSSGSetOptions(vp, off);
        }
        m_LastFgEnabled.store(false, std::memory_order_relaxed);
        m_HasCachedOpts           = false;
        m_PrevHadExplicitUiTag    = false;
        m_PrevHadHudlessTag       = false;
        m_LastConsumedFrameIndex  = 0;
        m_RequestedReflexMode     = -1;
        m_RequestedReflexLimitUs  = UINT32_MAX;
        m_AcceptedReflexLimitUs.store(0u, std::memory_order_relaxed);
        m_ReflexCapAccepted.store(false, std::memory_order_relaxed);
        m_ReflexRetryCooldown     = 0;
        m_ForceResetFrames        = 3;
        m_RearmCooldownFrames     = kPostFocusCooldown;
        m_HostFramesSinceGetState = 0;
        m_SilentDropStreak        = 0;
        m_HardRecoveryAttempts    = 0;
        m_PostFocusVerifyPending  = true;
        m_HasPrevWatchdogCam      = false;
        m_WindowCameraMoved       = false;
        m_PresentToken            = nullptr;
        std::lock_guard<std::mutex> lock(m_TokenMutex);
        for (uint32_t i = 0; i < kTokenQueueSize; ++i)
            m_TokenQueue[i] = {};
        m_TokenHead  = 0;
        m_TokenCount = 0;
    }

    bool FgBackendDlss::PostResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat)
    {
        m_Width  = newWidth;
        m_Height = newHeight;
        m_Format = StripSrgbFormat(newFormat);
        if (m_SwapChain)
        {
            DXGI_SWAP_CHAIN_DESC1 d{};
            if (SUCCEEDED(m_SwapChain->GetDesc1(&d)) && d.BufferCount >= 2u)
                m_BufferCount = d.BufferCount;
        }
        if (m_RearmCooldownFrames < kPostResizeCooldown)
            m_RearmCooldownFrames = kPostResizeCooldown;
        m_PostFocusVerifyPending = true;
        return true;
    }

    bool FgBackendDlss::PrepareFrame(const FgPresentFrameInputs& in, bool& outUsingExplicitUi)
    {
        outUsingExplicitUi = false;
        if (!m_SlInitialized || !m_slDLSSGSetOptions || !m_slGetNewFrameToken)
            return false;

        sl::ViewportHandle vp(0u);
        const bool wantFgRaw = in.config && in.config->enabled != 0
            && in.frameData != nullptr
            && in.depthTex && in.depthTex->d3d12Res
            && in.mvTex && in.mvTex->d3d12Res
            && in.frameData->renderWidth > 0 && in.frameData->renderHeight > 0;

        // During post-Alt+Tab / post-resize settle cooldown, present clean native frames with DLSSGMode::eOff
        // so Windows DWM, Exclusive Fullscreen iFlip, and RSYNC finish transitioning before DLSS-G re-arms.
        bool inCooldown = false;
        if (wantFgRaw && m_RearmCooldownFrames > 0)
        {
            --m_RearmCooldownFrames;
            inCooldown = true;
        }
        const bool wantFg = wantFgRaw && !inCooldown;

        // Compute effective Reflex mode + native driver frameLimitUs (pre-simulation pacing with 0% CPU spin!)
        sl::ReflexMode desiredReflex = sl::ReflexMode::eOff;
        uint32_t desiredLimitUs = 0u;
        if (wantFg)
        {
            desiredReflex = (in.config->reflexMode == FG_REFLEX_ON_BOOST)
                ? sl::ReflexMode::eLowLatencyWithBoost
                : sl::ReflexMode::eLowLatency;
            if (in.effectiveBaseFpsCap >= 10.0f)
                desiredLimitUs = static_cast<uint32_t>(std::lround(1000000.0 / static_cast<double>(in.effectiveBaseFpsCap)));
        }
        else if (in.config && in.config->enabled != 0)
        {
            if (in.config->reflexMode == FG_REFLEX_ON_BOOST)
                desiredReflex = sl::ReflexMode::eLowLatencyWithBoost;
            else if (in.config->reflexMode == FG_REFLEX_ON)
                desiredReflex = sl::ReflexMode::eLowLatency;
        }

        if (m_ReflexRetryCooldown > 0u)
            --m_ReflexRetryCooldown;

        const bool reflexDesiredChanged = (static_cast<int32_t>(desiredReflex) != m_RequestedReflexMode)
            || (desiredLimitUs != m_RequestedReflexLimitUs);
        const bool reflexCapNeedsRetry = (desiredLimitUs > 0u)
            && !m_ReflexCapAccepted.load(std::memory_order_relaxed)
            && (m_ReflexRetryCooldown == 0u);

        if (m_slReflexSetOptions && (reflexDesiredChanged || reflexCapNeedsRetry))
        {
            sl::ReflexOptions rOpts{};
            rOpts.mode         = desiredReflex;
            rOpts.frameLimitUs = desiredLimitUs;
            const sl::Result rr = m_slReflexSetOptions(rOpts);
            m_RequestedReflexMode    = static_cast<int32_t>(desiredReflex);
            m_RequestedReflexLimitUs = desiredLimitUs;
            if (rr == sl::Result::eOk)
            {
                m_AcceptedReflexLimitUs.store(desiredLimitUs, std::memory_order_relaxed);
                m_ReflexCapAccepted.store(desiredLimitUs > 0u, std::memory_order_relaxed);
                m_ReflexRetryCooldown = 0u;
            }
            else
            {
                ++m_DiagReflexSetFail;
                if (m_DiagReflexSetFail <= 5u || (m_DiagReflexSetFail % 60u) == 0u)
                {
                    LogWarn("FgBackendDlss: slReflexSetOptions failed (result=%d, mode=%d, limitUs=%u); falling back to host pacer",
                        (int)rr, static_cast<int>(desiredReflex), desiredLimitUs);
                }
                m_AcceptedReflexLimitUs.store(0u, std::memory_order_relaxed);
                m_ReflexCapAccepted.store(false, std::memory_order_relaxed);
                m_ReflexRetryCooldown = 30u;
            }
        }

        const bool wasFgEnabled = m_LastFgEnabled.load(std::memory_order_relaxed);

        // Zero-overhead fast return when FG is off and already transitioned off
        if (!wantFg)
        {
            if (wasFgEnabled || !m_DlssgEverConfigured)
            {
                const bool retainRes = (in.config && in.config->enabled != 0);
                DisableDlssgForSkip(vp, retainRes);
                m_LastConsumedFrameIndex = 0;
                std::lock_guard<std::mutex> lock(m_TokenMutex);
                for (uint32_t i = 0; i < kTokenQueueSize; ++i)
                    m_TokenQueue[i] = {};
                m_TokenHead  = 0;
                m_TokenCount = 0;
            }
            return false;
        }

        const FgFrameInput& fd = *in.frameData;

        // Track active 3D camera motion inside the current telemetry window so static fullscreen menus
        // (where Streamline legitimately pauses at 1x with status==eOk) never trigger false watchdog hard resets.
        if (m_HasPrevWatchdogCam)
        {
            const float dpx = fd.cameraPos[0] - m_PrevWatchdogPos[0];
            const float dpy = fd.cameraPos[1] - m_PrevWatchdogPos[1];
            const float dpz = fd.cameraPos[2] - m_PrevWatchdogPos[2];
            const float dfx = fd.cameraForward[0] - m_PrevWatchdogFwd[0];
            const float dfy = fd.cameraForward[1] - m_PrevWatchdogFwd[1];
            const float dfz = fd.cameraForward[2] - m_PrevWatchdogFwd[2];
            if ((dpx * dpx + dpy * dpy + dpz * dpz) > 1e-4f || (dfx * dfx + dfy * dfy + dfz * dfz) > 1e-5f)
                m_WindowCameraMoved = true;
        }
        std::memcpy(m_PrevWatchdogPos, fd.cameraPos, sizeof(m_PrevWatchdogPos));
        std::memcpy(m_PrevWatchdogFwd, fd.cameraForward, sizeof(m_PrevWatchdogFwd));
        m_HasPrevWatchdogCam = true;

        // Live Streamline telemetry & health watchdog (checked BEFORE tagging resources for this frame,
        // so HardResetDlssg can safely drain D3D12 + call slFreeResources without touching in-flight frame tags).
        if (m_HasCachedOpts && wasFgEnabled && m_slDLSSGGetState)
        {
            const uint32_t checkPeriod = m_PostFocusVerifyPending ? 60u : 90u;
            if (++m_HostFramesSinceGetState >= checkPeriod)
            {
                const uint32_t hostFrames = m_HostFramesSinceGetState;
                const bool camMoved = m_WindowCameraMoved;
                m_WindowCameraMoved = false;

                sl::DLSSGState health{};
                if (m_slDLSSGGetState(vp, health, nullptr) == sl::Result::eOk)
                {
                    AccumulateDlssgState(health, hostFrames, in.frameIndex);

                    const bool badStatus = (health.status != sl::DLSSGStatus::eOk);
                    // Streamline §6.5 (eEnableFullscreenMenuDetection) legitimately pauses generation at 1x with
                    // status==eOk whenever a fullscreen menu covers the screen. Therefore ONLY treat status==eOk + 1x
                    // as a silent-passthrough stall during post-focus/resize verification while the 3D camera is moving!
                    const bool expectMultiplier = (m_CachedOpts.mode == sl::DLSSGMode::eOn)
                        || (m_CachedOpts.mode == sl::DLSSGMode::eDynamic
                            && in.monitorRefreshHz >= 48.0f
                            && in.baseFps >= 10.0f
                            && in.baseFps < (in.monitorRefreshHz - 10.0f));
                    const bool silentPassthrough = m_PostFocusVerifyPending
                        && camMoved
                        && expectMultiplier
                        && (health.numFramesActuallyPresented <= hostFrames + 2u);

                    if (badStatus || silentPassthrough)
                    {
                        ++m_SilentDropStreak;
                        const uint32_t neededStreak = (badStatus && m_PostFocusVerifyPending) ? 1u : 2u;
                        if (m_SilentDropStreak >= neededStreak && m_HardRecoveryAttempts < kMaxHardRecoveries)
                        {
                            ++m_HardRecoveryAttempts;
                            LogWarn("FgBackendDlss: watchdog detected %s (status=0x%X, presented=%u / host=%u, mode=%u, baseFps=%.1f, hz=%.1f, camMoved=%d); hard-resetting DLSS-G (attempt %u/%u)",
                                badStatus ? "bad status" : "post-focus silent 1x passthrough",
                                (uint32_t)health.status, health.numFramesActuallyPresented, hostFrames,
                                (uint32_t)m_CachedOpts.mode, in.baseFps, in.monitorRefreshHz, camMoved ? 1 : 0,
                                m_HardRecoveryAttempts, kMaxHardRecoveries);
                            HardResetDlssg(badStatus ? "status!=eOk" : "silent-passthrough");
                            return false;
                        }
                    }
                    else
                    {
                        if (m_PostFocusVerifyPending && health.numFramesActuallyPresented > hostFrames + 2u)
                        {
                            m_PostFocusVerifyPending = false;
                            LogInfo("FgBackendDlss: post-focus recovery verified active (presented=%u / host=%u, mode=%u)",
                                health.numFramesActuallyPresented, hostFrames, (uint32_t)m_CachedOpts.mode);
                        }
                        m_SilentDropStreak     = 0;
                        m_HardRecoveryAttempts = 0;
                    }
                }
            }
        }

        // Strict 1:1 Main-Thread FrameToken pairing by fd.frameIndex:
        //   - Discard strictly older (< fd.frameIndex) unconsumed simulation ticks.
        //   - Consume exact match (== fd.frameIndex).
        //   - NEVER steal a FUTURE (> fd.frameIndex) token! Preserve the queue intact, explicitly pause DLSS-G
        //     (eOff) so previously armed state does not interpolate stale data, and latch reset for next valid frame.
        PendingFrameToken pending{};
        bool tokenMismatch = false;
        uint64_t mismatchRefId = 0;
        {
            std::lock_guard<std::mutex> lock(m_TokenMutex);
            if (fd.frameIndex != 0)
            {
                while (m_TokenCount > 0 && m_TokenQueue[m_TokenHead].frameIndex != 0
                    && m_TokenQueue[m_TokenHead].frameIndex < fd.frameIndex)
                {
                    m_TokenQueue[m_TokenHead] = {};
                    m_TokenHead = (m_TokenHead + 1u) % kTokenQueueSize;
                    --m_TokenCount;
                }
                if (m_TokenCount > 0 && m_TokenQueue[m_TokenHead].frameIndex == fd.frameIndex)
                {
                    pending = m_TokenQueue[m_TokenHead];
                    m_TokenQueue[m_TokenHead] = {};
                    m_TokenHead = (m_TokenHead + 1u) % kTokenQueueSize;
                    --m_TokenCount;
                }
                else if (m_TokenCount > 0 && m_TokenQueue[m_TokenHead].frameIndex > fd.frameIndex)
                {
                    tokenMismatch = true;
                    mismatchRefId = m_TokenQueue[m_TokenHead].frameIndex;
                }
                else if (m_LastConsumedFrameIndex != 0 && fd.frameIndex <= m_LastConsumedFrameIndex)
                {
                    tokenMismatch = true;
                    mismatchRefId = m_LastConsumedFrameIndex;
                }
            }
            else if (m_TokenCount > 0)
            {
                pending = m_TokenQueue[m_TokenHead];
                m_TokenQueue[m_TokenHead] = {};
                m_TokenHead = (m_TokenHead + 1u) % kTokenQueueSize;
                --m_TokenCount;
            }
        }

        if (tokenMismatch)
        {
            ++m_DiagTokenMismatch;
            if (m_DiagTokenMismatch <= 10u || (m_DiagTokenMismatch % 120u) == 0u)
            {
                LogWarn("FgBackendDlss: skipped frame on token mismatch (captureId=%llu, queueHead/lastId=%llu, presentIdx=%llu, total=%llu)",
                    static_cast<unsigned long long>(fd.frameIndex),
                    static_cast<unsigned long long>(mismatchRefId),
                    static_cast<unsigned long long>(in.frameIndex),
                    static_cast<unsigned long long>(m_DiagTokenMismatch));
            }
            DisableDlssgForSkip(vp, true);
            m_ForceResetFrames = std::max(m_ForceResetFrames, 1u);
            return false;
        }

        sl::FrameToken* token = pending.token;
        if (!token)
        {
            uint32_t f = (fd.frameIndex != 0) ? static_cast<uint32_t>(fd.frameIndex & 0xFFFFFFFFu) : ++m_FrameCounter;
            if (m_slGetNewFrameToken(token, &f) != sl::Result::eOk || !token)
            {
                DisableDlssgForSkip(vp, true);
                m_ForceResetFrames = std::max(m_ForceResetFrames, 1u);
                return false;
            }
            pending.simEndMarked = false;
        }

        sl::Constants c{};
        std::memcpy(&c.cameraViewToClip, fd.viewToClip,     sizeof(c.cameraViewToClip));
        std::memcpy(&c.clipToCameraView, fd.clipToView,     sizeof(c.clipToCameraView));
        std::memcpy(&c.clipToPrevClip,   fd.clipToPrevClip, sizeof(c.clipToPrevClip));
        std::memcpy(&c.prevClipToClip,   fd.prevClipToClip, sizeof(c.prevClipToClip));

        c.jitterOffset            = { -fd.jitterX, fd.jitterY };
        c.mvecScale               = { -1.0f, (in.config->flipMotionVectorY != 0) ? -1.0f : 1.0f };
        c.cameraPinholeOffset     = { 0.0f, 0.0f };
        c.cameraPos               = { fd.cameraPos[0],     fd.cameraPos[1],     fd.cameraPos[2] };
        c.cameraUp                = { fd.cameraUp[0],      fd.cameraUp[1],      fd.cameraUp[2] };
        c.cameraRight             = { fd.cameraRight[0],   fd.cameraRight[1],   fd.cameraRight[2] };
        c.cameraFwd               = { fd.cameraForward[0], fd.cameraForward[1], fd.cameraForward[2] };
        c.cameraNear              = fd.cameraNear;
        c.cameraFar               = fd.cameraFar;
        c.cameraFOV               = (fd.cameraFovYRad > 0.01f) ? fd.cameraFovYRad : 1.04719755f;
        c.cameraAspectRatio       = (fd.cameraAspect > 0.1f) ? fd.cameraAspect : (static_cast<float>(m_Width) / std::max(1u, m_Height));
        c.depthInverted           = (fd.depthInverted != 0) ? sl::Boolean::eTrue : sl::Boolean::eFalse;
        c.cameraMotionIncluded    = sl::Boolean::eTrue;
        c.motionVectors3D         = sl::Boolean::eFalse;
        c.reset                   = (fd.resetHistory != 0 || !wasFgEnabled || m_ForceResetFrames > 0) ? sl::Boolean::eTrue : sl::Boolean::eFalse;
        c.orthographicProjection  = sl::Boolean::eFalse;
        c.motionVectorsDilated    = sl::Boolean::eFalse;
        c.motionVectorsJittered   = sl::Boolean::eFalse;
        // Keep Streamline's official 40.0f linear-depth separation threshold (sl_consts.h: lin_depth = 1/depth ~= z/near).
        // Lowering it to 6-25 caused continuous sloped roads, hillsides, roofs, and tall buildings at aerial distance
        // (z=300-1500m, lin_depth=600-3000) to falsely trigger object-boundary splits and localized regional twitching.
        c.minRelativeLinearDepthObjectSeparation = 40.0f;

        if (m_slSetConstants)
        {
            const sl::Result srConst = m_slSetConstants(c, *token, vp);
            if (srConst != sl::Result::eOk)
            {
                ++m_DiagSetConstantsFail;
                if (m_DiagSetConstantsFail <= 5u || (m_DiagSetConstantsFail % 120u) == 0u)
                {
                    LogWarn("FgBackendDlss: slSetConstants failed (result=%d, captureId=%llu, presentIdx=%llu)",
                        (int)srConst, static_cast<unsigned long long>(fd.frameIndex), static_cast<unsigned long long>(in.frameIndex));
                }
                DisableDlssgForSkip(vp, true);
                m_ForceResetFrames = std::max(m_ForceResetFrames, 1u);
                return false;
            }
        }

        // Coalesce all input resource transitions into a single D3D12 ResourceBarrier() call
        BarrierBatch<4> inputBarriers;
        inputBarriers.Add(in.depthTex->d3d12Res.Get(), in.depthTex->d3d12State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        inputBarriers.Add(in.mvTex->d3d12Res.Get(),    in.mvTex->d3d12State,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        sl::Resource depthRes(sl::ResourceType::eTex2d, in.depthTex->d3d12Res.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        sl::Resource mvRes(sl::ResourceType::eTex2d, in.mvTex->d3d12Res.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));

        sl::Extent renderExt{ 0, 0, fd.renderWidth, fd.renderHeight };
        sl::Extent displayExt{ 0, 0, m_Width, m_Height };

        sl::Resource hudlessRes(sl::ResourceType::eTex2d, nullptr, 0);
        sl::Resource uiRes(sl::ResourceType::eTex2d, nullptr, 0);

        sl::ResourceTag tags[6]{};
        uint32_t tagCount = 0;
        tags[tagCount++] = sl::ResourceTag(&depthRes, sl::kBufferTypeDepth,         sl::ResourceLifecycle::eValidUntilPresent, &renderExt);
        tags[tagCount++] = sl::ResourceTag(&mvRes,    sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &renderExt);

        const FgHudMode hudMode = static_cast<FgHudMode>(in.config->hudMode);
        bool useUiRecomp = false;
        bool hasHudlessTag = false;
        bool hasUiTag = false;

        if (hudMode != FG_HUD_NONE && in.hudlessTex && in.hudlessTex->d3d12Res)
        {
            inputBarriers.Add(in.hudlessTex->d3d12Res.Get(), in.hudlessTex->d3d12State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            hudlessRes = sl::Resource(sl::ResourceType::eTex2d, in.hudlessTex->d3d12Res.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            tags[tagCount++] = sl::ResourceTag(&hudlessRes, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &displayExt);
            hasHudlessTag = true;
        }
        else if (m_PrevHadHudlessTag)
        {
            tags[tagCount++] = sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent);
        }

        if (hudMode == FG_HUD_EXPLICIT_UI && in.uiTex && in.uiTex->d3d12Res)
        {
            inputBarriers.Add(in.uiTex->d3d12Res.Get(), in.uiTex->d3d12State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            uiRes = sl::Resource(sl::ResourceType::eTex2d, in.uiTex->d3d12Res.Get(), static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            tags[tagCount++] = sl::ResourceTag(&uiRes, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent, &displayExt);
            useUiRecomp = true;
            hasUiTag = true;
            // Per NVIDIA Streamline DLSS-G Programming Guide §5.1:
            // Unlike AMD FFX's swapchain UI composition, DLSS-G ALWAYS requires the SwapChain backbuffer (Color)
            // to contain the FINAL COMPOSITED image (3D + HUD). HUDLessColor + UIColorAndAlpha are auxiliary inputs
            // for UI recomposition on interpolated frames; NEVER suppress Unity's UI Blit on NVIDIA DLSS-G!
            outUsingExplicitUi = false;
        }
        else if (m_PrevHadExplicitUiTag)
        {
            // Explicitly clear optional UI tag when UI is absent or mode switched away so Streamline never composites stale UI
            tags[tagCount++] = sl::ResourceTag(nullptr, sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent);
        }

        inputBarriers.Flush(in.cmdList);
        if (m_slSetTagForFrame)
        {
            const sl::Result srTag = m_slSetTagForFrame(*token, vp, tags, tagCount, in.cmdList);
            if (srTag != sl::Result::eOk)
            {
                ++m_DiagSetTagFail;
                if (m_DiagSetTagFail <= 5u || (m_DiagSetTagFail % 120u) == 0u)
                {
                    LogWarn("FgBackendDlss: slSetTagForFrame failed (result=%d, tagCount=%u, captureId=%llu)",
                        (int)srTag, tagCount, static_cast<unsigned long long>(fd.frameIndex));
                }
                DisableDlssgForSkip(vp, true);
                m_ForceResetFrames = std::max(m_ForceResetFrames, 1u);
                return false;
            }
        }

        // Separate physical allocated dimensions from per-frame active render rect (Streamline DLSS-G §10 DRS contract):
        // Fixed-ratio upscaling keeps eDynamicResolutionEnabled OFF; genuine DRS sets eDynamicResolutionEnabled with
        // stable physical resource bounds + optimal target while updating depth/MV extents per frame via ResourceTag.
        const uint32_t allocDepthW = (in.depthTex && in.depthTex->width > 0u) ? in.depthTex->width : fd.renderWidth;
        const uint32_t allocDepthH = (in.depthTex && in.depthTex->height > 0u) ? in.depthTex->height : fd.renderHeight;
        if (m_LastRenderWidth > 0u
            && (fd.renderWidth != m_LastRenderWidth || fd.renderHeight != m_LastRenderHeight)
            && m_HasCachedOpts && m_CachedOpts.colorWidth == m_Width && m_CachedOpts.colorHeight == m_Height)
        {
            m_DrsAutoDetected = true;
        }
        m_LastRenderWidth  = fd.renderWidth;
        m_LastRenderHeight = fd.renderHeight;

        const bool drsEnabled = in.dynamicResolutionActive || m_DrsAutoDetected;
        uint32_t drsOptW = 0u;
        uint32_t drsOptH = 0u;
        if (drsEnabled)
        {
            if (in.drsOptimalWidth > 0u && in.drsOptimalHeight > 0u)
            {
                drsOptW = std::min(in.drsOptimalWidth, allocDepthW);
                drsOptH = std::min(in.drsOptimalHeight, allocDepthH);
            }
            else
            {
                if (m_DrsLatchedOptWidth == 0u || m_DrsLatchedOptWidth > allocDepthW || m_DrsLatchedOptHeight > allocDepthH)
                {
                    m_DrsLatchedOptWidth  = allocDepthW;
                    m_DrsLatchedOptHeight = allocDepthH;
                }
                drsOptW = m_DrsLatchedOptWidth;
                drsOptH = m_DrsLatchedOptHeight;
            }
        }

        int32_t clampedMult = std::clamp(in.config->dlssgMultiplier, 2, m_MaxMultiplier);
        sl::DLSSGMode slMode = sl::DLSSGMode::eOn;
        float dynTargetFps = 0.0f;
        if (in.config->dlssgDynamicMode == FG_DLSSG_MODE_AUTO)
        {
            slMode = sl::DLSSGMode::eAuto;
        }
        else if (in.config->dlssgDynamicMode == FG_DLSSG_MODE_DYNAMIC && m_DynamicMfgSupported)
        {
            slMode = sl::DLSSGMode::eDynamic;
            dynTargetFps = (in.monitorRefreshHz >= 60.0f) ? std::max(60.0f, in.monitorRefreshHz - 3.0f) : 0.0f;
        }

        CachedDlssgOpts curOpts{};
        curOpts.mode             = slMode;
        curOpts.numFramesToGen   = static_cast<uint32_t>(clampedMult - 1);
        curOpts.drsEnabled       = drsEnabled;
        curOpts.dynamicResWidth  = drsOptW;
        curOpts.dynamicResHeight = drsOptH;
        curOpts.mvecDepthWidth   = allocDepthW;
        curOpts.mvecDepthHeight  = allocDepthH;
        curOpts.colorWidth       = m_Width;
        curOpts.colorHeight      = m_Height;
        curOpts.colorFmt         = static_cast<uint32_t>(m_Format);
        curOpts.hudLessFmt       = (hudlessRes.native != nullptr) ? static_cast<uint32_t>(m_Format) : 0u;
        curOpts.uiFmt            = (uiRes.native != nullptr) ? static_cast<uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM) : 0u;
        curOpts.useUiRecomp      = useUiRecomp;
        curOpts.dynamicTargetFps = dynTargetFps;

        // Per Streamline DLSS-G Programming Guide: only invoke slDLSSGSetOptions and slDLSSGGetState(&opts)
        // when structural options, physical allocation bounds, output resolution, or HUD state actually change.
        if (!m_HasCachedOpts || !wasFgEnabled || !curOpts.Equals(m_CachedOpts))
        {
            sl::DLSSGOptions opts{};
            opts.mode                             = curOpts.mode;
            opts.numFramesToGenerate              = curOpts.numFramesToGen;
            opts.flags                            = sl::DLSSGFlags::eRetainResourcesWhenOff
                                                  | sl::DLSSGFlags::eEnableFullscreenMenuDetection
                                                  | (curOpts.drsEnabled ? sl::DLSSGFlags::eDynamicResolutionEnabled : sl::DLSSGFlags{});
            opts.dynamicResWidth                  = curOpts.dynamicResWidth;
            opts.dynamicResHeight                 = curOpts.dynamicResHeight;
            opts.numBackBuffers                   = m_BufferCount;
            opts.mvecDepthWidth                   = curOpts.mvecDepthWidth;
            opts.mvecDepthHeight                  = curOpts.mvecDepthHeight;
            opts.colorWidth                       = curOpts.colorWidth;
            opts.colorHeight                      = curOpts.colorHeight;
            opts.colorBufferFormat                = curOpts.colorFmt;
            opts.mvecBufferFormat                 = static_cast<uint32_t>(DXGI_FORMAT_R16G16_FLOAT);
            opts.depthBufferFormat                = static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT);
            opts.hudLessBufferFormat              = curOpts.hudLessFmt;
            opts.uiBufferFormat                   = curOpts.uiFmt;
            opts.onErrorCallback                  = &FgBackendDlss::SlApiErrorCallback;
            opts.enableUserInterfaceRecomposition = curOpts.useUiRecomp ? sl::Boolean::eTrue : sl::Boolean::eFalse;
            opts.dynamicTargetFrameRate           = curOpts.dynamicTargetFps;

            sl::Result sr = m_slDLSSGSetOptions(vp, opts);
            if (sr != sl::Result::eOk)
            {
                ++m_DiagSetOptionsFail;
                if (m_DiagSetOptionsFail <= 5u || (m_DiagSetOptionsFail % 120u) == 0u)
                    LogWarn("FgBackendDlss: slDLSSGSetOptions failed (result=%d)", (int)sr);
                DisableDlssgForSkip(vp, true);
                m_ForceResetFrames = std::max(m_ForceResetFrames, 1u);
                return false;
            }

            m_CachedOpts    = curOpts;
            m_HasCachedOpts = true;

            if (m_slDLSSGGetState)
            {
                sl::DLSSGState st{};
                if (m_slDLSSGGetState(vp, st, &opts) == sl::Result::eOk)
                {
                    // Fold config-time GetState presented counts into the SAME unified telemetry accumulator
                    // so configuration changes NEVER discard numFramesActuallyPresented!
                    AccumulateDlssgState(st, m_HostFramesSinceGetState, in.frameIndex);
                    if (st.status != sl::DLSSGStatus::eOk)
                    {
                        static uint32_t s_LastBadStatus = 0;
                        if (static_cast<uint32_t>(st.status) != s_LastBadStatus)
                        {
                            s_LastBadStatus = static_cast<uint32_t>(st.status);
                            LogWarn("FgBackendDlss: DLSSGState.status=0x%X", s_LastBadStatus);
                        }
                    }
                }
            }
        }

        // Only commit reset decrement, frame tracking, and Render-Thread PCL markers AFTER all SDK calls succeeded!
        if (m_ForceResetFrames > 0u)
            --m_ForceResetFrames;
        if (fd.frameIndex != 0)
            m_LastConsumedFrameIndex = fd.frameIndex;
        m_PrevHadExplicitUiTag = hasUiTag;
        m_PrevHadHudlessTag    = hasHudlessTag;

        if (m_slPCLSetMarker)
        {
            if (!pending.simEndMarked)
                m_slPCLSetMarker(sl::PCLMarker::eSimulationEnd, *token);
            m_slPCLSetMarker(sl::PCLMarker::eRenderSubmitStart, *token);
        }

        m_PresentToken        = token;
        m_LastFgEnabled.store(true, std::memory_order_relaxed);
        m_DlssgEverConfigured = true;
        return true;
    }

    HRESULT FgBackendDlss::Present(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams)
    {
        if (!m_SwapChain)
            return E_FAIL;

        sl::FrameToken* ptok = m_PresentToken;
        m_PresentToken = nullptr;
        if (ptok && m_slPCLSetMarker)
        {
            // Close the Render Thread render-submit window right AFTER ExecuteCommandLists and BEFORE Present
            m_slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *ptok);
            m_slPCLSetMarker(sl::PCLMarker::ePresentStart, *ptok);
        }

        // Streamline intercepts Present on the upgraded IDXGISwapChain4 directly
        HRESULT hr = presentParams
            ? m_SwapChain->Present1(syncInterval, flags, presentParams)
            : m_SwapChain->Present(syncInterval, flags);

        if (ptok && m_slPCLSetMarker)
            m_slPCLSetMarker(sl::PCLMarker::ePresentEnd, *ptok);
        return hr;
    }
}
