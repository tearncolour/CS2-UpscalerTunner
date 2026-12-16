#pragma once

#include "FgBackend.h"
#include "../sdk/ffx/api/include/ffx_api.h"
#include "../sdk/ffx/framegeneration/include/ffx_framegeneration.h"
#include "../sdk/ffx/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"

#include <atomic>
#include <mutex>
#include <string>

namespace utfg
{
    class FgBackendFsr final : public IFgBackend
    {
    public:
        FgBackendFsr() = default;
        ~FgBackendFsr() override { Shutdown(); }

        FgBackendType GetType() const override { return FG_BACKEND_FSR; }
        const char*   GetVersionString() const override { return m_VersionStr.c_str(); }
        int32_t       GetMaxMultiplier() const override { return 2; }

        bool Initialize(const FgBackendInitParams& params) override;
        void Shutdown() override;

        ID3D12Device*       GetD3D12Device() const override { return m_Device.Get(); }
        ID3D12CommandQueue* GetD3D12Queue() const override { return m_Queue.Get(); }
        IDXGISwapChain4*    GetRealSwapChain() const override { return m_SwapChain.Get(); }
        bool                HasTearingFlag() const override { return m_HasTearingFlag; }

        void PreResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat) override;
        bool PostResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat) override;
        void PreFullscreenChange() override;
        void OnFocusOrModeReset() override;
        void OnInactiveReleaseResources() override;

        bool PrepareFrame(const FgPresentFrameInputs& in, bool& outUsingExplicitUi) override;
        HRESULT Present(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams) override;

        const char* GetLastError() const override { return m_LastError.c_str(); }
        bool        ReportsActualGeneratedFrames() const override { return true; }
        uint64_t    GetActualGeneratedFrames() const override { return m_ActualGeneratedFrames.load(std::memory_order_relaxed); }

    private:
        bool LoadFfxLoader(const std::wstring& fgDir);
        bool QueryAvailableProviderVersion();
        bool CreateFrameGenContext(uint32_t width, uint32_t height, DXGI_FORMAT backBufferFormat, bool allowAsync);
        void DestroyFrameGenContext();
        bool UnregisterUi();
        void DisableGeneration(uint64_t fid);
        bool AbortPrepare(const char* stage, ffxReturnCode_t rc);
        void WaitForFfxPresents();
        void ApplyFramePacingTuning(int32_t pacingMode);

        static ffxReturnCode_t FrameGenDispatchCallback(ffxDispatchDescFrameGeneration* params, void* pUserCtx);
        static void FfxMessageCallback(uint32_t type, const wchar_t* message);

        HMODULE              m_LoaderMod     = nullptr;
        PfnFfxCreateContext  m_FfxCreate     = nullptr;
        PfnFfxDestroyContext m_FfxDestroy    = nullptr;
        PfnFfxConfigure      m_FfxConfigure  = nullptr;
        PfnFfxQuery          m_FfxQuery      = nullptr;
        PfnFfxDispatch       m_FfxDispatch   = nullptr;

        ComPtr<ID3D12Device>       m_Device;
        ComPtr<ID3D12CommandQueue> m_Queue;
        ComPtr<IDXGISwapChain4>    m_SwapChain;

        ffxContext  m_SwapChainCtx  = nullptr;
        ffxContext  m_FrameGenCtx   = nullptr;

        uint32_t    m_Width         = 0;
        uint32_t    m_Height        = 0;
        DXGI_FORMAT m_Format        = DXGI_FORMAT_R8G8B8A8_UNORM;
        bool        m_AllowAsync    = true;
        bool        m_HasTearingFlag = false;
        bool        m_LastReset     = true;
        uint64_t    m_FfxFrameId        = 0;
        uint32_t    m_ContextGen        = 0;
        bool        m_UiRegistered      = false;
        std::atomic<bool> m_DispatchFailed{ false };
        uint32_t    m_PrepareErrors = 0;
        bool        m_FfxFgActive       = false;
        bool        m_LastUiPremul      = true;
        int32_t     m_LastPacingMode    = -1;
        uint32_t    m_RearmCooldownFrames = 0;
        bool        m_HadContextBeforeResize = false;
        uint32_t    m_ContextCreateFailCooldown = 0;
        ID3D12Resource* m_LastUiResPtr  = nullptr;

        static constexpr uint32_t kResetTableSize = 16;
        struct PendingResetEntry
        {
            uint64_t frameId    = 0;
            uint32_t contextGen = 0;
            bool     reset      = false;
            bool     valid      = false;
        };
        std::mutex            m_ResetMutex;
        PendingResetEntry     m_PendingResets[kResetTableSize]{};
        std::atomic<uint64_t> m_ActualGeneratedFrames{ 0 };

        std::string m_VersionStr    = "FSR FG";
        std::string m_LastError;
    };
}
