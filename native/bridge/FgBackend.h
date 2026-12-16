#pragma once

#include "../include/FgBridgeApi.h"
#include "FgSharedResources.h"

#include <string>

namespace utfg
{
    struct FgBackendInitParams
    {
        HWND                             hwnd           = nullptr;
        IDXGIAdapter1*                   adapter        = nullptr;
        IDXGIFactory4*                   realFactory    = nullptr;
        DXGI_SWAP_CHAIN_DESC1            swapChainDesc1 = {};
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC  fullscreenDesc = {};
        bool                             hasFullscreenDesc = false;
        bool                             allowTearing   = false;
        bool                             allowAsyncCompute = true;
        bool                             initiallyEnabled = true;
        std::wstring                     fgDir;
    };

    struct FgPresentFrameInputs
    {
        ID3D12GraphicsCommandList* cmdList      = nullptr;
        ID3D12Resource*            backBuffer   = nullptr; // Current SwapChain backbuffer (after copy, in PRESENT state)
        SharedTexture*             hudlessTex   = nullptr;
        SharedTexture*             depthTex     = nullptr;
        SharedTexture*             mvTex        = nullptr;
        SharedTexture*             uiTex        = nullptr;

        const FgFrameInput*        frameData    = nullptr; // nullptr if no 3D frame captured this frame
        const FgRuntimeConfig*     config       = nullptr;
        uint32_t                   displayWidth = 0;
        uint32_t                   displayHeight = 0;
        DXGI_FORMAT                backBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        uint64_t                   frameIndex   = 0;
        float                      monitorRefreshHz = 60.0f;
        float                      baseFps = 0.0f;
        float                      effectiveBaseFpsCap = 0.0f;
        bool                       dynamicResolutionActive = false;
        uint32_t                   drsOptimalWidth = 0;
        uint32_t                   drsOptimalHeight = 0;
    };

    class IFgBackend
    {
    public:
        virtual ~IFgBackend() = default;

        virtual FgBackendType GetType() const = 0;
        virtual const char*   GetVersionString() const = 0;
        virtual int32_t       GetMaxMultiplier() const = 0;
        virtual bool          IsDynamicMfgSupported() const { return false; }
        // True when the backend paces base FPS natively in the driver (e.g. NVIDIA Reflex frameLimitUs)
        virtual bool          HandlesBaseFpsCap() const { return false; }

        virtual bool Initialize(const FgBackendInitParams& params) = 0;
        virtual void Shutdown() = 0;

        virtual ID3D12Device*       GetD3D12Device() const = 0;
        virtual ID3D12CommandQueue* GetD3D12Queue() const = 0;
        virtual IDXGISwapChain4*    GetRealSwapChain() const = 0;
        virtual bool                HasTearingFlag() const { return false; }
        virtual bool                HasWaitableObjectFlag() const { return false; }

        // Called on main thread when Unity starts a new frame (used by NVIDIA Reflex / PCL markers)
        virtual void OnMainThreadFrameStart(uint64_t frameIndex) { (void)frameIndex; }

        // Called on main thread around camera rendering (phase 0 = SimEnd+RenderSubmitStart, 1 = RenderSubmitEnd)
        virtual void OnRenderSubmitPhase(int32_t phase) { (void)phase; }

        // Called before ResizeBuffers on the real swapchain
        virtual void PreResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat) = 0;
        virtual bool PostResize(uint32_t newWidth, uint32_t newHeight, DXGI_FORMAT newFormat) = 0;

        // Called right before SetFullscreenState (Alt+Tab / exclusive fullscreen transition) to cleanly disable FG
        virtual void PreFullscreenChange() {}

        // Called after Alt+Tab focus regain, DXGI_STATUS_OCCLUDED recovery, fullscreen switch, or Present failure
        // to invalidate cached SDK options/Reflex/tokens and force clean temporal history reset.
        virtual void OnFocusOrModeReset() {}

        // Called once FG has been disabled for several frames and all in-flight D3D12 work has drained,
        // allowing backends (e.g. AMD FFX) to destroy idle 4K FG contexts and reclaim VRAM.
        virtual void OnInactiveReleaseResources() {}

        // Records any pre-present FG work on cmdList (e.g. FFX PrepareV2 or Streamline tags/constants).
        // Returns true if FG interpolation is actively armed for this Present().
        virtual bool PrepareFrame(const FgPresentFrameInputs& in, bool& outUsingExplicitUi) = 0;

        // Executes Present on the wrapped swapchain (triggers FFX Present callback or Streamline DLSS-G).
        virtual HRESULT Present(UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* presentParams) = 0;

        // Last backend diagnostic error (empty if healthy)
        virtual const char* GetLastError() const = 0;

        // Real SDK-confirmed generated frames & live measured multiplier (0 if not yet measured)
        virtual bool     ReportsActualGeneratedFrames() const { return false; }
        virtual uint64_t GetActualGeneratedFrames() const { return 0; }
        virtual float    GetMeasuredMultiplier() const { return 0.0f; }
        virtual uint64_t GetLastTelemetrySampleFrame() const { return 0; }
    };
}
