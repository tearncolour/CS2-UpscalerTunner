#include "FgBackendFsr.h"
#include "FgLog.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace utfg
{
    void FgBackendFsr::FfxMessageCallback(uint32_t type, const wchar_t* message)
    {
        if (!message) return;
        char utf8[512];
        int n = WideCharToMultiByte(CP_UTF8, 0, message, -1, utf8, sizeof(utf8), nullptr, nullptr);
        if (n <= 0) return;
        if (type == FFX_API_MESSAGE_TYPE_ERROR)
            LogError("[FFX] %s", utf8);
        else
            LogWarn("[FFX] %s", utf8);
    }

    bool FgBackendFsr::LoadFfxLoader(const std::wstring& fgDir)
    {
        std::wstring loaderPath = fgDir + L"\\amd_fidelityfx_loader_dx12.dll";
        m_LoaderMod = LoadLibraryExW(
            loaderPath.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!m_LoaderMod)
        {
            DWORD err = ::GetLastError();
            char buf[160];
            snprintf(buf, sizeof(buf), "Failed to load amd_fidelityfx_loader_dx12.dll (err=%lu)", err);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            return false;
        }

        m_FfxCreate    = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(m_LoaderMod, "ffxCreateContext"));
        m_FfxDestroy   = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(m_LoaderMod, "ffxDestroyContext"));
        m_FfxConfigure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(m_LoaderMod, "ffxConfigure"));
        m_FfxQuery     = reinterpret_cast<PfnFfxQuery>(GetProcAddress(m_LoaderMod, "ffxQuery"));
        m_FfxDispatch  = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(m_LoaderMod, "ffxDispatch"));

        if (!m_FfxCreate || !m_FfxDestroy || !m_FfxConfigure || !m_FfxQuery || !m_FfxDispatch)
        {
            m_LastError = "amd_fidelityfx_loader_dx12.dll missing required ffx* exports";
            LogError("%s", m_LastError.c_str());
            FreeLibrary(m_LoaderMod);
            m_LoaderMod = nullptr;
            return false;
        }
        return true;
    }

    bool FgBackendFsr::Initialize(const FgBackendInitParams& params)
    {
        Shutdown();
        m_LastError.clear();

        if (!params.hwnd || !params.adapter || !params.realFactory)
        {
            m_LastError = "Invalid init params for FSR backend";
            return false;
        }

        if (!LoadFfxLoader(params.fgDir))
            return false;

        HRESULT hr = D3D12CreateDevice(params.adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_Device));
        if (FAILED(hr))
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "D3D12CreateDevice failed (hr=0x%08X)", (uint32_t)hr);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }

        D3D12_COMMAND_QUEUE_DESC qDesc{};
        qDesc.Type     = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qDesc.Flags    = D3D12_COMMAND_QUEUE_FLAG_NONE;
        qDesc.NodeMask = 0;
        hr = m_Device->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&m_Queue));
        if (FAILED(hr))
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "CreateCommandQueue failed (hr=0x%08X)", (uint32_t)hr);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 scDesc = params.swapChainDesc1;
        scDesc.Format           = StripSrgbFormat(scDesc.Format);
        scDesc.SampleDesc.Count = 1;
        scDesc.SampleDesc.Quality = 0;
        scDesc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount      = std::max<UINT>(scDesc.BufferCount, 3u);
        scDesc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        // Strip DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT when creating AMD FFX's internal DX12 swapchain:
        // Unity 2022.3 D3D11 double-waits/decrements the waitable semaphore whenever QualitySettings.maxQueuedFrames
        // decreases (e.g. 2 -> 1), which deadlocks AMD FFX's FrameInterpolationSwapChain internal pacing semaphore.
        scDesc.Flags            &= ~(DXGI_SWAP_CHAIN_FLAG_NONPREROTATED
                                   | DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE
                                   | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
        const bool wantTearing = params.allowTearing && (!params.hasFullscreenDesc || params.fullscreenDesc.Windowed != FALSE);
        if (wantTearing)
            scDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        else
            scDesc.Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        m_HasTearingFlag = (scDesc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0;

        DXGI_SWAP_CHAIN_FULLSCREEN_DESC fsDesc = params.fullscreenDesc;
        if (!params.hasFullscreenDesc)
        {
            fsDesc.Windowed = TRUE;
        }

        IDXGISwapChain4* rawFfxSc = nullptr;

        ffxCreateContextDescFrameGenerationSwapChainVersionDX12 scVer{};
        scVer.header.type  = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
        scVer.header.pNext = nullptr;
        scVer.version      = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;

        ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 scCreate{};
        scCreate.header.type    = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
        scCreate.header.pNext   = &scVer.header;
        scCreate.swapchain      = &rawFfxSc;
        scCreate.hwnd           = params.hwnd;
        scCreate.desc           = &scDesc;
        scCreate.fullscreenDesc = params.hasFullscreenDesc ? &fsDesc : nullptr;
        scCreate.dxgiFactory    = params.realFactory;
        scCreate.gameQueue      = m_Queue.Get();

        ffxReturnCode_t rc = m_FfxCreate(&m_SwapChainCtx, &scCreate.header, nullptr);
        if (rc != FFX_API_RETURN_OK || !rawFfxSc)
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "ffxCreateContext(SwapChainForHwndDX12) failed (rc=%u)", rc);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            Shutdown();
            return false;
        }
        m_SwapChain.Attach(rawFfxSc);

        m_Width                     = scDesc.Width;
        m_Height                    = scDesc.Height;
        m_Format                    = scDesc.Format;
        m_AllowAsync                = params.allowAsyncCompute;
        m_LastReset                 = true;
        m_HadContextBeforeResize    = false;
        m_ContextCreateFailCooldown = 0;
        ApplyFramePacingTuning(FG_PACING_CS2_ANTI_STALL);

        if (params.initiallyEnabled)
        {
            if (!CreateFrameGenContext(m_Width, m_Height, m_Format, m_AllowAsync))
            {
                Shutdown();
                return false;
            }
            LogInfo("FgBackendFsr initialized successfully: %s (%ux%u fmt=%d async=%d)",
                m_VersionStr.c_str(), m_Width, m_Height, (int)m_Format, m_AllowAsync ? 1 : 0);
        }
        else
        {
            // Deferred FFX FG context allocation: when launched with Enabled=0 (passthrough / standby),
            // verify the FFX provider version without allocating 4K optical-flow / interpolation VRAM.
            if (!QueryAvailableProviderVersion())
            {
                m_LastError = "No AMD FidelityFX FrameGeneration DX12 provider available";
                LogError("%s", m_LastError.c_str());
                Shutdown();
                return false;
            }
            LogInfo("FgBackendFsr initialized in zero-VRAM standby (FG context deferred until enabled): %s (%ux%u fmt=%d async=%d)",
                m_VersionStr.c_str(), m_Width, m_Height, (int)m_Format, m_AllowAsync ? 1 : 0);
        }
        return true;
    }

    bool FgBackendFsr::QueryAvailableProviderVersion()
    {
        if (!m_Device || !m_FfxQuery)
            return false;

        uint64_t count = 0;
        ffxQueryDescGetVersions vq{};
        vq.header.type    = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        vq.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        vq.device         = m_Device.Get();
        vq.outputCount    = &count;
        ffxReturnCode_t rc = m_FfxQuery(nullptr, &vq.header);
        if (rc != FFX_API_RETURN_OK || count == 0)
            return false;

        constexpr uint64_t kMaxVers = 8;
        uint64_t queryCount = std::min<uint64_t>(count, kMaxVers);
        uint64_t ids[kMaxVers]{};
        const char* names[kMaxVers]{};
        vq.outputCount  = &queryCount;
        vq.versionIds   = ids;
        vq.versionNames = names;
        rc = m_FfxQuery(nullptr, &vq.header);
        if (rc == FFX_API_RETURN_OK && queryCount > 0 && names[0] && names[0][0] != '\0')
        {
            m_VersionStr = std::string("FSR FG ") + names[0];
        }
        else
        {
            m_VersionStr = "FSR FG (FFX 2.4)";
        }
        return true;
    }

    bool FgBackendFsr::CreateFrameGenContext(uint32_t width, uint32_t height, DXGI_FORMAT backBufferFormat, bool allowAsync)
    {
        DestroyFrameGenContext();
        if (!m_Device || !m_FfxCreate || width == 0 || height == 0)
            return false;

        DXGI_FORMAT cleanFmt = StripSrgbFormat(backBufferFormat);
        uint32_t ffxFmt = ffxApiGetSurfaceFormatDX12(cleanFmt);
        if (ffxFmt == FFX_API_SURFACE_FORMAT_UNKNOWN)
            ffxFmt = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;

        ffxCreateBackendDX12Desc backendDesc{};
        backendDesc.header.type  = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backendDesc.header.pNext = nullptr;
        backendDesc.device       = m_Device.Get();

        ffxCreateContextDescFrameGenerationVersion fgVer{};
        fgVer.header.type  = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
        fgVer.header.pNext = &backendDesc.header;
        fgVer.version      = FFX_FRAMEGENERATION_VERSION;

        ffxCreateContextDescFrameGenerationHudless hudlessDesc{};
        hudlessDesc.header.type             = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
        hudlessDesc.header.pNext            = &fgVer.header;
        hudlessDesc.hudlessBackBufferFormat = ffxFmt;

        ffxCreateContextDescFrameGeneration fgCreate{};
        fgCreate.header.type      = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
        fgCreate.header.pNext     = &hudlessDesc.header;
        fgCreate.flags            = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED;
        if (allowAsync)
            fgCreate.flags |= FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT;
        fgCreate.displaySize      = { width, height };
        fgCreate.maxRenderSize    = { width, height };
        fgCreate.backBufferFormat = ffxFmt;

        ffxReturnCode_t rc = m_FfxCreate(&m_FrameGenCtx, &fgCreate.header, nullptr);
        if (rc != FFX_API_RETURN_OK || !m_FrameGenCtx)
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "ffxCreateContext(FrameGeneration) failed (rc=%u)", rc);
            m_LastError = buf;
            LogError("%s", m_LastError.c_str());
            return false;
        }

        // Query provider version for live status display (e.g. "3.1.5" or "4.0.2")
        ffxQueryGetProviderVersion verQuery{};
        verQuery.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (m_FfxQuery(&m_FrameGenCtx, &verQuery.header) == FFX_API_RETURN_OK && verQuery.versionName)
        {
            m_VersionStr = std::string("FSR FG ") + verQuery.versionName;
        }
        else
        {
            m_VersionStr = "FSR FG (FFX 2.4)";
        }

        m_Width     = width;
        m_Height    = height;
        m_Format    = cleanFmt;
        m_LastReset = true;
        {
            std::lock_guard<std::mutex> lock(m_ResetMutex);
            ++m_ContextGen;
            for (uint32_t i = 0; i < kResetTableSize; ++i)
                m_PendingResets[i] = {};
        }
        return true;
    }

    bool FgBackendFsr::UnregisterUi()
    {
        if (!m_UiRegistered) return true;
        ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 ui{};
        ui.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12;
        const auto rc = m_FfxConfigure(&m_SwapChainCtx, &ui.header);
        if (rc != FFX_API_RETURN_OK)
        {
            if (m_PrepareErrors++ < 5) LogWarn("FSR UI unregister failed rc=%u", rc);
            return false;
        }
        m_UiRegistered = false;
        m_LastUiResPtr = nullptr;
        return true;
    }

    void FgBackendFsr::DisableGeneration(uint64_t fid)
    {
        m_LastReset = true;
        if (m_FfxFgActive && m_FrameGenCtx)
        {
            ffxConfigureDescFrameGeneration off{};
            off.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
            off.swapChain = m_SwapChain.Get();
            off.frameID = fid;
            off.frameGenerationEnabled = false;
            const auto rc = m_FfxConfigure(&m_FrameGenCtx, &off.header);
            if (rc == FFX_API_RETURN_OK) m_FfxFgActive = false;
            else if (m_PrepareErrors++ < 5) LogWarn("FSR disable failed rc=%u", rc);
        }
        UnregisterUi();
    }

    bool FgBackendFsr::AbortPrepare(const char* stage, ffxReturnCode_t rc)
    {
        if (m_PrepareErrors++ < 5) LogWarn("FSR %s failed rc=%u, rolling back", stage, rc);
        DisableGeneration(++m_FfxFrameId);
        return false;
    }

    void FgBackendFsr::DestroyFrameGenContext()
    {
        if (m_FrameGenCtx && m_FfxDestroy)
        {
            DisableGeneration(++m_FfxFrameId);
            m_FfxFgActive = false;
            WaitForFfxPresents();
            m_FfxDestroy(&m_FrameGenCtx, nullptr);
            m_FrameGenCtx = nullptr;
        }
        std::lock_guard<std::mutex> lock(m_ResetMutex);
        ++m_ContextGen;
        for (uint32_t i = 0; i < kResetTableSize; ++i)
            m_PendingResets[i] = {};
    }

    void FgBackendFsr::ApplyFramePacingTuning(int32_t pacingMode)
    {
        if (!m_SwapChainCtx || !m_FfxConfigure)
            return;
        if (pacingMode < 0 || pacingMode > 3)
            pacingMode = FG_PACING_CS2_ANTI_STALL;
        if (pacingMode == m_LastPacingMode)
            return;

        FfxApiSwapchainFramePacingTuning tuning{};
        switch (pacingMode)
        {
        case FG_PACING_BALANCED:
            tuning.safetyMarginInMs                = 0.10f;
            tuning.varianceFactor                  = 0.15f;
            tuning.allowHybridSpin                 = true;
            tuning.hybridSpinTime                  = 2;
            tuning.allowWaitForSingleObjectOnFence = true;
            break;
        case FG_PACING_LOW_VARIANCE:
            tuning.safetyMarginInMs                = 0.10f;
            tuning.varianceFactor                  = 0.10f;
            tuning.allowHybridSpin                 = false;
            tuning.hybridSpinTime                  = 2;
            tuning.allowWaitForSingleObjectOnFence = true;
            break;
        case FG_PACING_AMD_DEFAULT_SPIN:
            tuning.safetyMarginInMs                = 0.10f;
            tuning.varianceFactor                  = 0.10f;
            tuning.allowHybridSpin                 = false;
            tuning.hybridSpinTime                  = 2;
            tuning.allowWaitForSingleObjectOnFence = false;
            break;
        case FG_PACING_CS2_ANTI_STALL:
        default:
            tuning.safetyMarginInMs                = 0.05f;
            tuning.varianceFactor                  = 0.30f;
            tuning.allowHybridSpin                 = true;
            tuning.hybridSpinTime                  = 2;
            tuning.allowWaitForSingleObjectOnFence = true;
            break;
        }

        ffxConfigureDescFrameGenerationSwapChainKeyValueDX12 kv{};
        kv.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_KEYVALUE_DX12;
        kv.key         = FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING;
        kv.ptr         = &tuning;

        ffxReturnCode_t rc = m_FfxConfigure(&m_SwapChainCtx, &kv.header);
        if (rc == FFX_API_RETURN_OK)
        {
            m_LastPacingMode = pacingMode;
            LogInfo("FgBackendFsr: applied frame pacing mode=%d (margin=%.2fms, var=%.2f, hybridSpin=%d, waitFence=%d)",
                pacingMode, tuning.safetyMarginInMs, tuning.varianceFactor,
                tuning.allowHybridSpin ? 1 : 0, tuning.allowWaitForSingleObjectOnFence ? 1 : 0);
        }
        else
        {
            LogWarn("FgBackendFsr: FRAMEPACINGTUNING returned rc=%u", rc);
        }
    }

    void FgBackendFsr::WaitForFfxPresents()
    {
        if (m_SwapChainCtx && m_FfxDispatch)
        {
            ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 waitDesc{};
            waitDesc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12;
            m_FfxDispatch(&m_SwapChainCtx, &waitDesc.header);
        }
    }

    void FgBackendFsr::Shutdown()
    {
        DestroyFrameGenContext();

        UnregisterUi();

        if (m_SwapChainCtx && m_FfxDestroy)
        {
            WaitForFfxPresents();
            m_SwapChain.Reset();
            m_FfxDestroy(&m_SwapChainCtx, nullptr);
            m_SwapChainCtx = nullptr;
        }
        else
        {
            m_SwapChain.Reset();
        }

        m_Queue.Reset();
        m_Device.Reset();

        if (m_LoaderMod)
        {
            FreeLibrary(m_LoaderMod);
            m_LoaderMod = nullptr;
        }
        m_FfxCreate = nullptr;
        m_FfxDestroy = nullptr;
        m_FfxConfigure = nullptr;
        m_FfxQuery = nullptr;
        m_FfxDispatch = nullptr;
        m_LastPacingMode = -1;
        m_RearmCooldownFrames = 0;
        m_HadContextBeforeResize = false;
        m_ContextCreateFailCooldown = 0;
        m_UiRegistered = false;
        m_LastUiResPtr = nullptr;
        m_HasTearingFlag = false;
    }

    void FgBackendFsr::PreResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat)
    {
        (void)newWidth;
        (void)newHeight;
        (void)newFormat;
        m_HadContextBeforeResize = (m_FrameGenCtx != nullptr);
        UnregisterUi();
        DestroyFrameGenContext();
        WaitForFfxPresents();
    }

    bool FgBackendFsr::PostResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat)
    {
        m_Width                     = newWidth;
        m_Height                    = newHeight;
        m_Format                    = StripSrgbFormat(newFormat);
        m_LastReset                 = true;
        m_ContextCreateFailCooldown = 0;
        const bool recreateNow      = m_HadContextBeforeResize;
        m_HadContextBeforeResize    = false;
        if (!recreateNow)
            return true;
        return CreateFrameGenContext(m_Width, m_Height, m_Format, m_AllowAsync);
    }

    void FgBackendFsr::PreFullscreenChange()
    {
        DisableGeneration(++m_FfxFrameId);
        WaitForFfxPresents();
    }

    void FgBackendFsr::OnFocusOrModeReset()
    {
        DisableGeneration(++m_FfxFrameId);
        m_LastPacingMode      = -1;
        m_RearmCooldownFrames = 6;
        {
            std::lock_guard<std::mutex> lock(m_ResetMutex);
            ++m_ContextGen;
            for (uint32_t i = 0; i < kResetTableSize; ++i)
                m_PendingResets[i] = {};
        }
    }

    void FgBackendFsr::OnInactiveReleaseResources()
    {
        if (m_FrameGenCtx && !m_FfxFgActive)
        {
            DestroyFrameGenContext();
            LogInfo("FgBackendFsr: destroyed inactive FG context (%ux%u) to reclaim VRAM", m_Width, m_Height);
        }
    }

    ffxReturnCode_t FgBackendFsr::FrameGenDispatchCallback(ffxDispatchDescFrameGeneration* params, void* pUserCtx)
    {
        auto* self = static_cast<FgBackendFsr*>(pUserCtx);
        if (!self || !self->m_FrameGenCtx || !self->m_FfxDispatch || !params)
            return FFX_API_RETURN_ERROR_PARAMETER;

        // Per-frameID reset propagation: look up the reset flag stored by PrepareFrame for this exact
        // SDK frameID & context generation, and OR it with the SDK's incoming params->reset so we NEVER
        // clobber an SDK-initiated reset (e.g. frame 1 / resize / recovery) or lose a Prepare-side cut!
        bool requestedReset = false;
        {
            std::lock_guard<std::mutex> lock(self->m_ResetMutex);
            const uint32_t gen = self->m_ContextGen;
            for (uint32_t i = 0; i < kResetTableSize; ++i)
            {
                PendingResetEntry& e = self->m_PendingResets[i];
                if (e.valid && e.frameId == params->frameID && e.contextGen == gen)
                {
                    requestedReset = e.reset;
                    e.valid = false;
                    break;
                }
            }
        }

        params->reset                      = params->reset || requestedReset;
        params->backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
        params->minMaxLuminance[0]         = 0.0f;
        params->minMaxLuminance[1]         = 1000.0f;
        params->generationRect.left        = 0;
        params->generationRect.top         = 0;
        params->generationRect.width       = static_cast<int32_t>(self->m_Width);
        params->generationRect.height      = static_cast<int32_t>(self->m_Height);

        ffxReturnCode_t rc = self->m_FfxDispatch(&self->m_FrameGenCtx, &params->header);
        if (rc == FFX_API_RETURN_OK)
        {
            self->m_ActualGeneratedFrames.fetch_add(params->numGeneratedFrames, std::memory_order_relaxed);
        }
        else
        {
            self->m_DispatchFailed.store(true, std::memory_order_release);
            static std::atomic<unsigned> s_CbErr{0};
            if (s_CbErr.fetch_add(1, std::memory_order_relaxed) < 5)
                LogWarn("FgBackendFsr: ffxDispatch(FrameGeneration) returned rc=%u", rc);
        }
        return rc;
    }

    bool FgBackendFsr::PrepareFrame(const FgPresentFrameInputs& in, bool& outUsingExplicitUi)
    {
        outUsingExplicitUi = false;
        if (!m_SwapChain || !m_FfxConfigure || !m_FfxDispatch)
            return false;

        if (in.config)
            ApplyFramePacingTuning(in.config->pacingMode);

        // Recreate FG context if allowAsyncCompute setting changed at runtime (only when context already exists)
        const bool wantAsync = (in.config && in.config->allowAsyncCompute != 0);
        if (wantAsync != m_AllowAsync)
        {
            m_AllowAsync = wantAsync;
            if (m_FrameGenCtx)
            {
                CreateFrameGenContext(m_Width, m_Height, m_Format, m_AllowAsync);
                if (!m_FrameGenCtx) return false;
            }
        }

        // SDK callbacks may be asynchronous. Only mutate registration on the render thread.
        if (m_DispatchFailed.exchange(false, std::memory_order_acq_rel))
        {
            DisableGeneration(++m_FfxFrameId);
            return false;
        }
        const uint64_t fid = ++m_FfxFrameId;
        const bool canGenerateRaw = in.config && in.config->enabled != 0
            && in.frameData != nullptr
            && in.depthTex && in.depthTex->d3d12Res
            && in.mvTex && in.mvTex->d3d12Res
            && in.frameData->renderWidth > 0 && in.frameData->renderHeight > 0
            && m_Width >= 64 && m_Height >= 64;

        bool inCooldown = false;
        if (canGenerateRaw && m_RearmCooldownFrames > 0)
        {
            --m_RearmCooldownFrames;
            inCooldown = true;
        }
        const bool canGenerate = canGenerateRaw && !inCooldown;

        if (!canGenerate)
        {
            DisableGeneration(fid);
            return false;
        }

        // Lazy on-demand FFX FG context creation: allocate 4K optical-flow / FG VRAM only when FG actually engages
        if (!m_FrameGenCtx)
        {
            if (m_ContextCreateFailCooldown > 0)
            {
                --m_ContextCreateFailCooldown;
                return false;
            }
            if (!CreateFrameGenContext(m_Width, m_Height, m_Format, m_AllowAsync))
            {
                m_ContextCreateFailCooldown = 120;
                return false;
            }
            LogInfo("FgBackendFsr: created FG context on demand: %s (%ux%u fmt=%d async=%d)",
                m_VersionStr.c_str(), m_Width, m_Height, (int)m_Format, m_AllowAsync ? 1 : 0);
        }

        // Coalesce all input resource transitions into a single D3D12 ResourceBarrier() call
        BarrierBatch<4> inputBarriers;
        inputBarriers.Add(in.depthTex->d3d12Res.Get(), in.depthTex->d3d12State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        inputBarriers.Add(in.mvTex->d3d12Res.Get(),    in.mvTex->d3d12State,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        FfxApiResource hudlessRes{};
        const FgHudMode hudMode = static_cast<FgHudMode>(in.config->hudMode);

        if (hudMode == FG_HUD_EXPLICIT_UI && in.uiTex && in.uiTex->d3d12Res && m_SwapChainCtx)
        {
            inputBarriers.Add(in.uiTex->d3d12Res.Get(), in.uiTex->d3d12State, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            inputBarriers.Flush(in.cmdList);
            const bool wantPremul = (in.config->uiPremulAlpha != 0);
            if (!m_UiRegistered || m_LastUiResPtr != in.uiTex->d3d12Res.Get() || m_LastUiPremul != wantPremul)
            {
                ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 uiCfg{};
                uiCfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12;
                uiCfg.uiResource  = ffxApiGetResourceDX12(in.uiTex->d3d12Res.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
                uiCfg.flags       = FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_ENABLE_INTERNAL_UI_DOUBLE_BUFFERING
                                  | (wantPremul ? FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_USE_PREMUL_ALPHA : 0u);
                const auto registered = m_FfxConfigure(&m_SwapChainCtx, &uiCfg.header);
                if (registered != FFX_API_RETURN_OK)
                {
                    // The provider may still hold the previous texture.
                    m_UiRegistered = true;
                    return AbortPrepare("RegisterUi", registered);
                }
                m_UiRegistered = true;
                m_LastUiPremul = wantPremul;
                m_LastUiResPtr = in.uiTex->d3d12Res.Get();
            }

        }
        else
        {
            if (!UnregisterUi())
            {
                DisableGeneration(fid);
                return false;
            }
            if (hudMode == FG_HUD_HUDLESS_DIFF && in.hudlessTex && in.hudlessTex->d3d12Res)
            {
                inputBarriers.Add(in.hudlessTex->d3d12Res.Get(), in.hudlessTex->d3d12State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                hudlessRes = ffxApiGetResourceDX12(in.hudlessTex->d3d12Res.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
            }
            inputBarriers.Flush(in.cmdList);
        }

        uint32_t ffxFlags = 0;
        if (in.config->debugFlags & FG_DEBUG_TEAR_LINES)   ffxFlags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_TEAR_LINES;
        if (in.config->debugFlags & FG_DEBUG_RESET_IND)    ffxFlags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_RESET_INDICATORS;
        if (in.config->debugFlags & FG_DEBUG_VIEW)         ffxFlags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_VIEW;
        if (in.config->debugFlags & FG_DEBUG_PACING_LINES) ffxFlags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_PACING_LINES;

        ffxConfigureDescFrameGeneration cfg{};
        cfg.header.type                        = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        cfg.swapChain                          = m_SwapChain.Get();
        cfg.presentCallback                    = nullptr;
        cfg.presentCallbackUserContext         = nullptr;
        cfg.frameGenerationCallback            = &FgBackendFsr::FrameGenDispatchCallback;
        cfg.frameGenerationCallbackUserContext = this;
        cfg.frameGenerationEnabled             = true;
        cfg.allowAsyncWorkloads                = m_AllowAsync;
        cfg.HUDLessColor                       = hudlessRes;
        cfg.flags                              = ffxFlags;
        cfg.onlyPresentGenerated               = false;
        cfg.generationRect                     = { 0, 0, static_cast<int32_t>(m_Width), static_cast<int32_t>(m_Height) };
        cfg.frameID                            = fid;

        ffxReturnCode_t rc = m_FfxConfigure(&m_FrameGenCtx, &cfg.header);
        if (rc != FFX_API_RETURN_OK)
        {
            // Force an explicit off even if the provider applied only part of the config.
            m_FfxFgActive = true;
            return AbortPrepare("Configure", rc);
        }
        m_FfxFgActive = true;

        const FgFrameInput& fd = *in.frameData;
        const bool resetNow = (fd.resetHistory != 0) || m_LastReset;

        // Top-down motion vectors after our D3D11 normalizer flips Unity HDRP bottom-up buffers:
        // X unflipped -> -renderWidth; Y flipped -> +renderHeight (or -renderHeight if user toggles flipMotionVectorY).
        const float mvScaleX = -static_cast<float>(fd.renderWidth);
        const float mvScaleY = (in.config->flipMotionVectorY != 0)
            ? -static_cast<float>(fd.renderHeight)
            :  static_cast<float>(fd.renderHeight);

        ffxDispatchDescFrameGenerationPrepareV2 prep{};
        prep.header.type             = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        prep.frameID                 = fid;
        prep.flags                   = ffxFlags;
        prep.commandList             = in.cmdList;
        prep.renderSize              = { fd.renderWidth, fd.renderHeight };
        prep.jitterOffset            = { -fd.jitterX, fd.jitterY };
        prep.motionVectorScale       = { mvScaleX, mvScaleY };
        prep.frameTimeDelta          = std::clamp(fd.frameTimeDeltaMs, 0.5f, 250.0f);
        prep.reset                   = resetNow;
        // Reverse-Z: FFX expects cameraNear = far, cameraFar = near when DEPTH_INVERTED is enabled
        prep.cameraNear              = (fd.depthInverted != 0) ? fd.cameraFar  : fd.cameraNear;
        prep.cameraFar               = (fd.depthInverted != 0) ? fd.cameraNear : fd.cameraFar;
        prep.cameraFovAngleVertical  = (fd.cameraFovYRad > 0.01f) ? fd.cameraFovYRad : 1.04719755f;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth                   = ffxApiGetResourceDX12(in.depthTex->d3d12Res.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors           = ffxApiGetResourceDX12(in.mvTex->d3d12Res.Get(),    FFX_API_RESOURCE_STATE_COMPUTE_READ);

        std::memcpy(prep.cameraPosition, fd.cameraPos,     sizeof(prep.cameraPosition));
        std::memcpy(prep.cameraUp,       fd.cameraUp,      sizeof(prep.cameraUp));
        std::memcpy(prep.cameraRight,    fd.cameraRight,   sizeof(prep.cameraRight));
        std::memcpy(prep.cameraForward,  fd.cameraForward, sizeof(prep.cameraForward));

        rc = m_FfxDispatch(&m_FrameGenCtx, &prep.header);
        if (rc != FFX_API_RETURN_OK)
        {
            return AbortPrepare("PrepareV2", rc);
        }

        // Record per-frameID reset BEFORE Present invokes FrameGenDispatchCallback asynchronously
        {
            std::lock_guard<std::mutex> lock(m_ResetMutex);
            const uint32_t slot = static_cast<uint32_t>(fid % kResetTableSize);
            m_PendingResets[slot] = PendingResetEntry{ fid, m_ContextGen, resetNow, true };
        }

        // Next frame can clear initial reset once a valid prepare succeeded
        m_LastReset = false;
        outUsingExplicitUi = m_UiRegistered;
        return true;
    }

    HRESULT FgBackendFsr::Present(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams)
    {
        if (!m_SwapChain)
            return E_FAIL;
        if (presentParams)
            return m_SwapChain->Present1(syncInterval, flags, presentParams);
        return m_SwapChain->Present(syncInterval, flags);
    }
}
