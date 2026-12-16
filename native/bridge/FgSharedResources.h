#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdint>

namespace utfg
{
    using Microsoft::WRL::ComPtr;

    // A single D3D11 <-> D3D12 shared texture (backed by NT Handle).
    struct SharedTexture
    {
        ComPtr<ID3D11Texture2D>           d3d11Tex;
        ComPtr<ID3D11UnorderedAccessView> d3d11Uav;
        ComPtr<ID3D12Resource>            d3d12Res;
        HANDLE                            sharedHandle = nullptr;
        uint32_t                          width           = 0;
        uint32_t                          height          = 0;
        DXGI_FORMAT                       format          = DXGI_FORMAT_UNKNOWN;
        bool                              uavEnabled      = false;
        D3D12_RESOURCE_STATES             d3d12State      = D3D12_RESOURCE_STATE_COMMON;
        uint64_t                          allocationCount = 0;

        bool Ensure(
            ID3D11Device* d3d11Dev,
            ID3D12Device* d3d12Dev,
            uint32_t w,
            uint32_t h,
            DXGI_FORMAT fmt,
            UINT d3d11BindFlags,
            bool createUav,
            bool growOnly = false);

        void Reset();
    };

    // Cross-API GPU fence pair (zero CPU stall between D3D11 and D3D12).
    struct SharedFencePair
    {
        ComPtr<ID3D11Fence>  d3d11To12_11;
        ComPtr<ID3D12Fence>  d3d11To12_12;
        HANDLE               h11To12 = nullptr;

        ComPtr<ID3D12Fence>  d3d12To11_12;
        ComPtr<ID3D11Fence>  d3d12To11_11;
        HANDLE               h12To11 = nullptr;

        ComPtr<ID3D11DeviceContext4> d3d11Ctx4;

        uint64_t             val11To12 = 0;
        uint64_t             val12To11 = 0;

        bool Initialize(ID3D11Device* d3d11Dev, ID3D12Device* d3d12Dev);
        void Reset();

        // GPU-side: D3D11 signals -> D3D12 queue waits (uses cached ID3D11DeviceContext4, zero per-frame QI)
        uint64_t SignalFrom11(ID3D11DeviceContext* ctx11);
        void     WaitOn12(ID3D12CommandQueue* queue12, uint64_t value);

        // GPU-side: D3D12 queue signals -> D3D11 context waits (uses cached ID3D11DeviceContext4)
        uint64_t SignalFrom12(ID3D12CommandQueue* queue12);
        void     WaitOn11(ID3D11DeviceContext* ctx11, uint64_t value);
    };

    // D3D11 Compute-Shader normalizer (handles Texture2D / Texture2DArray, oversized RTHandles,
    // Depth typeless views, vertical FlipY, and optional Linear->sRGB tone conversion) while
    // fully preserving Unity's D3D11 pipeline state.
    class D3D11Normalizer
    {
    public:
        bool Initialize(ID3D11Device* d3d11Dev);
        void Reset();
        void InvalidateSrvCache();

        // Saves Unity's D3D11 CS state once across multiple Copy* calls in the same frame.
        void BeginBatch(ID3D11DeviceContext* ctx);
        void EndBatch(ID3D11DeviceContext* ctx);

        // Copies subrect [0..activeW, 0..activeH) from srcTex into dst.d3d11Tex (with optional flipY & linear->sRGB).
        // When activeW/activeH are 0, defaults to dst.width/dst.height. Supports capacity-allocated DRS textures!
        bool CopyColor(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex, SharedTexture& dst, bool flipY, uint32_t activeW = 0, uint32_t activeH = 0);
        bool CopyDepth(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex, SharedTexture& dst, bool flipY, uint32_t activeW = 0, uint32_t activeH = 0);
        bool CopyMotionVectors(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex, SharedTexture& dst, bool flipY, uint32_t activeW = 0, uint32_t activeH = 0);
        // Fused single-pass Depth + MotionVectors normalization (halves CS dispatch & state-change overhead).
        bool CopyDepthAndMotionVectors(
            ID3D11Device* dev,
            ID3D11DeviceContext* ctx,
            ID3D11Texture2D* srcDepth,
            SharedTexture& dstDepth,
            ID3D11Texture2D* srcMv,
            SharedTexture& dstMv,
            bool flipY,
            uint32_t activeW = 0,
            uint32_t activeH = 0);

    private:
        static constexpr uint32_t kSrvCacheSize = 8;

        struct SrvCacheEntry
        {
            ID3D11Texture2D*                 texPtr    = nullptr;
            DXGI_FORMAT                      srvFormat = DXGI_FORMAT_UNKNOWN;
            uint32_t                         width     = 0;
            uint32_t                         height    = 0;
            uint32_t                         arraySize = 0;
            uint64_t                         lastUsed  = 0;
            ComPtr<ID3D11ShaderResourceView> srv;
        };

        struct SavedCsState
        {
            ComPtr<ID3D11ComputeShader>       cs;
            ComPtr<ID3D11ShaderResourceView>  srvs[2];
            ComPtr<ID3D11UnorderedAccessView> uavs[2];
            ComPtr<ID3D11Buffer>              cb;
            ComPtr<ID3D11SamplerState>        sampler0;
            ID3D11ClassInstance*              instances[8]{};
            UINT                              instanceCount = 0;
            bool                              active        = false;
        };

        ID3D11ShaderResourceView* GetOrCreateSrv(
            ID3D11Device* dev,
            ID3D11Texture2D* srcTex,
            const D3D11_TEXTURE2D_DESC& srcDesc,
            DXGI_FORMAT srvFormat);

        bool DispatchCopy(
            ID3D11Device* dev,
            ID3D11DeviceContext* ctx,
            ID3D11Texture2D* srcTex,
            const D3D11_TEXTURE2D_DESC& srcDesc,
            SharedTexture& dst,
            uint32_t copyW,
            uint32_t copyH,
            uint32_t flipY,
            uint32_t mode,
            DXGI_FORMAT srvFormatOverride,
            uint32_t srcActiveW = 0,
            uint32_t srcActiveH = 0);

        ComPtr<ID3D11ComputeShader> m_CsColor2D;
        ComPtr<ID3D11ComputeShader> m_CsColor2DSrgb;
        ComPtr<ID3D11ComputeShader> m_CsColor2DArray;
        ComPtr<ID3D11ComputeShader> m_CsColor2DArraySrgb;
        ComPtr<ID3D11ComputeShader> m_CsColor2DScaled;
        ComPtr<ID3D11ComputeShader> m_CsColor2DScaledSrgb;
        ComPtr<ID3D11ComputeShader> m_CsColor2DArrayScaled;
        ComPtr<ID3D11ComputeShader> m_CsColor2DArrayScaledSrgb;
        ComPtr<ID3D11ComputeShader> m_CsDepth2D;
        ComPtr<ID3D11ComputeShader> m_CsDepth2DArray;
        ComPtr<ID3D11ComputeShader> m_CsMv2D;
        ComPtr<ID3D11ComputeShader> m_CsMv2DArray;
        ComPtr<ID3D11ComputeShader> m_CsDepthMv2D;
        ComPtr<ID3D11ComputeShader> m_CsDepthMv2DArray;
        ComPtr<ID3D11Buffer>        m_ConstBuf;
        ComPtr<ID3D11SamplerState>  m_LinearSampler;
        SrvCacheEntry               m_SrvCache[kSrvCacheSize]{};
        uint64_t                    m_SrvUseClock = 0;
        SavedCsState                m_BatchState{};
        uint32_t                    m_LastCb[12]{};
        bool                        m_HasLastCb   = false;
        bool                        m_Initialized = false;
    };

    DXGI_FORMAT StripSrgbFormat(DXGI_FORMAT fmt);
    DXGI_FORMAT MakeTypelessColorFormat(DXGI_FORMAT fmt);
    DXGI_FORMAT GetSrvCompatibleFormat(DXGI_FORMAT fmt, bool isDepth);
    bool        IsLinearFloatColorFormat(DXGI_FORMAT fmt);
    void        TransitionResource(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, D3D12_RESOURCE_STATES& curState, D3D12_RESOURCE_STATES newState);

    // Coalesces multiple independent D3D12 transition barriers into a single ResourceBarrier() call,
    // eliminating back-to-back GPU L2/pipeline sync bubbles.
    template <uint32_t MaxCount>
    struct BarrierBatch
    {
        D3D12_RESOURCE_BARRIER barriers[MaxCount]{};
        uint32_t               count = 0;

        void Add(ID3D12Resource* res, D3D12_RESOURCE_STATES& curState, D3D12_RESOURCE_STATES newState)
        {
            if (!res || curState == newState || count >= MaxCount)
                return;
            D3D12_RESOURCE_BARRIER& b = barriers[count++];
            b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            b.Transition.pResource   = res;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = curState;
            b.Transition.StateAfter  = newState;
            curState = newState;
        }

        void Flush(ID3D12GraphicsCommandList* cmdList)
        {
            if (cmdList && count > 0)
                cmdList->ResourceBarrier(count, barriers);
            count = 0;
        }
    };
}
