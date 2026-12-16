#pragma once

#include "FgBackend.h"
#include "../sdk/streamline/include/sl.h"
#include "../sdk/streamline/include/sl_core_api.h"
#include "../sdk/streamline/include/sl_dlss_g.h"
#include "../sdk/streamline/include/sl_reflex.h"
#include "../sdk/streamline/include/sl_pcl.h"

#include <atomic>
#include <mutex>
#include <string>

namespace utfg
{
    class FgBackendDlss final : public IFgBackend
    {
    public:
        FgBackendDlss() = default;
        ~FgBackendDlss() override { Shutdown(); }

        FgBackendType GetType() const override { return FG_BACKEND_DLSS_G; }
        const char*   GetVersionString() const override { return m_VersionStr.c_str(); }
        int32_t       GetMaxMultiplier() const override { return m_MaxMultiplier; }
        bool          IsDynamicMfgSupported() const override { return m_DynamicMfgSupported; }
        bool          HandlesBaseFpsCap() const override
        {
            return m_LastFgEnabled.load(std::memory_order_relaxed)
                && m_slReflexSetOptions != nullptr
                && m_slReflexSleep != nullptr
                && m_ReflexCapAccepted.load(std::memory_order_relaxed)
                && m_AcceptedReflexLimitUs.load(std::memory_order_relaxed) > 0u;
        }

        bool Initialize(const FgBackendInitParams& params) override;
        void Shutdown() override;

        ID3D12Device*       GetD3D12Device() const override { return m_NativeDevice.Get(); }
        ID3D12CommandQueue* GetD3D12Queue() const override { return m_Queue.Get(); }
        IDXGISwapChain4*    GetRealSwapChain() const override { return m_SwapChain.Get(); }
        bool                HasTearingFlag() const override { return m_HasTearingFlag; }
        bool                HasWaitableObjectFlag() const override { return m_HasWaitableObjectFlag; }

        void OnMainThreadFrameStart(uint64_t frameIndex) override;
        void OnRenderSubmitPhase(int32_t phase) override;

        void PreResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat) override;
        bool PostResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat) override;
        void PreFullscreenChange() override;
        void OnFocusOrModeReset() override;

        bool PrepareFrame(const FgPresentFrameInputs& in, bool& outUsingExplicitUi) override;
        HRESULT Present(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams) override;

        const char* GetLastError() const override { return m_LastError.c_str(); }
        bool        ReportsActualGeneratedFrames() const override { return true; }
        uint64_t    GetActualGeneratedFrames() const override { return m_ActualGeneratedFrames.load(std::memory_order_relaxed); }
        float       GetMeasuredMultiplier() const override { return m_MeasuredMultiplier.load(std::memory_order_relaxed); }
        uint64_t    GetLastTelemetrySampleFrame() const override { return m_LastTelemetrySampleFrame.load(std::memory_order_relaxed); }

    private:
#ifdef UT_FG_UNIT_TEST
        friend struct DlssTestAccess;
#endif
        bool LoadStreamline(const std::wstring& fgDir);
        bool DrainQueue();
        void DisableDlssgForSkip(const sl::ViewportHandle& vp, bool retainResources);
        void AccumulateDlssgState(const sl::DLSSGState& state, uint32_t hostFramesSinceLastQuery, uint64_t currentPresentFrame);
        void HardResetDlssg(const char* reason);
        static void SlLogCallback(sl::LogType type, const char* msg);
        static void SlApiErrorCallback(const sl::APIError& err);

        HMODULE                      m_SlMod                 = nullptr;
        PFun_slInit*                 m_slInit                = nullptr;
        PFun_slShutdown*             m_slShutdown            = nullptr;
        PFun_slIsFeatureSupported*   m_slIsFeatureSupported  = nullptr;
        PFun_slSetD3DDevice*         m_slSetD3DDevice        = nullptr;
        PFun_slUpgradeInterface*     m_slUpgradeInterface    = nullptr;
        PFun_slGetNewFrameToken*     m_slGetNewFrameToken    = nullptr;
        PFun_slSetConstants*         m_slSetConstants        = nullptr;
        PFun_slSetTagForFrame*       m_slSetTagForFrame      = nullptr;
        PFun_slGetFeatureFunction*   m_slGetFeatureFunction  = nullptr;
        PFun_slGetFeatureVersion*    m_slGetFeatureVersion   = nullptr;
        PFun_slFreeResources*        m_slFreeResources       = nullptr;

        PFun_slDLSSGSetOptions*      m_slDLSSGSetOptions     = nullptr;
        PFun_slDLSSGGetState*        m_slDLSSGGetState       = nullptr;
        PFun_slReflexSetOptions*     m_slReflexSetOptions    = nullptr;
        PFun_slReflexSleep*          m_slReflexSleep         = nullptr;
        PFun_slPCLSetOptions*        m_slPCLSetOptions       = nullptr;
        PFun_slPCLSetMarker*         m_slPCLSetMarker        = nullptr;

        bool                         m_SlInitialized         = false;
        bool                         m_HasTearingFlag        = false;
        bool                         m_HasWaitableObjectFlag = false;
        ComPtr<ID3D12Device>         m_NativeDevice; // Raw native D3D12 device for cross-API interop (OpenSharedHandle/CreateFence/CL)
        ComPtr<ID3D12Device>         m_Device;       // Streamline-upgraded proxy D3D12 device
        ComPtr<ID3D12CommandQueue>   m_Queue;
        ComPtr<IDXGISwapChain4>      m_SwapChain;
        ComPtr<IDXGIFactory4>        m_UpgradedFactory;
        ComPtr<ID3D12Fence>          m_DrainFence;
        HANDLE                       m_DrainEvent            = nullptr;
        uint64_t                     m_DrainFenceVal         = 0;

        static constexpr uint32_t    kTokenQueueSize         = 6;
        static constexpr uint32_t    kPostFocusCooldown      = 12;
        static constexpr uint32_t    kPostResizeCooldown     = 6;
        static constexpr uint32_t    kMaxHardRecoveries      = 3;

        struct PendingFrameToken
        {
            uint64_t        frameIndex   = 0;
            sl::FrameToken* token        = nullptr;
            bool            simEndMarked = false;
        };

        uint32_t                     m_Width                 = 0;
        uint32_t                     m_Height                = 0;
        DXGI_FORMAT                  m_Format                = DXGI_FORMAT_R8G8B8A8_UNORM;
        uint32_t                     m_BufferCount           = 3;
        int32_t                      m_MaxMultiplier         = 2;
        bool                         m_DynamicMfgSupported   = false;
        uint32_t                     m_FrameCounter          = 0;
        PendingFrameToken            m_TokenQueue[kTokenQueueSize]{};
        uint32_t                     m_TokenHead             = 0;
        uint32_t                     m_TokenCount            = 0;
        sl::FrameToken*              m_PresentToken          = nullptr;
        struct CachedDlssgOpts
        {
            sl::DLSSGMode mode              = sl::DLSSGMode::eOff;
            uint32_t      numFramesToGen    = 0;
            bool          drsEnabled        = false;
            uint32_t      dynamicResWidth   = 0;
            uint32_t      dynamicResHeight  = 0;
            uint32_t      mvecDepthWidth    = 0;
            uint32_t      mvecDepthHeight   = 0;
            uint32_t      colorWidth        = 0;
            uint32_t      colorHeight       = 0;
            uint32_t      colorFmt          = 0;
            uint32_t      hudLessFmt        = 0;
            uint32_t      uiFmt             = 0;
            bool          useUiRecomp       = false;
            float         dynamicTargetFps  = 0.0f;

            bool Equals(const CachedDlssgOpts& o) const
            {
                return mode == o.mode
                    && numFramesToGen == o.numFramesToGen
                    && drsEnabled == o.drsEnabled
                    && dynamicResWidth == o.dynamicResWidth
                    && dynamicResHeight == o.dynamicResHeight
                    && mvecDepthWidth == o.mvecDepthWidth
                    && mvecDepthHeight == o.mvecDepthHeight
                    && colorWidth == o.colorWidth
                    && colorHeight == o.colorHeight
                    && colorFmt == o.colorFmt
                    && hudLessFmt == o.hudLessFmt
                    && uiFmt == o.uiFmt
                    && useUiRecomp == o.useUiRecomp
                    && dynamicTargetFps == o.dynamicTargetFps;
            }
        };

        std::atomic<bool>            m_LastFgEnabled{ false };
        bool                         m_DlssgEverConfigured    = false;
        bool                         m_HasCachedOpts          = false;
        CachedDlssgOpts              m_CachedOpts{};
        bool                         m_DrsAutoDetected        = false;
        uint32_t                     m_DrsLatchedOptWidth     = 0;
        uint32_t                     m_DrsLatchedOptHeight    = 0;
        uint32_t                     m_LastRenderWidth        = 0;
        uint32_t                     m_LastRenderHeight       = 0;
        uint64_t                     m_LastConsumedFrameIndex = 0;
        bool                         m_PrevHadExplicitUiTag   = false;
        bool                         m_PrevHadHudlessTag      = false;

        // Reflex base-FPS cap ownership: separate requested vs SDK-accepted state with rate-limited retries
        int32_t                      m_RequestedReflexMode    = -1;
        uint32_t                     m_RequestedReflexLimitUs = UINT32_MAX;
        std::atomic<uint32_t>        m_AcceptedReflexLimitUs{ 0u };
        std::atomic<bool>            m_ReflexCapAccepted{ false };
        uint32_t                     m_ReflexRetryCooldown    = 0;

        uint32_t                     m_ForceResetFrames       = 0;
        uint32_t                     m_RearmCooldownFrames    = 0;
        uint32_t                     m_HostFramesSinceGetState = 0;
        uint32_t                     m_SilentDropStreak       = 0;
        uint32_t                     m_HardRecoveryAttempts   = 0;
        bool                         m_PostFocusVerifyPending = false;
        bool                         m_HasPrevWatchdogCam     = false;
        bool                         m_WindowCameraMoved      = false;
        float                        m_PrevWatchdogPos[3]{};
        float                        m_PrevWatchdogFwd[3]{};

        // Diagnostic rejection / mismatch counters (logged on Shutdown when non-zero)
        uint64_t                     m_DiagTokenMismatch      = 0;
        uint64_t                     m_DiagSetConstantsFail   = 0;
        uint64_t                     m_DiagSetTagFail         = 0;
        uint64_t                     m_DiagSetOptionsFail     = 0;
        uint64_t                     m_DiagReflexSetFail      = 0;

        std::atomic<uint64_t>        m_ActualGeneratedFrames{ 0 };
        std::atomic<float>           m_MeasuredMultiplier{ 0.0f };
        std::atomic<uint64_t>        m_LastTelemetrySampleFrame{ 0 };
        std::mutex                   m_TokenMutex;

        std::string                  m_VersionStr            = "DLSS-G";
        std::string                  m_LastError;
    };
}
