#pragma once

#include "../include/FgBridgeApi.h"
#include "FgBackend.h"
#include "FgSharedResources.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>

namespace utfg
{
    class FgProxySwapChain final : public IDXGISwapChain4
    {
    public:
        // 4 command/backbuffer slots + 6 input slots prevent WaitForSlotFence CPU stalls when NVIDIA DLSS-G 3x/4x
        // MFG raises SetMaximumFrameLatency to 4-6 for flip-metering overlap.
        static constexpr uint32_t kCmdSlots   = 4;
        static constexpr uint32_t kInputSlots = 6;

        FgProxySwapChain();
        ~FgProxySwapChain();

        bool Initialize(
            ID3D11Device* d3d11Device,
            IDXGIFactory4* realFactory,
            HWND hwnd,
            const DXGI_SWAP_CHAIN_DESC1& desc1,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc,
            FgBackendType preferredBackend,
            bool allowAsyncCompute,
            const std::wstring& fgDir);

        // Called strictly on Unity's Render Thread via CommandBuffer.IssuePluginEventAndData
        void CaptureUnityFrameOnRenderThread(const FgFrameInput& input, uint32_t packetFlags = 0u);

        // Called on main thread at start of frame (for Reflex / PCL)
        void OnMainThreadFrameStart(uint64_t frameIndex);

        // Called on main thread around camera rendering (phase 0 = SimEnd+RenderSubmitStart, 1 = RenderSubmitEnd)
        void OnRenderSubmitPhase(int32_t phase);

        // Live state queries for C# Options UI
        void FillStatus(FgStatus& status) const;
        void FillMetrics(FgMetrics& out) const;
        bool ShouldSuppressUnityUiBlit() const;

        // IUnknown
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
        ULONG   STDMETHODCALLTYPE AddRef() override;
        ULONG   STDMETHODCALLTYPE Release() override;
        // Race-free ref acquisition from global pointer (returns false once refcount has reached 0)
        bool    TryAddRef();

        // IDXGIObject
        HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) override;
        HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) override;
        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) override;
        HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override;

        // IDXGIDeviceSubObject
        HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppDevice) override;

        // IDXGISwapChain
        HRESULT STDMETHODCALLTYPE Present(UINT SyncInterval, UINT Flags) override;
        HRESULT STDMETHODCALLTYPE GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) override;
        HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL Fullscreen, IDXGIOutput* pTarget) override;
        HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget) override;
        HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) override;
        HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) override;
        HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* pNewTargetParameters) override;
        HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** ppOutput) override;
        HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* pStats) override;
        HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) override;

        // IDXGISwapChain1
        HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) override;
        HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) override;
        HRESULT STDMETHODCALLTYPE GetHwnd(HWND* pHwnd) override;
        HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID refiid, void** ppUnk) override;
        HRESULT STDMETHODCALLTYPE Present1(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pPresentParameters) override;
        BOOL    STDMETHODCALLTYPE IsTemporaryMonoSupported() override;
        HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) override;
        HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* pColor) override;
        HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* pColor) override;
        HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION Rotation) override;
        HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* pRotation) override;

        // IDXGISwapChain2
        HRESULT STDMETHODCALLTYPE SetSourceSize(UINT Width, UINT Height) override;
        HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* pWidth, UINT* pHeight) override;
        HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT MaxLatency) override;
        HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) override;
        HANDLE  STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override;
        HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* pMatrix) override;
        HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* pMatrix) override;

        // IDXGISwapChain3
        UINT    STDMETHODCALLTYPE GetCurrentBackBufferIndex() override;
        HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace, UINT* pColorSpaceSupport) override;
        HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace) override;
        HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue) override;

        // IDXGISwapChain4
        HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE Type, UINT Size, void* pMetaData) override;

    private:
        bool    CreateD3D12CommandResources();
        bool    EnsureVirtualBackBuffer(uint32_t width, uint32_t height, DXGI_FORMAT requestedFmt);
        void    ReleaseCaptureResources();
        void    RefreshMonitorHz();
        bool    IsWindowRenderableAndFocused() const;
        float   ComputeEffectiveBaseFpsCap(const FgRuntimeConfig& cfg, bool fgActive) const;
        void    PaceBaseFrame(float targetFps);
        void    SetHighResTimer(bool enable);
        bool    WaitForD3D12Idle();
        bool    WaitForSlotFence(uint32_t slot);
        const FgRuntimeConfig& GetCachedRuntimeConfig();
        HRESULT DoPresent(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams);

        std::atomic<ULONG>              m_RefCount{ 1 };
        mutable std::mutex              m_Mutex;

        ComPtr<ID3D11Device>            m_D3D11Device;
        ComPtr<ID3D11DeviceContext>     m_D3D11Ctx;
        ComPtr<IDXGIFactory4>           m_RealFactory;
        HWND                            m_Hwnd = nullptr;
        DWORD                           m_OwnPid = 0;
        bool                            m_WindowFocused = true;
        bool                            m_WasOccluded = false;
        std::atomic<bool>               m_UnityFocusLost{ false };
        std::atomic<bool>               m_UnityFocusRegainPending{ false };

        DXGI_SWAP_CHAIN_DESC1           m_UnityDesc1{};
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC m_UnityFsDesc{};
        bool                            m_HasFsDesc = false;
        bool                            m_AllowTearing = false;
        bool                            m_IsFullscreen = false;
        UINT                            m_UnityMaxFrameLatency = 2u;

        std::unique_ptr<IFgBackend>     m_Backend;
        bool                            m_FsrSupported   = false;
        bool                            m_DlssgSupported = false;
        std::string                     m_GpuName;

        // D3D12 command list ring (quad-buffered, zero single-allocator race!)
        ComPtr<ID3D12CommandAllocator>    m_CmdAlloc[kCmdSlots];
        ComPtr<ID3D12GraphicsCommandList> m_CmdList;
        ComPtr<ID3D12Fence>               m_D3D12Fence;
        HANDLE                            m_D3D12FenceEvent = nullptr;
        uint64_t                          m_D3D12FenceVal   = 0;
        uint64_t                          m_SlotFenceVal[kCmdSlots]{};
        uint32_t                          m_CurSlot         = 0;

        // Shared D3D11 <-> D3D12 backbuffers (quad-buffered for zero D3D11<->D3D12 copy serialization bubble) & fences
        ComPtr<ID3D11Texture2D>         m_VirtualBackBuffer;               // Local (non-shared) D3D11 texture returned by GetBuffer(0) to Unity
        SharedTexture                   m_SharedBackBuffer[kCmdSlots];     // Concrete non-sRGB non-RT shared bridge textures (matches D3D12 SwapChain fmt)
        uint64_t                        m_SharedBbDone12Fence[kCmdSlots]{};// D3D12->D3D11 fence per shared backbuffer slot (3 frames old on reuse)
        SharedFencePair                 m_SharedFences;
        D3D11Normalizer                 m_Normalizer;

        struct CapturedSlotMeta
        {
            uint64_t captureFrameIndex = 0;
            uint32_t renderWidth       = 0;
            uint32_t renderHeight      = 0;
            uint32_t displayWidth      = 0;
            uint32_t displayHeight     = 0;
            uint32_t swapChainWidth    = 0;
            uint32_t swapChainHeight   = 0;
            bool     hasDepth          = false;
            bool     hasMv             = false;
            bool     hasHudless        = false;
            bool     hasUi             = false;
            bool     preBlitSaved     = false;
            bool     hasDrsActive      = false;
        };

        bool MatchesViewport(const CapturedSlotMeta& meta) const;
        void CopyVirtualBuffer(uint32_t slot);
        void SampleRates(bool visible, bool restart);
        static constexpr uint32_t kRetireAfter = 4;
        static_assert(kRetireAfter + 1 <= kInputSlots);

        // Ring-buffered normalized 3D scene inputs captured on Unity Render Thread (5 for FSR, 6 for DLSS-G)
        SharedTexture                   m_HudlessTex[kInputSlots];
        SharedTexture                   m_DepthTex[kInputSlots];
        SharedTexture                   m_MvTex[kInputSlots];
        SharedTexture                   m_UiTex[kInputSlots];
        CapturedSlotMeta                m_SlotMeta[kInputSlots]{};
        uint64_t                        m_InputSlotLastUsedFrame[kInputSlots]{};
        uint64_t                        m_InputSlotReleaseFence[kInputSlots]{};
        uint32_t                        m_WriteInputSlot   = 0;
        uint32_t                        m_ReadyInputSlot   = 0;
        uint32_t                        m_DepthMvCapWidth  = 0;
        uint32_t                        m_DepthMvCapHeight = 0;
        bool                            m_HasValidFrameInput = false;
        bool                            m_UiCapturedForCurrentFrame = false;
        bool                            m_ForceHistoryResetNextFrame = false;
        bool                            m_CaptureResourcesAllocated = false;
        bool                            m_BackendInactiveReleased   = false;
        uint32_t                        m_InactiveFrames   = 0;
        FgFrameInput                    m_LatestFrameInput{};
        FgRuntimeConfig                 m_CachedCfg{};
        uint32_t                        m_CachedCfgVer     = 0;
        bool                            m_LoggedFirstPresent = false;
        bool                            m_LoggedFirstCapture = false;
        uint32_t                        m_PresentErrLogCount = 0;

        // Lightweight diagnostic counters for skip/mismatch/reset attribution (logged only when non-zero)
        uint64_t                        m_DiagColorCopyFail    = 0;
        uint64_t                        m_DiagViewportMismatch = 0;
        uint64_t                        m_DiagUiFrameMismatch  = 0;
        uint64_t                        m_DiagFgSkippedChannel = 0;
        uint64_t                        m_DiagHistoryResets    = 0;
        uint64_t                        m_DiagLastLoggedSum    = 0;
        uint64_t                        m_DiagLastLogFrame     = 0;

        uint64_t m_BackendSkips = 0;
        FgMetrics m_Metrics{ sizeof(FgMetrics) };
        std::chrono::steady_clock::time_point m_WindowStart{}, m_LastSample{};
        uint64_t m_WindowGenerated = 0;
        float m_Intervals[2048]{};
        uint32_t m_NumIntervals = 0;

        // Live telemetry
        std::atomic<bool>               m_FgGeneratingNow{ false };
        std::atomic<bool>               m_ExplicitUiActive{ false };
        std::atomic<int32_t>            m_ActiveHudMode{ FG_HUD_HUDLESS_DIFF };
        std::atomic<int32_t>            m_ActivePacingMode{ FG_PACING_CS2_ANTI_STALL };
        std::atomic<int32_t>            m_ActiveBaseFpsCap{ 0 };
        std::atomic<uint64_t>           m_PresentedFrames{ 0 };
        std::atomic<uint64_t>           m_GeneratedFrames{ 0 };
        std::chrono::steady_clock::time_point m_LastPresentTime{};
        float                           m_SmoothedFrameMs = 16.666f;
        float                           m_MonitorRefreshHz = 60.0f;
        int64_t                         m_QpcFreq = 0;
        int64_t                         m_NextPaceDeadlineQpc = 0;
        HANDLE                          m_PaceTimer = nullptr;
        bool                            m_PaceTimerTried = false;
        bool                            m_HighResTimerActive = false;
    };
}
