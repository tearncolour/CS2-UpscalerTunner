#include "FgProxySwapChain.h"
#include "FgBackendFsr.h"
#include "FgBackendDlss.h"
#include "FgLog.h"

#include <mmsystem.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace utfg
{
    // Defined in FgExports.cpp
    FgRuntimeConfig GetLiveRuntimeConfig();
    uint32_t        GetLiveRuntimeConfigVersion();
    void RegisterActiveSwapChain(FgProxySwapChain* sc);
    void UnregisterActiveSwapChain(FgProxySwapChain* sc);
    void SetSuppressUnityUiBlitFast(bool suppress);

    namespace
    {
        // Unity HDRP Linear mode creates BOTH R8G8B8A8_UNORM and R8G8B8A8_UNORM_SRGB RTVs on a Flip-model
        // SwapChain backbuffer (whereas regular D3D11 CreateTexture2D only permits sRGB RTV aliasing when
        // created as *_TYPELESS). We create our virtual backbuffer as *_TYPELESS and hook ID3D11Device's
        // CreateRenderTargetView[9] & CreateShaderResourceView[7] solely to supply the concrete format if a
        // caller passes pDesc == nullptr for that virtual backbuffer.
        using PFN_CreateSRV = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);
        using PFN_CreateRTV = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*, ID3D11RenderTargetView**);

        std::mutex                   g_VbbViewMutex;
        void**                       g_HookedDevVtbl = nullptr;
        PFN_CreateSRV                g_OrigCreateSRV = nullptr;
        PFN_CreateRTV                g_OrigCreateRTV = nullptr;
        std::atomic<ID3D11Resource*> g_TypelessVbbRes{ nullptr };
        std::atomic<DXGI_FORMAT>     g_TypelessVbbFmt{ DXGI_FORMAT_R8G8B8A8_UNORM };

        HRESULT STDMETHODCALLTYPE Hook_CreateShaderResourceView(
            ID3D11Device* This,
            ID3D11Resource* pResource,
            const D3D11_SHADER_RESOURCE_VIEW_DESC* pDesc,
            ID3D11ShaderResourceView** ppSRView)
        {
            const bool isVbb = (pResource != nullptr && pResource == g_TypelessVbbRes.load(std::memory_order_acquire));
            HRESULT hr;
            if (isVbb && !pDesc)
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC concrete{};
                concrete.Format                    = StripSrgbFormat(g_TypelessVbbFmt.load(std::memory_order_relaxed));
                concrete.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
                concrete.Texture2D.MostDetailedMip = 0;
                concrete.Texture2D.MipLevels       = 1;
                hr = g_OrigCreateSRV(This, pResource, &concrete, ppSRView);
            }
            else
            {
                hr = g_OrigCreateSRV(This, pResource, pDesc, ppSRView);
            }
            if (FAILED(hr) && isVbb)
            {
                static int s_SrvErr = 0;
                if (s_SrvErr++ < 5)
                    LogError("CreateShaderResourceView on VirtualBackBuffer failed (pDesc=%p fmt=%d): hr=0x%08X",
                        pDesc, pDesc ? (int)pDesc->Format : -1, (uint32_t)hr);
            }
            return hr;
        }

        HRESULT STDMETHODCALLTYPE Hook_CreateRenderTargetView(
            ID3D11Device* This,
            ID3D11Resource* pResource,
            const D3D11_RENDER_TARGET_VIEW_DESC* pDesc,
            ID3D11RenderTargetView** ppRTView)
        {
            const bool isVbb = (pResource != nullptr && pResource == g_TypelessVbbRes.load(std::memory_order_acquire));
            HRESULT hr;
            if (isVbb && !pDesc)
            {
                D3D11_RENDER_TARGET_VIEW_DESC concrete{};
                concrete.Format             = g_TypelessVbbFmt.load(std::memory_order_relaxed);
                concrete.ViewDimension      = D3D11_RTV_DIMENSION_TEXTURE2D;
                concrete.Texture2D.MipSlice = 0;
                hr = g_OrigCreateRTV(This, pResource, &concrete, ppRTView);
            }
            else
            {
                hr = g_OrigCreateRTV(This, pResource, pDesc, ppRTView);
            }
            if (FAILED(hr) && isVbb)
            {
                static int s_RtvErr = 0;
                if (s_RtvErr++ < 5)
                    LogError("CreateRenderTargetView on VirtualBackBuffer failed (pDesc=%p fmt=%d): hr=0x%08X",
                        pDesc, pDesc ? (int)pDesc->Format : -1, (uint32_t)hr);
            }
            return hr;
        }

        void EnsureD3D11TypelessViewHooks(ID3D11Device* dev)
        {
            if (!dev) return;
            std::lock_guard<std::mutex> lock(g_VbbViewMutex);
            void** vtbl = *reinterpret_cast<void***>(dev);
            if (!vtbl || vtbl == g_HookedDevVtbl)
                return;

            DWORD oldProt = 0;
            if (VirtualProtect(&vtbl[7], sizeof(void*) * 3, PAGE_EXECUTE_READWRITE, &oldProt))
            {
                if (vtbl[7] != reinterpret_cast<void*>(&Hook_CreateShaderResourceView))
                {
                    g_OrigCreateSRV = reinterpret_cast<PFN_CreateSRV>(vtbl[7]);
                    vtbl[7] = reinterpret_cast<void*>(&Hook_CreateShaderResourceView);
                }
                if (vtbl[9] != reinterpret_cast<void*>(&Hook_CreateRenderTargetView))
                {
                    g_OrigCreateRTV = reinterpret_cast<PFN_CreateRTV>(vtbl[9]);
                    vtbl[9] = reinterpret_cast<void*>(&Hook_CreateRenderTargetView);
                }
                VirtualProtect(&vtbl[7], sizeof(void*) * 3, oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), &vtbl[7], sizeof(void*) * 3);
                g_HookedDevVtbl = vtbl;
                LogInfo("Installed ID3D11Device CreateSRV[7]/CreateRTV[9] typeless-backbuffer view shims");
            }
        }

        void SetActiveTypelessBackBuffer(ID3D11Texture2D* tex, DXGI_FORMAT concreteFmt)
        {
            g_TypelessVbbFmt.store(concreteFmt, std::memory_order_relaxed);
            g_TypelessVbbRes.store(tex, std::memory_order_release);
        }

        void ClearActiveTypelessBackBuffer(ID3D11Texture2D* tex)
        {
            ID3D11Resource* expected = tex;
            g_TypelessVbbRes.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
        }
    }

    FgProxySwapChain::FgProxySwapChain()
    {
        m_LastPresentTime = std::chrono::steady_clock::now();
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        m_QpcFreq = freq.QuadPart;
    }

    FgProxySwapChain::~FgProxySwapChain()
    {
        const uint64_t diagSum = m_DiagColorCopyFail + m_DiagViewportMismatch + m_DiagUiFrameMismatch + m_DiagFgSkippedChannel;
        if (diagSum > 0)
        {
            LogInfo("FgProxySwapChain diagnostics summary: colorCopyFail=%llu viewportMismatch=%llu uiFrameMismatch=%llu fgSkipped=%llu historyResets=%llu",
                static_cast<unsigned long long>(m_DiagColorCopyFail),
                static_cast<unsigned long long>(m_DiagViewportMismatch),
                static_cast<unsigned long long>(m_DiagUiFrameMismatch),
                static_cast<unsigned long long>(m_DiagFgSkippedChannel),
                static_cast<unsigned long long>(m_DiagHistoryResets));
        }
        SetHighResTimer(false);
        if (m_PaceTimer)
        {
            CloseHandle(m_PaceTimer);
            m_PaceTimer = nullptr;
        }
        SetSuppressUnityUiBlitFast(false);
        UnregisterActiveSwapChain(this);
        WaitForD3D12Idle();

        ReleaseCaptureResources();
        for (uint32_t i = 0; i < kCmdSlots; ++i)
        {
            m_SharedBackBuffer[i].Reset();
            m_SharedBbDone12Fence[i] = 0;
        }
        ClearActiveTypelessBackBuffer(m_VirtualBackBuffer.Get());
        m_VirtualBackBuffer.Reset();
        m_SharedFences.Reset();
        m_Normalizer.Reset();

        m_CmdList.Reset();
        for (uint32_t i = 0; i < kCmdSlots; ++i)
            m_CmdAlloc[i].Reset();
        m_D3D12Fence.Reset();
        if (m_D3D12FenceEvent)
        {
            CloseHandle(m_D3D12FenceEvent);
            m_D3D12FenceEvent = nullptr;
        }
        if (m_Backend)
        {
            m_Backend->Shutdown();
            m_Backend.reset();
        }
    }

    bool FgProxySwapChain::Initialize(
        ID3D11Device* d3d11Device,
        IDXGIFactory4* realFactory,
        HWND hwnd,
        const DXGI_SWAP_CHAIN_DESC1& desc1,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc,
        FgBackendType preferredBackend,
        bool allowAsyncCompute,
        const std::wstring& fgDir)
    {
        if (!d3d11Device || !realFactory || !hwnd)
            return false;

        m_D3D11Device = d3d11Device;
        m_D3D11Device->GetImmediateContext(&m_D3D11Ctx);
        m_RealFactory = realFactory;
        m_Hwnd        = hwnd;
        m_OwnPid        = GetCurrentProcessId();
        m_WindowFocused = true;
        m_WasOccluded   = false;
        m_UnityFocusLost.store(false, std::memory_order_relaxed);
        m_UnityFocusRegainPending.store(false, std::memory_order_relaxed);
        m_UnityDesc1    = desc1;
        if (fullscreenDesc)
        {
            m_UnityFsDesc  = *fullscreenDesc;
            m_HasFsDesc    = true;
            m_IsFullscreen = (fullscreenDesc->Windowed == FALSE);
        }
        else
        {
            m_UnityFsDesc.Windowed = TRUE;
            m_HasFsDesc    = false;
            m_IsFullscreen = false;
        }

        // Resolve exact DXGI adapter from Unity's D3D11 device
        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> adapter0;
        ComPtr<IDXGIAdapter1> adapter1;
        if (FAILED(m_D3D11Device.As(&dxgiDev))
            || FAILED(dxgiDev->GetAdapter(&adapter0))
            || FAILED(adapter0.As(&adapter1)))
        {
            LogError("FgProxySwapChain: failed to resolve IDXGIAdapter1 from Unity D3D11 device");
            return false;
        }

        DXGI_ADAPTER_DESC1 adDesc{};
        adapter1->GetDesc1(&adDesc);
        char gpuBuf[128]{};
        WideCharToMultiByte(CP_UTF8, 0, adDesc.Description, -1, gpuBuf, sizeof(gpuBuf), nullptr, nullptr);
        m_GpuName = gpuBuf;

        // Check tearing support on real factory
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(m_RealFactory.As(&factory5)))
        {
            BOOL tearing = FALSE;
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))))
                m_AllowTearing = (tearing != FALSE);
        }

        // Resolve actual window dimensions if Unity passed 0
        if (m_UnityDesc1.Width == 0 || m_UnityDesc1.Height == 0)
        {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            if (m_UnityDesc1.Width == 0)  m_UnityDesc1.Width  = std::max<UINT>(1u, static_cast<UINT>(rc.right - rc.left));
            if (m_UnityDesc1.Height == 0) m_UnityDesc1.Height = std::max<UINT>(1u, static_cast<UINT>(rc.bottom - rc.top));
        }

        FgBackendInitParams initParams{};
        initParams.hwnd              = hwnd;
        initParams.adapter           = adapter1.Get();
        initParams.realFactory       = m_RealFactory.Get();
        initParams.swapChainDesc1    = m_UnityDesc1;
        initParams.fullscreenDesc    = m_UnityFsDesc;
        initParams.hasFullscreenDesc = m_HasFsDesc;
        initParams.allowTearing      = m_AllowTearing;
        initParams.allowAsyncCompute = allowAsyncCompute;
        initParams.initiallyEnabled  = (GetCachedRuntimeConfig().enabled != 0);
        initParams.fgDir             = fgDir;
        m_BackendInactiveReleased    = !initParams.initiallyEnabled;

        LogInfo("FgProxySwapChain::Initialize: GPU=\"%s\" (vendor=0x%04X), %ux%u fmt=%d tearing=%d preferred=%d",
            m_GpuName.c_str(), adDesc.VendorId, m_UnityDesc1.Width, m_UnityDesc1.Height,
            (int)m_UnityDesc1.Format, m_AllowTearing ? 1 : 0, (int)preferredBackend);

        // Select backend:
        //   - DLSS_G (or Auto on NVIDIA): try Streamline DLSS-G first; if unsupported (RTX 20/30 or HAGS off), fallback to FSR FG.
        //   - FSR_FG (or Auto on AMD/Intel): initialize AMD FidelityFX SDK v2.4.0 FG directly.
        const bool tryDlssFirst = (preferredBackend == FG_BACKEND_DLSS_G)
            || (preferredBackend == FG_BACKEND_AUTO && adDesc.VendorId == 0x10DE);

        if (tryDlssFirst)
        {
            auto dlss = std::make_unique<FgBackendDlss>();
            if (dlss->Initialize(initParams))
            {
                m_Backend        = std::move(dlss);
                m_DlssgSupported = true;
            }
            else
            {
                LogWarn("DLSS-G init unavailable (%s); falling back to AMD FSR Frame Generation", dlss->GetLastError());
            }
        }

        if (!m_Backend)
        {
            auto fsr = std::make_unique<FgBackendFsr>();
            if (fsr->Initialize(initParams))
            {
                m_Backend      = std::move(fsr);
                m_FsrSupported = true;
            }
            else
            {
                LogError("FSR FrameGen backend init failed: %s", fsr->GetLastError());
                return false;
            }
        }

        // Never expose DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT back to Unity:
        // Unity 2022.3 performs double-decrement waits on waitable semaphores when maxQueuedFrames shrinks,
        // which deadlocks AMD FFX's FrameInterpolationSwapChain (and competes with Streamline flip metering).
        m_UnityDesc1.Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        m_UnityMaxFrameLatency = std::clamp<UINT>(m_UnityDesc1.BufferCount, 1u, 16u);

        if (!CreateD3D12CommandResources())
            return false;

        if (!m_SharedFences.Initialize(m_D3D11Device.Get(), m_Backend->GetD3D12Device()))
            return false;

        if (!m_Normalizer.Initialize(m_D3D11Device.Get()))
            return false;

        if (!EnsureVirtualBackBuffer(m_UnityDesc1.Width, m_UnityDesc1.Height, m_UnityDesc1.Format))
            return false;

        RegisterActiveSwapChain(this);
        RefreshMonitorHz();
        LogInfo("FgProxySwapChain ready: backend=%s, monitor=%.1fHz", m_Backend->GetVersionString(), m_MonitorRefreshHz);
        return true;
    }

    bool FgProxySwapChain::CreateD3D12CommandResources()
    {
        ID3D12Device* dev12 = m_Backend->GetD3D12Device();
        if (!dev12) return false;

        for (uint32_t i = 0; i < kCmdSlots; ++i)
        {
            HRESULT hr = dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_CmdAlloc[i]));
            if (FAILED(hr))
            {
                LogError("CreateCommandAllocator[%u] failed hr=0x%08X", i, (uint32_t)hr);
                return false;
            }
            m_SlotFenceVal[i] = 0;
        }

        HRESULT hr = dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_CmdAlloc[0].Get(), nullptr, IID_PPV_ARGS(&m_CmdList));
        if (FAILED(hr))
        {
            LogError("CreateCommandList failed hr=0x%08X", (uint32_t)hr);
            return false;
        }
        m_CmdList->Close();

        hr = dev12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_D3D12Fence));
        if (FAILED(hr))
        {
            LogError("CreateFence(internal) failed hr=0x%08X", (uint32_t)hr);
            return false;
        }
        m_D3D12FenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return m_D3D12FenceEvent != nullptr;
    }

    bool FgProxySwapChain::EnsureVirtualBackBuffer(uint32_t width, uint32_t height, DXGI_FORMAT requestedFmt)
    {
        ID3D12Device* dev12 = m_Backend ? m_Backend->GetD3D12Device() : nullptr;
        if (!m_D3D11Device || !dev12 || width == 0 || height == 0)
            return false;

        ClearActiveTypelessBackBuffer(m_VirtualBackBuffer.Get());
        m_VirtualBackBuffer.Reset();
        for (uint32_t i = 0; i < kCmdSlots; ++i)
        {
            m_SharedBackBuffer[i].Reset();
            m_SharedBbDone12Fence[i] = 0;
        }

        // Use a LOCAL (non-shared) *_TYPELESS texture for m_VirtualBackBuffer so Unity HDRP Linear mode
        // can freely bind BOTH R8G8B8A8_UNORM and R8G8B8A8_UNORM_SRGB RTVs without exposing a shared NT-handle
        // TYPELESS render target across D3D11->D3D12 (which triggers black-screen DCC/layout bugs on NVIDIA
        // Ada/Blackwell drivers).
        const DXGI_FORMAT typelessFmt = MakeTypelessColorFormat(requestedFmt);
        const bool isTypeless = (typelessFmt != requestedFmt);
        if (isTypeless)
            EnsureD3D11TypelessViewHooks(m_D3D11Device.Get());

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width              = width;
        desc.Height             = height;
        desc.MipLevels          = 1;
        desc.ArraySize          = 1;
        desc.Format             = typelessFmt;
        desc.SampleDesc.Count   = 1;
        desc.Usage              = D3D11_USAGE_DEFAULT;
        desc.BindFlags          = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = m_D3D11Device->CreateTexture2D(&desc, nullptr, &m_VirtualBackBuffer);
        if (FAILED(hr))
        {
            LogError("EnsureVirtualBackBuffer CreateTexture2D(%ux%u fmt=%d) failed hr=0x%08X",
                width, height, (int)typelessFmt, (uint32_t)hr);
            return false;
        }

        // Quad-buffered cross-API D3D11<->D3D12 bridge textures using the EXACT concrete non-sRGB swapchain format
        // (e.g. R8G8B8A8_UNORM), omitting D3D11_BIND_RENDER_TARGET so D3D11 CopyResource cleanly resolves RT DCC
        // before D3D12 reads it while completely eliminating single-buffer D3D11<->D3D12 serialization bubbles.
        const DXGI_FORMAT sharedFmt = StripSrgbFormat(requestedFmt);
        for (uint32_t i = 0; i < kCmdSlots; ++i)
        {
            if (!m_SharedBackBuffer[i].Ensure(
                m_D3D11Device.Get(),
                dev12,
                width,
                height,
                sharedFmt,
                D3D11_BIND_SHADER_RESOURCE,
                false))
            {
                for (uint32_t j = 0; j < kCmdSlots; ++j)
                    m_SharedBackBuffer[j].Reset();
                m_VirtualBackBuffer.Reset();
                return false;
            }
        }

        if (isTypeless)
            SetActiveTypelessBackBuffer(m_VirtualBackBuffer.Get(), requestedFmt);

        LogInfo("EnsureVirtualBackBuffer: %ux%u reqFmt=%d vbbFmt=%d (local) sharedFmt=%d (x%u)",
            width, height, (int)requestedFmt, (int)typelessFmt, (int)sharedFmt, kCmdSlots);
        return true;
    }

    void FgProxySwapChain::RefreshMonitorHz()
    {
        float hz = 60.0f;
        if (m_Hwnd)
        {
            HMONITOR hMon = MonitorFromWindow(m_Hwnd, MONITOR_DEFAULTTONEAREST);
            if (hMon)
            {
                MONITORINFOEXW mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(hMon, &mi))
                {
                    DEVMODEW dm{};
                    dm.dmSize = sizeof(dm);
                    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)
                        && dm.dmDisplayFrequency >= 24 && dm.dmDisplayFrequency <= 1000)
                    {
                        hz = static_cast<float>(dm.dmDisplayFrequency);
                    }
                }
            }
        }
        m_MonitorRefreshHz = hz;
    }

    bool FgProxySwapChain::IsWindowRenderableAndFocused() const
    {
        if (!m_Hwnd || !IsWindow(m_Hwnd))
            return true;
        // Hidden headless test windows (e.g. FgSmokeTest) are never foregrounded — do not pause them.
        if (!IsWindowVisible(m_Hwnd))
            return true;
        if (IsIconic(m_Hwnd))
            return false;

        RECT clientRc{};
        if (GetClientRect(m_Hwnd, &clientRc) && ((clientRc.right - clientRc.left) < 64 || (clientRc.bottom - clientRc.top) < 64))
            return false;

        HWND fg = GetForegroundWindow();
        if (!fg || fg == m_Hwnd)
            return true;

        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid != 0 && fgPid == m_OwnPid)
            return true;

        // Ignore transient OS/GPU overlays, Chinese IME floating bars, tooltips, and OSDs (NVIDIA App Overlay,
        // Xbox Game Bar, RTSS, laptop Fn OSD) so they never falsely trip Alt+Tab focus loss.
        const LONG_PTR exStyle = GetWindowLongPtrW(fg, GWL_EXSTYLE);
        if ((exStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT)) != 0)
            return true;

        return false;
    }

    float FgProxySwapChain::ComputeEffectiveBaseFpsCap(const FgRuntimeConfig& cfg, bool fgActive) const
    {
        if (cfg.baseFpsCap == 0)
            return 0.0f;

        if (cfg.baseFpsCap > 0)
            return static_cast<float>(std::clamp(cfg.baseFpsCap, 24, 240));

        // Auto VRR (-1): keep presented FPS cleanly inside FreeSync/G-Sync window (refreshHz - 3)
        if (!fgActive)
            return 0.0f;

        int32_t mult = 2;
        if (m_Backend && m_Backend->GetType() == FG_BACKEND_DLSS_G)
        {
            if (cfg.dlssgDynamicMode == FG_DLSSG_MODE_DYNAMIC && m_Backend->IsDynamicMfgSupported())
                return 0.0f; // RTX 50 Dynamic MFG already paces directly to monitor refresh
            mult = std::clamp(cfg.dlssgMultiplier, 2, m_Backend->GetMaxMultiplier());
        }

        const float targetDisplayFps = std::max(48.0f, m_MonitorRefreshHz - 3.0f);
        return std::max(12.0f, targetDisplayFps / static_cast<float>(mult));
    }

    void FgProxySwapChain::SetHighResTimer(bool enable)
    {
        if (enable && !m_HighResTimerActive)
        {
            timeBeginPeriod(1);
            m_HighResTimerActive = true;
        }
        else if (!enable && m_HighResTimerActive)
        {
            timeEndPeriod(1);
            m_HighResTimerActive = false;
        }
    }

    void FgProxySwapChain::PaceBaseFrame(float targetFps)
    {
        if (targetFps < 10.0f || m_QpcFreq <= 0)
        {
            m_NextPaceDeadlineQpc = 0;
            SetHighResTimer(false);
            return;
        }

        if (!m_PaceTimerTried)
        {
            m_PaceTimerTried = true;
            // Reusable Windows 10 1803+ high-resolution waitable timer lowers CPU overhead vs Sleep()
            m_PaceTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        }
        if (!m_PaceTimer)
            SetHighResTimer(true);

        const int64_t intervalTicks = static_cast<int64_t>(static_cast<double>(m_QpcFreq) / static_cast<double>(targetFps));
        LARGE_INTEGER nowLi{};
        QueryPerformanceCounter(&nowLi);
        int64_t now = nowLi.QuadPart;

        if (m_NextPaceDeadlineQpc == 0 || (now - m_NextPaceDeadlineQpc) > intervalTicks * 2)
        {
            m_NextPaceDeadlineQpc = now + intervalTicks;
            return;
        }

        // Reserve a shorter spin tail only with the high-resolution timer.
        const int64_t spinMargin = (m_QpcFreq * (m_PaceTimer ? 5 : 15)) / 10000;
        while (now < m_NextPaceDeadlineQpc)
        {
            const int64_t remaining = m_NextPaceDeadlineQpc - now;
            if (remaining > spinMargin)
            {
                const int64_t waitTicks = remaining - spinMargin;
                if (m_PaceTimer)
                {
                    // Negative relative due time in 100ns units
                    const int64_t wait100ns = (waitTicks * 10000000LL) / m_QpcFreq;
                    if (wait100ns >= 1000LL)
                    {
                        LARGE_INTEGER due{};
                        due.QuadPart = -wait100ns;
                        if (SetWaitableTimer(m_PaceTimer, &due, 0, nullptr, nullptr, FALSE))
                            WaitForSingleObject(m_PaceTimer, 50);
                    }
                    else
                    {
                        SwitchToThread();
                    }
                }
                else
                {
                    DWORD sleepMs = static_cast<DWORD>((waitTicks * 1000) / m_QpcFreq);
                    if (sleepMs >= 1)
                        Sleep(sleepMs);
                    else
                        SwitchToThread();
                }
            }
            else
            {
                YieldProcessor();
            }
            QueryPerformanceCounter(&nowLi);
            now = nowLi.QuadPart;
        }

        m_NextPaceDeadlineQpc += intervalTicks;
        if (now >= m_NextPaceDeadlineQpc)
            m_NextPaceDeadlineQpc = now + intervalTicks;
    }

    void FgProxySwapChain::ReleaseCaptureResources()
    {
        for (uint32_t i = 0; i < kInputSlots; ++i)
        {
            m_HudlessTex[i].Reset();
            m_DepthTex[i].Reset();
            m_MvTex[i].Reset();
            m_UiTex[i].Reset();
            m_SlotMeta[i]               = {};
            m_InputSlotLastUsedFrame[i] = 0;
            m_InputSlotReleaseFence[i]  = 0;
        }
        m_WriteInputSlot   = 0;
        m_ReadyInputSlot   = 0;
        m_DepthMvCapWidth  = 0;
        m_DepthMvCapHeight = 0;
        m_Normalizer.InvalidateSrvCache();
        m_CaptureResourcesAllocated = false;
    }

    bool FgProxySwapChain::WaitForSlotFence(uint32_t slot)
    {
        if (!m_D3D12Fence || !m_D3D12FenceEvent)
            return false;
        const uint64_t target = m_SlotFenceVal[slot];
        if (target == 0)
            return true;
        uint64_t completed = m_D3D12Fence->GetCompletedValue();
        if (completed == UINT64_MAX)
            return false;
        if (completed < target)
        {
            if (FAILED(m_D3D12Fence->SetEventOnCompletion(target, m_D3D12FenceEvent)))
                return false;
            DWORD waitRes = WaitForSingleObject(m_D3D12FenceEvent, 2000);
            completed = m_D3D12Fence->GetCompletedValue();
            if (waitRes != WAIT_OBJECT_0 || completed == UINT64_MAX || completed < target)
            {
                LogWarn("FgProxySwapChain::WaitForSlotFence(%u) timed out/failed (wait=%lu, completed=%llu, target=%llu)",
                    slot, waitRes, static_cast<unsigned long long>(completed), static_cast<unsigned long long>(target));
                return false;
            }
        }
        return true;
    }

    bool FgProxySwapChain::WaitForD3D12Idle()
    {
        if (!m_Backend || !m_Backend->GetD3D12Queue() || !m_D3D12Fence || !m_D3D12FenceEvent)
            return false;
        if (m_D3D12Fence->GetCompletedValue() == UINT64_MAX)
            return false;
        const uint64_t target = ++m_D3D12FenceVal;
        if (FAILED(m_Backend->GetD3D12Queue()->Signal(m_D3D12Fence.Get(), target)))
            return false;
        uint64_t completed = m_D3D12Fence->GetCompletedValue();
        if (completed == UINT64_MAX)
            return false;
        if (completed < target)
        {
            if (FAILED(m_D3D12Fence->SetEventOnCompletion(target, m_D3D12FenceEvent)))
                return false;
            DWORD waitRes = WaitForSingleObject(m_D3D12FenceEvent, 3000);
            completed = m_D3D12Fence->GetCompletedValue();
            if (waitRes != WAIT_OBJECT_0 || completed == UINT64_MAX || completed < target)
            {
                LogWarn("FgProxySwapChain::WaitForD3D12Idle timed out/failed (wait=%lu, completed=%llu, target=%llu)",
                    waitRes, static_cast<unsigned long long>(completed), static_cast<unsigned long long>(target));
                return false;
            }
        }
        return true;
    }

    const FgRuntimeConfig& FgProxySwapChain::GetCachedRuntimeConfig()
    {
        const uint32_t ver = GetLiveRuntimeConfigVersion();
        if (ver != m_CachedCfgVer)
        {
            m_CachedCfg    = GetLiveRuntimeConfig();
            m_CachedCfgVer = ver;
        }
        return m_CachedCfg;
    }

    bool FgProxySwapChain::MatchesViewport(const CapturedSlotMeta& meta) const
    {
        const auto w = m_UnityDesc1.Width, h = m_UnityDesc1.Height;
        if (meta.swapChainWidth != w || meta.swapChainHeight != h || !w || !h) return false;
        if (meta.displayWidth == w && meta.displayHeight == h) return true;
        if (meta.displayWidth < 320 || meta.displayHeight < 240 ||
            meta.displayWidth > w || meta.displayHeight > h) return false;
        const double target = double(w) * meta.displayHeight;
        return std::abs(double(meta.displayWidth) * h - target) <= target * 0.015;
    }

    void FgProxySwapChain::CopyVirtualBuffer(uint32_t slot)
    {
        if (m_SharedBbDone12Fence[slot])
        {
            m_SharedFences.WaitOn11(m_D3D11Ctx.Get(), m_SharedBbDone12Fence[slot]);
            m_SharedBbDone12Fence[slot] = 0;
        }
        m_D3D11Ctx->CopyResource(m_SharedBackBuffer[slot].d3d11Tex.Get(), m_VirtualBackBuffer.Get());
    }

    void FgProxySwapChain::CaptureUnityFrameOnRenderThread(const FgFrameInput& input, uint32_t packetFlags)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Backend || !m_D3D11Device || !m_D3D11Ctx)
            return;

        const FgRuntimeConfig& cfg = GetCachedRuntimeConfig();
        if (cfg.enabled == 0)
        {
            m_HasValidFrameInput = false;
            return;
        }

        ID3D12Device* dev12 = m_Backend->GetD3D12Device();
        if (!dev12)
            return;

        // Fast-path: UI-only refresh fired from UISystem.OnEndFrame right after Coherent finishes drawing fresh UI.
        // Require STRICT non-zero frameIndex match + display dimension match so frameIndex=0 or stale UI NEVER pairs across frames!
        if (!input.depthTex && !input.motionVectorsTex && input.uiOverlayTex)
        {
            if (cfg.hudMode == FG_HUD_EXPLICIT_UI && m_HasValidFrameInput)
            {
                const uint32_t uiSlot = m_ReadyInputSlot;
                const CapturedSlotMeta& meta = m_SlotMeta[uiSlot];
                const bool sameFrame = (input.frameIndex != 0 && meta.captureFrameIndex != 0 && input.frameIndex == meta.captureFrameIndex);
                if (!sameFrame || !MatchesViewport(meta))
                {
                    ++m_DiagUiFrameMismatch;
                }
                else if (m_UiTex[uiSlot].Ensure(m_D3D11Device.Get(), dev12, m_UnityDesc1.Width, m_UnityDesc1.Height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, true))
                {
                    if (m_Normalizer.CopyColor(m_D3D11Device.Get(), m_D3D11Ctx.Get(), static_cast<ID3D11Texture2D*>(input.uiOverlayTex), m_UiTex[uiSlot], input.uiFlipY != 0))
                    {
                        m_UiTex[uiSlot].d3d12State  = D3D12_RESOURCE_STATE_COMMON;
                        auto& captured = m_SlotMeta[uiSlot];
                        if (m_Backend->GetType() == FG_BACKEND_FSR &&
                            (packetFlags & UT_FG_PKT_FLAG_UNITY_UI_FALLBACK) != 0)
                        {
                            // The event precedes Unity's UI draw. Preserve the scene once; Unity still
                            // produces a complete frame for a rejected Prepare or a focus transition.
                            if (captured.preBlitSaved || !m_VirtualBackBuffer || !m_SharedBackBuffer[m_CurSlot].d3d11Tex)
                            {
                                m_HasValidFrameInput = false;
                                m_ForceHistoryResetNextFrame = true;
                                return;
                            }
                            CopyVirtualBuffer(m_CurSlot);
                            captured.preBlitSaved = true;
                        }
                        captured.hasUi = true;
                        m_UiCapturedForCurrentFrame = true;
                    }
                    else
                    {
                        ++m_DiagColorCopyFail;
                    }
                }
            }
            return;
        }

        if (input.renderWidth == 0 || input.renderHeight == 0 || input.displayWidth == 0 || input.displayHeight == 0)
            return;

        const uint32_t slot = m_WriteInputSlot;

        // Unsuccessful Presents do not advance retirement. Never overwrite an in-flight slot.
        if (m_InputSlotLastUsedFrame[slot] != 0)
        {
            m_HasValidFrameInput = false;
            m_ForceHistoryResetNextFrame = true;
            ++m_DiagFgSkippedChannel;
            return;
        }

        // The retire interval alone is insufficient. Wait for this slot's release to COMMON.
        if (m_InputSlotReleaseFence[slot] > 0)
        {
            m_SharedFences.WaitOn11(m_D3D11Ctx.Get(), m_InputSlotReleaseFence[slot]);
            m_InputSlotReleaseFence[slot] = 0;
        }

        const DXGI_FORMAT colorFmt = StripSrgbFormat(m_UnityDesc1.Format);

        bool okDepth   = false;
        bool okMv      = false;
        bool okHudless = false;
        bool okUi      = false;

        // AMD FSR FG in ExplicitUi mode composes UI directly onto the swapchain backbuffer and does NOT read HUDLessColor.
        const bool needHudless = (cfg.hudMode == FG_HUD_HUDLESS_DIFF)
            || (cfg.hudMode == FG_HUD_EXPLICIT_UI && m_Backend->GetType() == FG_BACKEND_DLSS_G);
        const bool needUi = (input.uiOverlayTex != nullptr && cfg.hudMode == FG_HUD_EXPLICIT_UI);

        // Reclaim unused per-slot HUDLess / UI textures after switching HUD modes (saves ~190 MiB at 4K, zero stall
        // because this slot's D3D12 release fence already retired above!).
        if (!needHudless && m_HudlessTex[slot].d3d11Tex)
            m_HudlessTex[slot].Reset();
        if (cfg.hudMode != FG_HUD_EXPLICIT_UI && m_UiTex[slot].d3d11Tex)
            m_UiTex[slot].Reset();

        m_SlotMeta[slot] = {};

        // Save/restore Unity's D3D11 CS state ONCE across all normalizations in this frame
        m_Normalizer.BeginBatch(m_D3D11Ctx.Get());

        // Ring-wide high-water-mark capacity allocation (growOnly=true) for Depth & MV avoids per-frame
        // cross-API texture recreation during 5-step DRS cycles (12 allocations vs 362!) AND guarantees
        // uniform physical mvecDepthWidth/Height across all 6 slots so DLSS-G SetOptions stays rock-stable.
        m_DepthMvCapWidth  = std::max(m_DepthMvCapWidth,  input.renderWidth);
        m_DepthMvCapHeight = std::max(m_DepthMvCapHeight, input.renderHeight);
        const bool depthReady = input.depthTex
            && m_DepthTex[slot].Ensure(m_D3D11Device.Get(), dev12, m_DepthMvCapWidth, m_DepthMvCapHeight, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true);
        const bool mvReady = input.motionVectorsTex
            && m_MvTex[slot].Ensure(m_D3D11Device.Get(), dev12, m_DepthMvCapWidth, m_DepthMvCapHeight, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true);

        if (depthReady && mvReady)
        {
            if (m_Normalizer.CopyDepthAndMotionVectors(
                m_D3D11Device.Get(), m_D3D11Ctx.Get(),
                static_cast<ID3D11Texture2D*>(input.depthTex), m_DepthTex[slot],
                static_cast<ID3D11Texture2D*>(input.motionVectorsTex), m_MvTex[slot],
                input.hudlessFlipY != 0,
                input.renderWidth, input.renderHeight))
            {
                okDepth = true;
                okMv    = true;
                m_DepthTex[slot].d3d12State = D3D12_RESOURCE_STATE_COMMON;
                m_MvTex[slot].d3d12State    = D3D12_RESOURCE_STATE_COMMON;
            }
        }
        else
        {
            if (depthReady)
            {
                okDepth = m_Normalizer.CopyDepth(m_D3D11Device.Get(), m_D3D11Ctx.Get(), static_cast<ID3D11Texture2D*>(input.depthTex), m_DepthTex[slot], input.hudlessFlipY != 0, input.renderWidth, input.renderHeight);
                if (okDepth) m_DepthTex[slot].d3d12State = D3D12_RESOURCE_STATE_COMMON;
            }
            if (mvReady)
            {
                okMv = m_Normalizer.CopyMotionVectors(m_D3D11Device.Get(), m_D3D11Ctx.Get(), static_cast<ID3D11Texture2D*>(input.motionVectorsTex), m_MvTex[slot], input.hudlessFlipY != 0, input.renderWidth, input.renderHeight);
                if (okMv) m_MvTex[slot].d3d12State = D3D12_RESOURCE_STATE_COMMON;
            }
        }

        // Strict same-frame HUDLess capture: NEVER fall back to m_VirtualBackBuffer (which may hold a different frame
        // or post-UI color). If hudlessColorTex is null or CopyColor fails, mark hasHudless=false so Present falls
        // back to clean native rendering instead of feeding a 6-frame-stale slot texture into the FG backend.
        if (needHudless)
        {
            if (input.hudlessColorTex)
            {
                ID3D11Texture2D* srcHudless = static_cast<ID3D11Texture2D*>(input.hudlessColorTex);
                const bool flipHudless = (input.hudlessFlipY != 0);
                if (m_HudlessTex[slot].Ensure(m_D3D11Device.Get(), dev12, m_UnityDesc1.Width, m_UnityDesc1.Height, colorFmt, D3D11_BIND_SHADER_RESOURCE, true))
                {
                    okHudless = m_Normalizer.CopyColor(m_D3D11Device.Get(), m_D3D11Ctx.Get(), srcHudless, m_HudlessTex[slot], flipHudless, input.displayWidth, input.displayHeight);
                    if (okHudless)
                        m_HudlessTex[slot].d3d12State = D3D12_RESOURCE_STATE_COMMON;
                }
            }
            if (!okHudless)
                ++m_DiagColorCopyFail;
        }

        if (needUi)
        {
            if (m_UiTex[slot].Ensure(m_D3D11Device.Get(), dev12, m_UnityDesc1.Width, m_UnityDesc1.Height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, true))
            {
                okUi = m_Normalizer.CopyColor(m_D3D11Device.Get(), m_D3D11Ctx.Get(), static_cast<ID3D11Texture2D*>(input.uiOverlayTex), m_UiTex[slot], input.uiFlipY != 0);
                if (okUi) m_UiTex[slot].d3d12State = D3D12_RESOURCE_STATE_COMMON;
            }
        }

        m_Normalizer.EndBatch(m_D3D11Ctx.Get());

        if (okDepth && okMv)
        {
            if (!m_LoggedFirstCapture)
            {
                m_LoggedFirstCapture = true;
                D3D11_TEXTURE2D_DESC dDesc{}, mDesc{}, hDesc{}, uDesc{};
                if (input.depthTex)         static_cast<ID3D11Texture2D*>(input.depthTex)->GetDesc(&dDesc);
                if (input.motionVectorsTex) static_cast<ID3D11Texture2D*>(input.motionVectorsTex)->GetDesc(&mDesc);
                if (input.hudlessColorTex)  static_cast<ID3D11Texture2D*>(input.hudlessColorTex)->GetDesc(&hDesc);
                if (input.uiOverlayTex)     static_cast<ID3D11Texture2D*>(input.uiOverlayTex)->GetDesc(&uDesc);
                LogInfo("FgProxySwapChain: first capture render=%ux%u disp=%ux%u sc=%ux%u%s hudMode=%d | depth=%ux%u(fmt=%d,arr=%u) mv=%ux%u(fmt=%d,arr=%u) hudless=%ux%u(fmt=%d,arr=%u) ui=%ux%u(fmt=%d)",
                    input.renderWidth, input.renderHeight, input.displayWidth, input.displayHeight,
                    m_UnityDesc1.Width, m_UnityDesc1.Height,
                    (input.displayWidth != m_UnityDesc1.Width || input.displayHeight != m_UnityDesc1.Height) ? " (scaled)" : "",
                    cfg.hudMode,
                    dDesc.Width, dDesc.Height, (int)dDesc.Format, dDesc.ArraySize,
                    mDesc.Width, mDesc.Height, (int)mDesc.Format, mDesc.ArraySize,
                    hDesc.Width, hDesc.Height, (int)hDesc.Format, hDesc.ArraySize,
                    uDesc.Width, uDesc.Height, (int)uDesc.Format);
            }
            // Store BOTH capture-reported displayWidth/displayHeight and the SwapChain size at capture time:
            // DoPresent accepts exact 1:1 matches AND aspect-preserving scaled FullscreenWindow captures
            // (e.g. 2560x1440 game resolution on a 3840x2160 monitor, where CopyColor bilinear-scales HUDLess/UI
            // to match Unity FinalBlit) while strictly rejecting aspect-distorted resizes or stale captures.
            m_SlotMeta[slot].captureFrameIndex = input.frameIndex;
            m_SlotMeta[slot].renderWidth       = input.renderWidth;
            m_SlotMeta[slot].renderHeight      = input.renderHeight;
            m_SlotMeta[slot].displayWidth      = input.displayWidth;
            m_SlotMeta[slot].displayHeight     = input.displayHeight;
            m_SlotMeta[slot].swapChainWidth    = m_UnityDesc1.Width;
            m_SlotMeta[slot].swapChainHeight   = m_UnityDesc1.Height;
            m_SlotMeta[slot].hasDepth          = true;
            m_SlotMeta[slot].hasMv             = true;
            m_SlotMeta[slot].hasHudless        = okHudless;
            m_SlotMeta[slot].hasUi             = okUi;
            m_SlotMeta[slot].hasDrsActive      = ((packetFlags & UT_FG_PKT_FLAG_DRS_ACTIVE) != 0u);

            m_LatestFrameInput          = input;
            m_ReadyInputSlot            = slot;
            m_HasValidFrameInput        = true;
            m_UiCapturedForCurrentFrame = okUi;
            m_CaptureResourcesAllocated = true;
            m_InactiveFrames            = 0;
        }
        else
        {
            m_HasValidFrameInput         = false;
            m_UiCapturedForCurrentFrame  = false;
            m_ForceHistoryResetNextFrame = true;
        }
    }

    void FgProxySwapChain::OnMainThreadFrameStart(uint64_t frameIndex)
    {
        if (m_Backend)
            m_Backend->OnMainThreadFrameStart(frameIndex);
    }

    void FgProxySwapChain::OnRenderSubmitPhase(int32_t phase)
    {
        // Phase 100 / 101 tunnel Unity Application.focusChanged(false/true) without bumping UT_FG_ABI_VERSION,
        // guaranteeing even ultra-fast (<500ms) or dual-monitor Alt+Tabs trigger clean focus recovery on Render Thread.
        if (phase == 100)
        {
            m_UnityFocusLost.store(true, std::memory_order_release);
            return;
        }
        if (phase == 101)
        {
            m_UnityFocusLost.store(false, std::memory_order_release);
            m_UnityFocusRegainPending.store(true, std::memory_order_release);
            return;
        }
        if (m_Backend)
            m_Backend->OnRenderSubmitPhase(phase);
    }

    bool FgProxySwapChain::ShouldSuppressUnityUiBlit() const
    {
        return m_ExplicitUiActive.load(std::memory_order_relaxed);
    }

    void FgProxySwapChain::SampleRates(bool visible, bool restart)
    {
        const auto now = std::chrono::steady_clock::now();
        const auto generated = m_Backend->GetActualGeneratedFrames();
        if (!visible || restart || !m_LastSample.time_since_epoch().count() || generated < m_WindowGenerated)
        {
            m_Metrics = { sizeof(FgMetrics) };
            m_WindowStart = now;
            m_LastSample = visible ? now : std::chrono::steady_clock::time_point{};
            m_NumIntervals = 0;
            m_WindowGenerated = generated;
            return;
        }

        m_Intervals[m_NumIntervals++] = std::chrono::duration<float, std::milli>(now - m_LastSample).count();
        m_LastSample = now;
        const float seconds = std::chrono::duration<float>(now - m_WindowStart).count();
        if (seconds < 1.f && m_NumIntervals < _countof(m_Intervals)) return;

        std::sort(m_Intervals, m_Intervals + m_NumIntervals);
        m_Metrics.samples = m_NumIntervals;
        m_Metrics.baseHz = m_NumIntervals / std::max(seconds, 0.000001f);
        m_Metrics.generatedHz = (m_Backend->GetType() == FG_BACKEND_FSR)
            ? float(generated - m_WindowGenerated) / std::max(seconds, 0.000001f) : -1.f;
        m_Metrics.p95Ms = m_Intervals[(m_NumIntervals * 95 - 1) / 100];
        m_Metrics.p99Ms = m_Intervals[(m_NumIntervals * 99 - 1) / 100];
        m_WindowStart = now;
        m_WindowGenerated = generated;
        m_NumIntervals = 0;
    }

    void FgProxySwapChain::FillMetrics(FgMetrics& out) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        out = m_Metrics;
        out.channelSkips = m_DiagFgSkippedChannel;
        out.backendSkips = m_BackendSkips;
        out.historyResets = m_DiagHistoryResets;
        // Logical payload in the supported 32-bit swapchain format. Excludes provider heaps.
        if (m_VirtualBackBuffer)
            out.textureBytes = uint64_t(m_UnityDesc1.Width) * m_UnityDesc1.Height * 4;
        auto count = [&](const SharedTexture& tex) {
            if (tex.d3d11Tex) out.textureBytes += uint64_t(tex.width) * tex.height * 4;
        };
        for (const auto& tex : m_SharedBackBuffer) count(tex);
        for (const auto& tex : m_DepthTex) count(tex);
        for (const auto& tex : m_MvTex) count(tex);
        for (const auto& tex : m_UiTex) count(tex);
        for (const auto& tex : m_HudlessTex) count(tex);
    }

    void FgProxySwapChain::FillStatus(FgStatus& st) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        st.proxyActive           = 1;
        st.activeBackend         = m_Backend ? static_cast<int32_t>(m_Backend->GetType()) : FG_BACKEND_NONE;
        st.fgCurrentlyGenerating = m_FgGeneratingNow.load(std::memory_order_relaxed) ? 1 : 0;
        st.fsrSupported          = m_FsrSupported ? 1 : 0;
        st.dlssgSupported        = m_DlssgSupported ? 1 : 0;
        st.dlssgMaxMultiplier    = m_Backend ? m_Backend->GetMaxMultiplier() : 2;
        st.hudModeActive         = m_ActiveHudMode.load(std::memory_order_relaxed);
        st.presentedFrames       = m_PresentedFrames.load(std::memory_order_relaxed);
        const bool reportsActual = (m_Backend != nullptr) && m_Backend->ReportsActualGeneratedFrames();
        st.generatedFrames       = reportsActual
            ? m_Backend->GetActualGeneratedFrames()
            : m_GeneratedFrames.load(std::memory_order_relaxed);

        const float baseFps = (m_SmoothedFrameMs > 0.01f) ? (1000.0f / m_SmoothedFrameMs) : 0.0f;
        st.baseFps = baseFps;

        // FSR callback deltas report SDK work, not monitor scanout. Streamline batches
        // GetState over a different interval, so retain its own measured ratio.
        st.presentedFps = baseFps;
        if (st.activeBackend == FG_BACKEND_FSR)
        {
            if (m_Metrics.samples) st.baseFps = m_Metrics.baseHz;
            st.presentedFps = m_Metrics.samples ? st.baseFps + m_Metrics.generatedHz : 0.f;
        }
        else if (st.fgCurrentlyGenerating)
        {
            st.presentedFps = baseFps * m_Backend->GetMeasuredMultiplier();
        }

        if (m_Backend)
        {
            strncpy_s(st.backendVersion, sizeof(st.backendVersion), m_Backend->GetVersionString(), _TRUNCATE);
            strncpy_s(st.lastErrorText,  sizeof(st.lastErrorText),  m_Backend->GetLastError(), _TRUNCATE);
            st.dlssgDynamicSupported = m_Backend->IsDynamicMfgSupported() ? 1 : 0;
        }
        strncpy_s(st.gpuName, sizeof(st.gpuName), m_GpuName.c_str(), _TRUNCATE);
        st.monitorRefreshHz    = m_MonitorRefreshHz;
        st.effectiveBaseFpsCap = m_ActiveBaseFpsCap.load(std::memory_order_relaxed);
        st.effectivePacingMode = m_ActivePacingMode.load(std::memory_order_relaxed);
    }

    HRESULT FgProxySwapChain::DoPresent(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams)
    {
        if (flags & DXGI_PRESENT_TEST)
            return S_OK;

        std::unique_lock<std::mutex> lock(m_Mutex);
        if (!m_Backend || !m_Backend->GetRealSwapChain() || !m_Backend->GetD3D12Queue())
            return DXGI_ERROR_DEVICE_REMOVED;

        // Smooth real frame time for telemetry
        const auto now = std::chrono::steady_clock::now();
        const float dtMs = std::chrono::duration<float, std::milli>(now - m_LastPresentTime).count();
        m_LastPresentTime = now;
        if (dtMs > 0.2f && dtMs < 500.0f)
            m_SmoothedFrameMs = m_SmoothedFrameMs * 0.9f + dtMs * 0.1f;

        // Detect Alt+Tab focus transitions (from both Win32 HWND + Unity Application.focusChanged), unexpected DXGI
        // fullscreen exits, or long background pauses (>500ms) so DLSS-G / FSR FG cleanly pauses while unfocused and
        // runs a full eOff -> settle cooldown -> re-arm cycle whenever the user returns to the game.
        IDXGISwapChain4* realSc = m_Backend->GetRealSwapChain();
        const uint64_t prevPresented = m_PresentedFrames.load(std::memory_order_relaxed);
        const bool unityFocusLost = m_UnityFocusLost.load(std::memory_order_acquire);
        const bool unityFocusRegained = m_UnityFocusRegainPending.exchange(false, std::memory_order_acq_rel);
        const bool winFocused = IsWindowRenderableAndFocused() && !unityFocusLost;
        const bool focusRegained = (!m_WindowFocused && winFocused) || (winFocused && unityFocusRegained);
        // Only treat >=3000ms stalls as OS/UAC/sleep recovery requiring full eOff + settle cooldown;
        // heavy modded cities at 8-15 FPS routinely have 500-1500ms autosave/simulation hitches while
        // continuously focused, which only need a clean 1-frame history reset (never a 12-frame Standby drop!).
        const bool longGapRecovery = (winFocused && dtMs >= 3000.0f && prevPresented > 30u);
        if (winFocused && !focusRegained && !longGapRecovery && dtMs >= 500.0f && prevPresented > 30u)
            m_ForceHistoryResetNextFrame = true;

        // Periodically verify DXGI fullscreen state (~every 32 frames) so silent Windows Alt+Tab fullscreen exits
        // (where DXGI forces windowed mode without Unity calling SetFullscreenState) never leave stale state.
        bool fsStateChanged = false;
        if (winFocused && ((prevPresented & 31u) == 0u || focusRegained || longGapRecovery))
        {
            BOOL isFs = FALSE;
            if (SUCCEEDED(realSc->GetFullscreenState(&isFs, nullptr)))
            {
                const bool actualFs = (isFs != FALSE);
                if (actualFs != m_IsFullscreen)
                {
                    m_IsFullscreen = actualFs;
                    m_UnityFsDesc.Windowed = !actualFs;
                    fsStateChanged = true;
                }
            }
        }

        if (m_WindowFocused && !winFocused)
        {
            m_WindowFocused = false;
            LogInfo("FgProxySwapChain: window lost focus / minimized (unity=%d); pausing FG cleanly",
                unityFocusLost ? 1 : 0);
        }
        else if (focusRegained || longGapRecovery || fsStateChanged)
        {
            m_WindowFocused = true;
            m_WasOccluded   = false;
            RefreshMonitorHz();
            m_Normalizer.InvalidateSrvCache();
            m_Backend->OnFocusOrModeReset();
            LogInfo("FgProxySwapChain: %s (fs=%d, hz=%.1f, dt=%.0fms); resetting & re-arming FG backend",
                unityFocusRegained ? "Unity focus regained"
                : (focusRegained ? "window focus regained"
                : (fsStateChanged ? "DXGI fullscreen state changed" : "resumed after long pause")),
                m_IsFullscreen ? 1 : 0, m_MonitorRefreshHz, dtMs);
        }

        // Select quad-buffered shared backbuffer & command allocator slot (kCmdSlots frames old => zero GPU stall!).
        const uint32_t slot = m_CurSlot;
        m_CurSlot = (m_CurSlot + 1u) % kCmdSlots;

        const bool preBlit = m_HasValidFrameInput && m_SlotMeta[m_ReadyInputSlot].preBlitSaved;
        m_SlotMeta[m_ReadyInputSlot].preBlitSaved = false;
        // Consume the packet even when GetBuffer or command list reset fails before Prepare.
        const bool captured = m_HasValidFrameInput;
        m_HasValidFrameInput = false;
        if (!preBlit) CopyVirtualBuffer(slot);

        // GPU-side D3D11 -> D3D12 handoff (zero CPU stall!)
        ID3D12CommandQueue* queue12 = m_Backend->GetD3D12Queue();
        const uint64_t fence11 = m_SharedFences.SignalFrom11(m_D3D11Ctx.Get());
        m_SharedFences.WaitOn12(queue12, fence11);

        // Wait only on the command allocator slot we are about to reuse (kCmdSlots frames old).
        // Per D3D12 ID3D12CommandAllocator::Reset contract, NEVER reset an allocator whose fence failed/timed out!
        if (!WaitForSlotFence(slot))
        {
            ID3D12Device* dev12 = m_Backend->GetD3D12Device();
            HRESULT removedHr = dev12 ? dev12->GetDeviceRemovedReason() : S_OK;
            m_Backend->OnFocusOrModeReset();
            m_ForceHistoryResetNextFrame = true;
            m_HasValidFrameInput         = false;
            m_UiCapturedForCurrentFrame  = false;
            if (FAILED(removedHr))
                return removedHr;
            return DXGI_ERROR_WAS_STILL_DRAWING;
        }

        const UINT bbIdx = realSc->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> bbRes;
        HRESULT hr = realSc->GetBuffer(bbIdx, IID_PPV_ARGS(&bbRes));
        if (FAILED(hr) || !bbRes)
        {
            LogWarn("FgProxySwapChain::DoPresent GetBuffer(%u) failed hr=0x%08X", bbIdx, (uint32_t)hr);
            return hr;
        }

        hr = m_CmdAlloc[slot]->Reset();
        if (FAILED(hr))
        {
            LogWarn("FgProxySwapChain::DoPresent CmdAlloc[%u]::Reset failed hr=0x%08X", slot, (uint32_t)hr);
            return hr;
        }
        hr = m_CmdList->Reset(m_CmdAlloc[slot].Get(), nullptr);
        if (FAILED(hr))
        {
            LogWarn("FgProxySwapChain::DoPresent CmdList::Reset failed hr=0x%08X", (uint32_t)hr);
            return hr;
        }

        // Copy concrete shared backbuffer into real DX12 SwapChain backbuffer with batched D3D12_RESOURCE_STATE_COMMON
        // cross-API acquire & release barriers (required by D3D12 spec & NVIDIA Ada/Blackwell drivers).
        if (m_SharedBackBuffer[slot].d3d12Res)
        {
            m_SharedBackBuffer[slot].d3d12State = D3D12_RESOURCE_STATE_COMMON;
            D3D12_RESOURCE_STATES bbState = D3D12_RESOURCE_STATE_PRESENT;
            {
                BarrierBatch<2> preCopy;
                preCopy.Add(bbRes.Get(), bbState, D3D12_RESOURCE_STATE_COPY_DEST);
                preCopy.Add(m_SharedBackBuffer[slot].d3d12Res.Get(), m_SharedBackBuffer[slot].d3d12State, D3D12_RESOURCE_STATE_COPY_SOURCE);
                preCopy.Flush(m_CmdList.Get());
            }
            m_CmdList->CopyResource(bbRes.Get(), m_SharedBackBuffer[slot].d3d12Res.Get());
            {
                BarrierBatch<2> postCopy;
                postCopy.Add(m_SharedBackBuffer[slot].d3d12Res.Get(), m_SharedBackBuffer[slot].d3d12State, D3D12_RESOURCE_STATE_COMMON);
                postCopy.Add(bbRes.Get(), bbState, D3D12_RESOURCE_STATE_PRESENT);
                postCopy.Flush(m_CmdList.Get());
            }
        }

        const uint64_t nextFrameIndex = m_PresentedFrames.load(std::memory_order_relaxed) + 1u;
        // Periodically refresh monitor Hz (~every 2-3s) so multi-monitor drags or laptop 60Hz<->120Hz switches stay accurate
        if ((nextFrameIndex & 127u) == 0u)
            RefreshMonitorHz();

        const FgRuntimeConfig& cfg = GetCachedRuntimeConfig();
        const uint32_t inSlot = m_ReadyInputSlot;
        const CapturedSlotMeta& meta = m_SlotMeta[inSlot];
        const bool isFsrBackend = (m_Backend->GetType() == FG_BACKEND_FSR);
        const bool renderFitsSwapChain = (meta.renderWidth > 0u && meta.renderHeight > 0u)
            && (meta.renderWidth <= m_UnityDesc1.Width && meta.renderHeight <= m_UnityDesc1.Height);
        const bool dimsMatch = meta.hasDepth && meta.hasMv
            && MatchesViewport(meta)
            && renderFitsSwapChain
            && meta.renderWidth == m_LatestFrameInput.renderWidth
            && meta.renderHeight == m_LatestFrameInput.renderHeight;
        const bool hudlessRequired = (cfg.hudMode == FG_HUD_HUDLESS_DIFF)
            || (cfg.hudMode == FG_HUD_EXPLICIT_UI && !isFsrBackend);
        const bool uiRequired = (cfg.hudMode == FG_HUD_EXPLICIT_UI && isFsrBackend);
        const bool channelsComplete = dimsMatch
            && (!hudlessRequired || meta.hasHudless)
            && (!uiRequired || meta.hasUi);

        if (captured && !channelsComplete)
        {
            if (!dimsMatch)
                ++m_DiagViewportMismatch;
            ++m_DiagFgSkippedChannel;
            m_ForceHistoryResetNextFrame = true;
        }

        const bool allowFgThisFrame = winFocused && !m_WasOccluded && captured && channelsComplete;
        const bool fgExpected = allowFgThisFrame && (cfg.enabled != 0);

        FgFrameInput frameDataCopy = m_LatestFrameInput;
        const bool hadPendingReset = m_ForceHistoryResetNextFrame || (allowFgThisFrame && frameDataCopy.resetHistory != 0);
        if (allowFgThisFrame && m_ForceHistoryResetNextFrame)
            frameDataCopy.resetHistory = 1;

        const uint64_t diagSum = m_DiagColorCopyFail + m_DiagViewportMismatch + m_DiagUiFrameMismatch + m_DiagFgSkippedChannel;
        if (diagSum > m_DiagLastLoggedSum && (nextFrameIndex - m_DiagLastLogFrame) >= 300u)
        {
            m_DiagLastLoggedSum = diagSum;
            m_DiagLastLogFrame  = nextFrameIndex;
            LogWarn("FgProxySwapChain diagnostics (frame %llu): colorCopyFail=%llu viewportMismatch=%llu uiFrameMismatch=%llu fgSkipped=%llu historyResets=%llu",
                static_cast<unsigned long long>(nextFrameIndex),
                static_cast<unsigned long long>(m_DiagColorCopyFail),
                static_cast<unsigned long long>(m_DiagViewportMismatch),
                static_cast<unsigned long long>(m_DiagUiFrameMismatch),
                static_cast<unsigned long long>(m_DiagFgSkippedChannel),
                static_cast<unsigned long long>(m_DiagHistoryResets));
        }

        FgPresentFrameInputs fgIn{};
        fgIn.cmdList                 = m_CmdList.Get();
        fgIn.backBuffer              = bbRes.Get();
        fgIn.hudlessTex              = (allowFgThisFrame && meta.hasHudless) ? &m_HudlessTex[inSlot] : nullptr;
        fgIn.depthTex                = &m_DepthTex[inSlot];
        fgIn.mvTex                   = &m_MvTex[inSlot];
        fgIn.uiTex                   = (allowFgThisFrame && meta.hasUi) ? &m_UiTex[inSlot] : nullptr;
        fgIn.frameData               = allowFgThisFrame ? &frameDataCopy : nullptr;
        fgIn.config                  = &cfg;
        fgIn.displayWidth            = m_UnityDesc1.Width;
        fgIn.displayHeight           = m_UnityDesc1.Height;
        fgIn.backBufferFormat        = StripSrgbFormat(m_UnityDesc1.Format);
        fgIn.frameIndex              = nextFrameIndex;
        fgIn.monitorRefreshHz        = m_MonitorRefreshHz;
        fgIn.baseFps                 = (m_SmoothedFrameMs > 0.01f) ? (1000.0f / m_SmoothedFrameMs) : 0.0f;
        fgIn.effectiveBaseFpsCap     = ComputeEffectiveBaseFpsCap(cfg, fgExpected);
        fgIn.dynamicResolutionActive = allowFgThisFrame && meta.hasDrsActive;

        bool usingExplicitUi = false;
        const bool fgArmed = m_Backend->PrepareFrame(fgIn, usingExplicitUi);
        if (preBlit && !(fgArmed && usingExplicitUi))
        {
            // The recorded D3D12 copy has not executed yet. Replace its source with the full Unity frame.
            CopyVirtualBuffer(slot);
            m_SharedFences.WaitOn12(queue12, m_SharedFences.SignalFrom11(m_D3D11Ctx.Get()));
        }
        if (fgExpected && !fgArmed)
        {
            ++m_BackendSkips;
            m_ForceHistoryResetNextFrame = true;
        }
        if (fgArmed)
        {
            m_ForceHistoryResetNextFrame = false;
            if (frameDataCopy.resetHistory != 0)
                ++m_DiagHistoryResets;
            m_InputSlotLastUsedFrame[inSlot] = fgIn.frameIndex;
            // FSR reuses the oldest released slot after the same four-frame grace
            // period and GPU fence. Keep the larger ring for multi-frame DLSS-G.
            m_WriteInputSlot = (inSlot + 1u) % (isFsrBackend ? kRetireAfter + 1u : kInputSlots);
        }
        else if (hadPendingReset)
        {
            // Keep pending reset latched until a frame is genuinely accepted & armed by the FG backend!
            m_ForceHistoryResetNextFrame = true;
        }

        // Batch-release any retired capture ring slot (4+ frames old, guaranteed finished with Present/DLSS-G 4x MFG)
        // back to D3D12_RESOURCE_STATE_COMMON in a single ResourceBarrier() call and stamp its per-slot release fence.
        // Also roll back inSlot to COMMON if PrepareFrame transitioned it and then returned false on a transient API error!
        uint32_t releasedMask = 0u;
        BarrierBatch<24> releaseBarriers;
        if (!fgArmed && m_InputSlotLastUsedFrame[inSlot] == 0)
        {
            const bool dirty = (m_DepthTex[inSlot].d3d12Res && m_DepthTex[inSlot].d3d12State != D3D12_RESOURCE_STATE_COMMON)
                || (m_MvTex[inSlot].d3d12Res && m_MvTex[inSlot].d3d12State != D3D12_RESOURCE_STATE_COMMON)
                || (m_HudlessTex[inSlot].d3d12Res && m_HudlessTex[inSlot].d3d12State != D3D12_RESOURCE_STATE_COMMON)
                || (m_UiTex[inSlot].d3d12Res && m_UiTex[inSlot].d3d12State != D3D12_RESOURCE_STATE_COMMON);
            if (dirty)
            {
                if (m_DepthTex[inSlot].d3d12Res)   releaseBarriers.Add(m_DepthTex[inSlot].d3d12Res.Get(),   m_DepthTex[inSlot].d3d12State,   D3D12_RESOURCE_STATE_COMMON);
                if (m_MvTex[inSlot].d3d12Res)      releaseBarriers.Add(m_MvTex[inSlot].d3d12Res.Get(),      m_MvTex[inSlot].d3d12State,      D3D12_RESOURCE_STATE_COMMON);
                if (m_HudlessTex[inSlot].d3d12Res) releaseBarriers.Add(m_HudlessTex[inSlot].d3d12Res.Get(), m_HudlessTex[inSlot].d3d12State, D3D12_RESOURCE_STATE_COMMON);
                if (m_UiTex[inSlot].d3d12Res)      releaseBarriers.Add(m_UiTex[inSlot].d3d12Res.Get(),      m_UiTex[inSlot].d3d12State,      D3D12_RESOURCE_STATE_COMMON);
                releasedMask |= (1u << inSlot);
            }
        }
        for (uint32_t s = 0; s < kInputSlots; ++s)
        {
            if ((fgArmed && s == inSlot) || m_InputSlotLastUsedFrame[s] == 0)
                continue;
            if (fgIn.frameIndex >= m_InputSlotLastUsedFrame[s] + kRetireAfter)
            {
                if (m_DepthTex[s].d3d12Res)   releaseBarriers.Add(m_DepthTex[s].d3d12Res.Get(),   m_DepthTex[s].d3d12State,   D3D12_RESOURCE_STATE_COMMON);
                if (m_MvTex[s].d3d12Res)      releaseBarriers.Add(m_MvTex[s].d3d12Res.Get(),      m_MvTex[s].d3d12State,      D3D12_RESOURCE_STATE_COMMON);
                if (m_HudlessTex[s].d3d12Res) releaseBarriers.Add(m_HudlessTex[s].d3d12Res.Get(), m_HudlessTex[s].d3d12State, D3D12_RESOURCE_STATE_COMMON);
                if (m_UiTex[s].d3d12Res)      releaseBarriers.Add(m_UiTex[s].d3d12Res.Get(),      m_UiTex[s].d3d12State,      D3D12_RESOURCE_STATE_COMMON);
                m_InputSlotLastUsedFrame[s] = 0;
                releasedMask |= (1u << s);
            }
        }
        releaseBarriers.Flush(m_CmdList.Get());

        m_UiCapturedForCurrentFrame = false;

        m_CmdList->Close();
        ID3D12CommandList* lists[1] = { m_CmdList.Get() };
        queue12->ExecuteCommandLists(1, lists);

        // Signal per-slot D3D12->D3D11 completion fences (checked 2-3 frames later when each slot wraps around).
        const uint64_t done12 = m_SharedFences.SignalFrom12(queue12);
        m_SharedBbDone12Fence[slot] = done12;
        if (releasedMask != 0u)
        {
            for (uint32_t s = 0; s < kInputSlots; ++s)
            {
                if (releasedMask & (1u << s))
                    m_InputSlotReleaseFence[s] = done12;
            }
        }

        // Ensure ALLOW_TEARING strictly obeys DXGI rules (swapchain has tearing flag, SyncInterval == 0, windowed)
        const bool hasTearing = m_Backend->HasTearingFlag();
        UINT effectiveFlags = flags & ~DXGI_PRESENT_ALLOW_TEARING;
        if (syncInterval == 0 && hasTearing && !m_IsFullscreen)
        {
            effectiveFlags |= DXGI_PRESENT_ALLOW_TEARING;
        }

        hr = m_Backend->Present(syncInterval, effectiveFlags, presentParams);
        if (hr == DXGI_ERROR_INVALID_CALL && (effectiveFlags & DXGI_PRESENT_ALLOW_TEARING))
        {
            BOOL isFs = FALSE;
            if (SUCCEEDED(realSc->GetFullscreenState(&isFs, nullptr)))
                m_IsFullscreen = (isFs != FALSE);
            effectiveFlags &= ~DXGI_PRESENT_ALLOW_TEARING;
            hr = m_Backend->Present(syncInterval, effectiveFlags, presentParams);
            if (m_PresentErrLogCount++ < 10)
                LogWarn("FgProxySwapChain::DoPresent retried without ALLOW_TEARING (fs=%d) -> hr=0x%08X", m_IsFullscreen ? 1 : 0, (uint32_t)hr);
        }

        // Track DXGI occlusion / mode-change recovery (common on exclusive-fullscreen Alt+Tab)
        if (hr == DXGI_STATUS_OCCLUDED)
        {
            if (!m_WasOccluded)
            {
                m_WasOccluded = true;
                m_Backend->OnFocusOrModeReset();
                LogInfo("FgProxySwapChain: Present returned DXGI_STATUS_OCCLUDED; pausing FG until visible");
            }
        }
        else if (SUCCEEDED(hr) && m_WasOccluded)
        {
            m_WasOccluded = false;
            BOOL isFs = FALSE;
            if (SUCCEEDED(realSc->GetFullscreenState(&isFs, nullptr)))
                m_IsFullscreen = (isFs != FALSE);
            RefreshMonitorHz();
            m_Normalizer.InvalidateSrvCache();
            m_Backend->OnFocusOrModeReset();
            LogInfo("FgProxySwapChain: occlusion cleared (fs=%d, hz=%.1f); re-arming FG backend",
                m_IsFullscreen ? 1 : 0, m_MonitorRefreshHz);
        }
        else if (FAILED(hr))
        {
            BOOL isFs = FALSE;
            if (SUCCEEDED(realSc->GetFullscreenState(&isFs, nullptr)))
                m_IsFullscreen = (isFs != FALSE);
            m_Backend->OnFocusOrModeReset();
        }

        if (!m_LoggedFirstPresent)
        {
            m_LoggedFirstPresent = true;
            D3D12_RESOURCE_DESC bbDesc = bbRes->GetDesc();
            LogInfo("FgProxySwapChain: first Present(sync=%u, flags=0x%X, fs=%d, tearing=%d) -> hr=0x%08X (sharedFmt=%d -> bbFmt=%d %llux%u)",
                syncInterval, effectiveFlags, m_IsFullscreen ? 1 : 0, hasTearing ? 1 : 0,
                (uint32_t)hr, (int)m_SharedBackBuffer[slot].format, (int)bbDesc.Format,
                static_cast<unsigned long long>(bbDesc.Width), bbDesc.Height);
        }
        else if (FAILED(hr) && m_PresentErrLogCount++ < 10)
        {
            LogWarn("FgProxySwapChain::DoPresent Present failed (sync=%u, flags=0x%X, fs=%d) -> hr=0x%08X",
                syncInterval, effectiveFlags, m_IsFullscreen ? 1 : 0, (uint32_t)hr);
        }

        // Signal internal D3D12 command allocator ring completion fence
        const uint64_t fVal = ++m_D3D12FenceVal;
        queue12->Signal(m_D3D12Fence.Get(), fVal);
        m_SlotFenceVal[slot] = fVal;

        const bool presentVisibleOk = SUCCEEDED(hr) && hr != DXGI_STATUS_OCCLUDED;
        if (presentVisibleOk)
            m_PresentedFrames.fetch_add(1, std::memory_order_relaxed);
        if (fgArmed && presentVisibleOk)
        {
            m_GeneratedFrames.fetch_add(1, std::memory_order_relaxed);
            m_InactiveFrames          = 0;
            m_BackendInactiveReleased = false;
        }
        else if (cfg.enabled != 0)
        {
            m_InactiveFrames = 0;
        }
        else if (cfg.enabled == 0 && (m_CaptureResourcesAllocated || !m_BackendInactiveReleased))
        {
            // Reclaim shared Depth/MV/HUDLess/UI textures AND idle backend FG context VRAM once all in-flight slots retire
            if (++m_InactiveFrames >= kCmdSlots + 1u)
            {
                // Present already succeeded. A drain failure must not turn it into a retry.
                if (!WaitForD3D12Idle())
                {
                    m_InactiveFrames = 0;
                }
                else
                {
                    if (!m_BackendInactiveReleased)
                    {
                        m_Backend->OnInactiveReleaseResources();
                        m_BackendInactiveReleased = true;
                    }
                    if (m_CaptureResourcesAllocated)
                        ReleaseCaptureResources();
                }
            }
        }

        SampleRates(presentVisibleOk && winFocused, focusRegained || longGapRecovery || fsStateChanged);
        const bool suppressUi = fgArmed && usingExplicitUi && presentVisibleOk && !preBlit;
        m_FgGeneratingNow.store(fgArmed && presentVisibleOk, std::memory_order_relaxed);
        m_ExplicitUiActive.store(suppressUi, std::memory_order_relaxed);
        SetSuppressUnityUiBlitFast(suppressUi);
        m_ActiveHudMode.store(cfg.hudMode, std::memory_order_relaxed);
        m_ActivePacingMode.store(cfg.pacingMode, std::memory_order_relaxed);

        const float effectiveCap = ComputeEffectiveBaseFpsCap(cfg, fgArmed && presentVisibleOk);
        const bool backendHandlesCap = m_Backend->HandlesBaseFpsCap();
        // Avoid competing dual limiters in Dynamic MFG mode (prefer Reflex retry over software host sleep)
        const bool allowHostPacerFallback = !(m_Backend->GetType() == FG_BACKEND_DLSS_G
            && cfg.dlssgDynamicMode == FG_DLSSG_MODE_DYNAMIC
            && m_Backend->IsDynamicMfgSupported());
        const bool capEffectivelyActive = (effectiveCap >= 10.0f) && (backendHandlesCap || allowHostPacerFallback);
        m_ActiveBaseFpsCap.store(capEffectivelyActive ? static_cast<int32_t>(std::lround(effectiveCap)) : 0, std::memory_order_relaxed);
        // Release mutex BEFORE frame-pacing sleep so Main Thread UI / FillStatus queries never stall on Render Thread sleep.
        // On NVIDIA DLSS-G, ReflexOptions::frameLimitUs paces natively pre-simulation when SDK accepted it.
        lock.unlock();
        if (effectiveCap >= 10.0f && !backendHandlesCap && allowHostPacerFallback)
        {
            PaceBaseFrame(effectiveCap);
        }
        else
        {
            m_NextPaceDeadlineQpc = 0;
            SetHighResTimer(false);
        }
        return hr;
    }

    // ==================== COM IUnknown ====================
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::QueryInterface(REFIID riid, void** ppvObject)
    {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown)
            || riid == __uuidof(IDXGIObject)
            || riid == __uuidof(IDXGIDeviceSubObject)
            || riid == __uuidof(IDXGISwapChain)
            || riid == __uuidof(IDXGISwapChain1)
            || riid == __uuidof(IDXGISwapChain2)
            || riid == __uuidof(IDXGISwapChain3)
            || riid == __uuidof(IDXGISwapChain4))
        {
            *ppvObject = static_cast<IDXGISwapChain4*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE FgProxySwapChain::AddRef()  { return m_RefCount.fetch_add(1, std::memory_order_relaxed) + 1; }
    bool FgProxySwapChain::TryAddRef()
    {
        ULONG cur = m_RefCount.load(std::memory_order_acquire);
        while (cur > 0)
        {
            if (m_RefCount.compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel, std::memory_order_acquire))
                return true;
        }
        return false;
    }
    ULONG STDMETHODCALLTYPE FgProxySwapChain::Release()
    {
        ULONG prev = m_RefCount.fetch_sub(1, std::memory_order_acq_rel);
        if (prev == 1)
        {
            // Publish-unpublish protocol: unregister BEFORE deleting so concurrent global readers
            // (UtFg_GetStatus / RenderEventCallback) can NEVER see or revive a destructing object.
            UnregisterActiveSwapChain(this);
            delete this;
            return 0;
        }
        return prev - 1;
    }

    // ==================== IDXGIObject / IDXGIDeviceSubObject ====================
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetPrivateData(REFGUID Name, UINT DataSize, const void* pData)
    {
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetPrivateData(Name, DataSize, pData) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown)
    {
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetPrivateDataInterface(Name, pUnknown) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData)
    {
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->GetPrivateData(Name, pDataSize, pData) : DXGI_ERROR_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetParent(REFIID riid, void** ppParent)
    {
        return m_RealFactory ? m_RealFactory->QueryInterface(riid, ppParent) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetDevice(REFIID riid, void** ppDevice)
    {
        return m_D3D11Device ? m_D3D11Device->QueryInterface(riid, ppDevice) : E_NOINTERFACE;
    }

    // ==================== IDXGISwapChain ====================
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::Present(UINT SyncInterval, UINT Flags)
    {
        return DoPresent(SyncInterval, Flags, nullptr);
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetBuffer(UINT Buffer, REFIID riid, void** ppSurface)
    {
        if (!ppSurface) return E_POINTER;
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (Buffer != 0 || !m_VirtualBackBuffer)
            return DXGI_ERROR_INVALID_CALL;
        return m_VirtualBackBuffer->QueryInterface(riid, ppSurface);
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetFullscreenState(BOOL Fullscreen, IDXGIOutput* pTarget)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Backend || !m_Backend->GetRealSwapChain()) return S_OK;

        // Cleanly disable FG & drain D3D12 before modifying fullscreen state (required by NVIDIA Streamline sl.dlss_g
        // and AMD FFX SwapChain to avoid Present deadlocks or permanently broken interpolation after Alt+Tab).
        m_ExplicitUiActive.store(false, std::memory_order_relaxed);
        SetSuppressUnityUiBlitFast(false);
        m_FgGeneratingNow.store(false, std::memory_order_relaxed);
        m_HasValidFrameInput         = false;
        m_UiCapturedForCurrentFrame  = false;
        m_ForceHistoryResetNextFrame = true;
        if (!WaitForD3D12Idle())
        {
            ID3D12Device* dev12 = m_Backend->GetD3D12Device();
            HRESULT rem = dev12 ? dev12->GetDeviceRemovedReason() : S_OK;
            if (FAILED(rem))
                return rem;
        }
        m_Backend->PreFullscreenChange();

        HRESULT hr = m_Backend->GetRealSwapChain()->SetFullscreenState(Fullscreen, pTarget);
        BOOL actualFs = (SUCCEEDED(hr) && Fullscreen != FALSE) ? TRUE : FALSE;
        if (SUCCEEDED(m_Backend->GetRealSwapChain()->GetFullscreenState(&actualFs, nullptr)))
            m_IsFullscreen = (actualFs != FALSE);
        else if (SUCCEEDED(hr))
            m_IsFullscreen = (Fullscreen != FALSE);
        m_UnityFsDesc.Windowed = !m_IsFullscreen;

        RefreshMonitorHz();
        m_Normalizer.InvalidateSrvCache();
        m_Backend->OnFocusOrModeReset();
        LogInfo("FgProxySwapChain::SetFullscreenState(req=%d -> actual=%d, hr=0x%08X, hz=%.1f)",
            Fullscreen != FALSE ? 1 : 0, m_IsFullscreen ? 1 : 0, (uint32_t)hr, m_MonitorRefreshHz);
        return hr;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Backend || !m_Backend->GetRealSwapChain())
        {
            if (pFullscreen) *pFullscreen = FALSE;
            if (ppTarget) *ppTarget = nullptr;
            return S_OK;
        }
        return m_Backend->GetRealSwapChain()->GetFullscreenState(pFullscreen, ppTarget);
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc)
    {
        if (!pDesc) return E_POINTER;
        std::lock_guard<std::mutex> lock(m_Mutex);
        std::memset(pDesc, 0, sizeof(*pDesc));
        pDesc->BufferDesc.Width   = m_UnityDesc1.Width;
        pDesc->BufferDesc.Height  = m_UnityDesc1.Height;
        pDesc->BufferDesc.Format  = m_UnityDesc1.Format;
        pDesc->SampleDesc         = m_UnityDesc1.SampleDesc;
        pDesc->BufferUsage        = m_UnityDesc1.BufferUsage;
        pDesc->BufferCount        = m_UnityDesc1.BufferCount;
        pDesc->OutputWindow       = m_Hwnd;
        pDesc->Windowed           = m_HasFsDesc ? m_UnityFsDesc.Windowed : TRUE;
        pDesc->SwapEffect         = m_UnityDesc1.SwapEffect;
        pDesc->Flags              = m_UnityDesc1.Flags;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::ResizeBuffers(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Backend || !m_Backend->GetRealSwapChain())
            return E_FAIL;

        UINT w = Width;
        UINT h = Height;
        if (w == 0 || h == 0)
        {
            RECT rc{};
            GetClientRect(m_Hwnd, &rc);
            const LONG cw = rc.right - rc.left;
            const LONG ch = rc.bottom - rc.top;
            // Keep previous valid dimensions when minimized (GetClientRect returns 0x0 during Alt+Tab)
            if (w == 0) w = (cw > 0) ? static_cast<UINT>(cw) : std::max<UINT>(1u, m_UnityDesc1.Width);
            if (h == 0) h = (ch > 0) ? static_cast<UINT>(ch) : std::max<UINT>(1u, m_UnityDesc1.Height);
        }
        DXGI_FORMAT fmt = (NewFormat == DXGI_FORMAT_UNKNOWN) ? m_UnityDesc1.Format : NewFormat;

        LogInfo("FgProxySwapChain::ResizeBuffers -> %ux%u fmt=%d", w, h, (int)fmt);
        m_ExplicitUiActive.store(false, std::memory_order_relaxed);
        SetSuppressUnityUiBlitFast(false);
        m_FgGeneratingNow.store(false, std::memory_order_relaxed);
        m_HasValidFrameInput         = false;
        m_UiCapturedForCurrentFrame  = false;
        m_ForceHistoryResetNextFrame = true;

        if (!WaitForD3D12Idle())
        {
            ID3D12Device* dev12 = m_Backend->GetD3D12Device();
            HRESULT rem = dev12 ? dev12->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED;
            LogError("FgProxySwapChain::ResizeBuffers aborted: D3D12 GPU did not drain (reason=0x%08X)", (uint32_t)rem);
            return FAILED(rem) ? rem : DXGI_ERROR_DEVICE_REMOVED;
        }
        for (uint32_t i = 0; i < kCmdSlots; ++i)
            m_SharedBbDone12Fence[i] = 0;
        m_LastSample = {};
        m_Metrics = { sizeof(FgMetrics) };
        m_LoggedFirstPresent    = false;
        m_LoggedFirstCapture    = false;
        m_Backend->PreResize(w, h, fmt);

        ReleaseCaptureResources();
        for (uint32_t i = 0; i < kCmdSlots; ++i)
            m_SharedBackBuffer[i].Reset();
        ClearActiveTypelessBackBuffer(m_VirtualBackBuffer.Get());
        m_VirtualBackBuffer.Reset();

        UINT realFlags = SwapChainFlags & ~(DXGI_SWAP_CHAIN_FLAG_NONPREROTATED
            | DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE
            | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
            | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
        if (m_Backend->HasTearingFlag())
            realFlags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        if (m_Backend->HasWaitableObjectFlag())
            realFlags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        const UINT minBuffers = (m_Backend && m_Backend->GetType() == FG_BACKEND_DLSS_G) ? 4u : 3u;
        UINT realCount = (BufferCount == 0) ? 0 : std::max<UINT>(BufferCount, minBuffers);
        HRESULT hr = m_Backend->GetRealSwapChain()->ResizeBuffers(realCount, w, h, StripSrgbFormat(fmt), realFlags);
        if (FAILED(hr))
        {
            LogError("FgProxySwapChain::ResizeBuffers real swapchain failed hr=0x%08X; restoring previous virtual backbuffer & backend context", (uint32_t)hr);
            EnsureVirtualBackBuffer(m_UnityDesc1.Width, m_UnityDesc1.Height, m_UnityDesc1.Format);
            m_Backend->PostResize(m_UnityDesc1.Width, m_UnityDesc1.Height, m_UnityDesc1.Format);
            m_Backend->OnFocusOrModeReset();
            return hr;
        }

        m_UnityDesc1.Width  = w;
        m_UnityDesc1.Height = h;
        m_UnityDesc1.Format = fmt;
        if (BufferCount != 0) m_UnityDesc1.BufferCount = BufferCount;
        m_UnityDesc1.Flags  = SwapChainFlags & ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        if (!EnsureVirtualBackBuffer(w, h, fmt))
            return E_OUTOFMEMORY;

        m_Backend->PostResize(w, h, fmt);
        RefreshMonitorHz();
        BOOL isFs = FALSE;
        if (SUCCEEDED(m_Backend->GetRealSwapChain()->GetFullscreenState(&isFs, nullptr)))
            m_IsFullscreen = (isFs != FALSE);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::ResizeTarget(const DXGI_MODE_DESC* pNewTargetParameters)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->ResizeTarget(pNewTargetParameters) : S_OK;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetContainingOutput(IDXGIOutput** ppOutput)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->GetContainingOutput(ppOutput) : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetFrameStatistics(DXGI_FRAME_STATISTICS* pStats)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->GetFrameStatistics(pStats) : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetLastPresentCount(UINT* pLastPresentCount)
    {
        if (!pLastPresentCount) return E_POINTER;
        *pLastPresentCount = static_cast<UINT>(m_PresentedFrames.load(std::memory_order_relaxed));
        return S_OK;
    }

    // ==================== IDXGISwapChain1..4 ====================
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc)
    {
        if (!pDesc) return E_POINTER;
        std::lock_guard<std::mutex> lock(m_Mutex);
        *pDesc = m_UnityDesc1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc)
    {
        if (!pDesc) return E_POINTER;
        std::lock_guard<std::mutex> lock(m_Mutex);
        *pDesc = m_UnityFsDesc;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetHwnd(HWND* pHwnd)
    {
        if (!pHwnd) return E_POINTER;
        *pHwnd = m_Hwnd;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetCoreWindow(REFIID refiid, void** ppUnk) { (void)refiid; if (ppUnk) *ppUnk = nullptr; return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE FgProxySwapChain::Present1(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pPresentParameters)
    {
        return DoPresent(SyncInterval, PresentFlags, pPresentParameters);
    }

    BOOL    STDMETHODCALLTYPE FgProxySwapChain::IsTemporaryMonoSupported() { return FALSE; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) { if (ppRestrictToOutput) *ppRestrictToOutput = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetBackgroundColor(const DXGI_RGBA* pColor) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetBackgroundColor(pColor) : S_OK; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetBackgroundColor(DXGI_RGBA* pColor) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->GetBackgroundColor(pColor) : E_FAIL; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetRotation(DXGI_MODE_ROTATION Rotation) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetRotation(Rotation) : S_OK; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetRotation(DXGI_MODE_ROTATION* pRotation) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->GetRotation(pRotation) : E_FAIL; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetSourceSize(UINT Width, UINT Height) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetSourceSize(Width, Height) : S_OK; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetSourceSize(UINT* pWidth, UINT* pHeight) { if (pWidth) *pWidth = m_UnityDesc1.Width; if (pHeight) *pHeight = m_UnityDesc1.Height; return S_OK; }
    // Isolate Unity's frame-latency & waitable-object calls from AMD FFX / NVIDIA Streamline internal swapchains:
    // NEVER leak FFX's or Streamline's waitable semaphore handle to Unity (prevents double-decrement deadlocks when
    // CS2 or any mod lowers QualitySettings.maxQueuedFrames, e.g. 2 -> 1).
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetMaximumFrameLatency(UINT MaxLatency)
    {
        if (MaxLatency == 0u || MaxLatency > 16u)
            return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_UnityMaxFrameLatency = MaxLatency;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetMaximumFrameLatency(UINT* pMaxLatency)
    {
        if (!pMaxLatency)
            return E_POINTER;
        std::lock_guard<std::mutex> lock(m_Mutex);
        *pMaxLatency = m_UnityMaxFrameLatency;
        return S_OK;
    }
    HANDLE STDMETHODCALLTYPE FgProxySwapChain::GetFrameLatencyWaitableObject()
    {
        return nullptr;
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetMatrixTransform(const DXGI_MATRIX_3X2_F* pMatrix) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetMatrixTransform(pMatrix) : S_OK; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::GetMatrixTransform(DXGI_MATRIX_3X2_F* pMatrix) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->GetMatrixTransform(pMatrix) : E_FAIL; }
    UINT    STDMETHODCALLTYPE FgProxySwapChain::GetCurrentBackBufferIndex() { return 0; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace, UINT* pColorSpaceSupport) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->CheckColorSpaceSupport(ColorSpace, pColorSpaceSupport) : E_FAIL; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace) { return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetColorSpace1(ColorSpace) : S_OK; }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::ResizeBuffers1(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue)
    {
        (void)pCreationNodeMask;
        (void)ppPresentQueue;
        return ResizeBuffers(BufferCount, Width, Height, Format, SwapChainFlags);
    }
    HRESULT STDMETHODCALLTYPE FgProxySwapChain::SetHDRMetaData(DXGI_HDR_METADATA_TYPE Type, UINT Size, void* pMetaData)
    {
        return m_Backend && m_Backend->GetRealSwapChain() ? m_Backend->GetRealSwapChain()->SetHDRMetaData(Type, Size, pMetaData) : S_OK;
    }
}
