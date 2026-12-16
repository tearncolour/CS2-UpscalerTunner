#include "FgSharedResources.h"
#include "FgLog.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>

namespace utfg
{
    namespace
    {
        struct CopyConstants
        {
            uint32_t dstW;
            uint32_t dstH;
            uint32_t flipY;
            uint32_t linearToSrgb;
            float    uvScaleX;
            float    uvScaleY;
            float    uvMinX;
            float    uvMinY;
            float    uvMaxX;
            float    uvMaxY;
            uint32_t pad0;
            uint32_t pad1;
        };
        static_assert(sizeof(CopyConstants) == 48u, "CopyConstants must stay 16-byte aligned and match m_LastCb[12]");

        const char* kCopyShadersHlsl = R"HLSL(
cbuffer CopyParams : register(b0)
{
    uint  gDstW;
    uint  gDstH;
    uint  gFlipY;
    uint  gLinearToSrgb;
    float gUvScaleX;
    float gUvScaleY;
    float gUvMinX;
    float gUvMinY;
    float gUvMaxX;
    float gUvMaxY;
    uint  gPad0;
    uint  gPad1;
};

SamplerState gLinearClamp : register(s0);

float3 LinearToSrgb(float3 c)
{
    c = saturate(c);
    float3 lo = c * 12.92;
    // Fast exact IEC 61966-2-1 gamma curve using native LOG2+MUL+EXP2 (avoids HLSL pow() sign/NaN guard overhead on 5M+ px);
    // D3D11 R8G8B8A8_UNORM UAV store already performs exact round-to-nearest-even 8-bit quantization in hardware.
    float3 hi = 1.055 * exp2(log2(max(c, 0.0031308)) * 0.41666665673) - 0.055;
    return lerp(lo, hi, step(0.0031308, c));
}

Texture2D<float4>      gSrcColor2D      : register(t0);
Texture2DArray<float4> gSrcColor2DArr   : register(t0);
RWTexture2D<float4>    gDstColor        : register(u0);

Texture2D<float>       gSrcDepth2D      : register(t0);
Texture2DArray<float>  gSrcDepth2DArr   : register(t0);
RWTexture2D<float>     gDstDepth        : register(u0);

Texture2D<float2>      gSrcMv2D         : register(t0);
Texture2DArray<float2> gSrcMv2DArr      : register(t0);
RWTexture2D<float2>    gDstMv           : register(u0);

Texture2D<float2>      gSrcMv2D_T1      : register(t1);
Texture2DArray<float2> gSrcMv2DArr_T1   : register(t1);
RWTexture2D<float2>    gDstMv_U1        : register(u1);

// 4 horizontal pixels/thread (32x8 px per 64-thread wave = native AMD RDNA Wave64 & 2x NVIDIA Warps):
// cuts thread dispatch 4x, issues all 4 loads upfront for memory-latency ILP, and writes 16-byte coalesced bursts.
[numthreads(8, 8, 1)]
void CsColor2D(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - y) : y;
    if (x0 + 3u < gDstW)
    {
        float4 c0 = gSrcColor2D.Load(int3(x0 + 0u, sy, 0));
        float4 c1 = gSrcColor2D.Load(int3(x0 + 1u, sy, 0));
        float4 c2 = gSrcColor2D.Load(int3(x0 + 2u, sy, 0));
        float4 c3 = gSrcColor2D.Load(int3(x0 + 3u, sy, 0));
        gDstColor[uint2(x0 + 0u, y)] = c0;
        gDstColor[uint2(x0 + 1u, y)] = c1;
        gDstColor[uint2(x0 + 2u, y)] = c2;
        gDstColor[uint2(x0 + 3u, y)] = c3;
        return;
    }
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
            gDstColor[uint2(x, y)] = gSrcColor2D.Load(int3(x, sy, 0));
    }
}

[numthreads(8, 8, 1)]
void CsColor2DSrgb(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - y) : y;
    if (x0 + 3u < gDstW)
    {
        float4 c0 = gSrcColor2D.Load(int3(x0 + 0u, sy, 0));
        float4 c1 = gSrcColor2D.Load(int3(x0 + 1u, sy, 0));
        float4 c2 = gSrcColor2D.Load(int3(x0 + 2u, sy, 0));
        float4 c3 = gSrcColor2D.Load(int3(x0 + 3u, sy, 0));
        c0.rgb = LinearToSrgb(c0.rgb);
        c1.rgb = LinearToSrgb(c1.rgb);
        c2.rgb = LinearToSrgb(c2.rgb);
        c3.rgb = LinearToSrgb(c3.rgb);
        gDstColor[uint2(x0 + 0u, y)] = c0;
        gDstColor[uint2(x0 + 1u, y)] = c1;
        gDstColor[uint2(x0 + 2u, y)] = c2;
        gDstColor[uint2(x0 + 3u, y)] = c3;
        return;
    }
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
        {
            float4 c = gSrcColor2D.Load(int3(x, sy, 0));
            c.rgb = LinearToSrgb(c.rgb);
            gDstColor[uint2(x, y)] = c;
        }
    }
}

[numthreads(8, 8, 1)]
void CsColor2DArray(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - y) : y;
    if (x0 + 3u < gDstW)
    {
        float4 c0 = gSrcColor2DArr.Load(int4(x0 + 0u, sy, 0, 0));
        float4 c1 = gSrcColor2DArr.Load(int4(x0 + 1u, sy, 0, 0));
        float4 c2 = gSrcColor2DArr.Load(int4(x0 + 2u, sy, 0, 0));
        float4 c3 = gSrcColor2DArr.Load(int4(x0 + 3u, sy, 0, 0));
        gDstColor[uint2(x0 + 0u, y)] = c0;
        gDstColor[uint2(x0 + 1u, y)] = c1;
        gDstColor[uint2(x0 + 2u, y)] = c2;
        gDstColor[uint2(x0 + 3u, y)] = c3;
        return;
    }
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
            gDstColor[uint2(x, y)] = gSrcColor2DArr.Load(int4(x, sy, 0, 0));
    }
}

[numthreads(8, 8, 1)]
void CsColor2DArraySrgb(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - y) : y;
    if (x0 + 3u < gDstW)
    {
        float4 c0 = gSrcColor2DArr.Load(int4(x0 + 0u, sy, 0, 0));
        float4 c1 = gSrcColor2DArr.Load(int4(x0 + 1u, sy, 0, 0));
        float4 c2 = gSrcColor2DArr.Load(int4(x0 + 2u, sy, 0, 0));
        float4 c3 = gSrcColor2DArr.Load(int4(x0 + 3u, sy, 0, 0));
        c0.rgb = LinearToSrgb(c0.rgb);
        c1.rgb = LinearToSrgb(c1.rgb);
        c2.rgb = LinearToSrgb(c2.rgb);
        c3.rgb = LinearToSrgb(c3.rgb);
        gDstColor[uint2(x0 + 0u, y)] = c0;
        gDstColor[uint2(x0 + 1u, y)] = c1;
        gDstColor[uint2(x0 + 2u, y)] = c2;
        gDstColor[uint2(x0 + 3u, y)] = c3;
        return;
    }
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
        {
            float4 c = gSrcColor2DArr.Load(int4(x, sy, 0, 0));
            c.rgb = LinearToSrgb(c.rgb);
            gDstColor[uint2(x, y)] = c;
        }
    }
}

// Aspect-preserving bilinear upscale for lower-in-game-resolution FullscreenWindow mode
// (e.g. 2560x1440 HDRP camera output stretched onto a 3840x2160 borderless SwapChain):
// Samples linear HDR/UI with exact pixel-center alignment and applies IEC 61966-2-1 sRGB
// AFTER bilinear filtering, matching Unity's FinalBlit so HudlessDiff cancels 3D cleanly.
float2 ComputeScaledUv(uint x, uint y)
{
    float uNorm = (float(x) + 0.5) / float(gDstW);
    float vNorm = (float(y) + 0.5) / float(gDstH);
    if (gFlipY != 0) vNorm = 1.0 - vNorm;
    return float2(
        clamp(uNorm * gUvScaleX, gUvMinX, gUvMaxX),
        clamp(vNorm * gUvScaleY, gUvMinY, gUvMaxY));
}

[numthreads(8, 8, 1)]
void CsColor2DScaled(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
            gDstColor[uint2(x, y)] = gSrcColor2D.SampleLevel(gLinearClamp, ComputeScaledUv(x, y), 0.0);
    }
}

[numthreads(8, 8, 1)]
void CsColor2DScaledSrgb(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
        {
            float4 c = gSrcColor2D.SampleLevel(gLinearClamp, ComputeScaledUv(x, y), 0.0);
            c.rgb = LinearToSrgb(c.rgb);
            gDstColor[uint2(x, y)] = c;
        }
    }
}

[numthreads(8, 8, 1)]
void CsColor2DArrayScaled(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
            gDstColor[uint2(x, y)] = gSrcColor2DArr.SampleLevel(gLinearClamp, float3(ComputeScaledUv(x, y), 0.0), 0.0);
    }
}

[numthreads(8, 8, 1)]
void CsColor2DArrayScaledSrgb(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 4u;
    if (x0 >= gDstW) return;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        uint x = x0 + i;
        if (x < gDstW)
        {
            float4 c = gSrcColor2DArr.SampleLevel(gLinearClamp, float3(ComputeScaledUv(x, y), 0.0), 0.0);
            c.rgb = LinearToSrgb(c.rgb);
            gDstColor[uint2(x, y)] = c;
        }
    }
}

// Sanitize Reverse-Z depth and motion vectors during normalization (zero extra bandwidth, ~2 ALU ops):
// prevents NaN/Inf or physically impossible >2x-screen-width sentinel MVs (water/foliage/glass/spawned meshes)
// from poisoning 16x16 optical-flow / MV-dilation tiles and causing localized regional twitching in DLSS-G & FSR FG.
float SanitizeDepth(float d)
{
    return (isnan(d) || isinf(d)) ? 0.0 : saturate(d);
}

float2 SanitizeMv(float2 mv)
{
    bool bad = any(isnan(mv)) || any(isinf(mv)) || any(abs(mv) > 2.0);
    return bad ? float2(0.0, 0.0) : mv;
}

[numthreads(16, 16, 1)]
void CsDepth2D(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gDstW || tid.y >= gDstH) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - tid.y) : tid.y;
    gDstDepth[tid.xy] = SanitizeDepth(gSrcDepth2D.Load(int3(tid.x, sy, 0)));
}

[numthreads(16, 16, 1)]
void CsDepth2DArray(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gDstW || tid.y >= gDstH) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - tid.y) : tid.y;
    gDstDepth[tid.xy] = SanitizeDepth(gSrcDepth2DArr.Load(int4(tid.x, sy, 0, 0)));
}

[numthreads(16, 16, 1)]
void CsMv2D(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gDstW || tid.y >= gDstH) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - tid.y) : tid.y;
    gDstMv[tid.xy] = SanitizeMv(gSrcMv2D.Load(int3(tid.x, sy, 0)));
}

[numthreads(16, 16, 1)]
void CsMv2DArray(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gDstW || tid.y >= gDstH) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - tid.y) : tid.y;
    gDstMv[tid.xy] = SanitizeMv(gSrcMv2DArr.Load(int4(tid.x, sy, 0, 0)));
}

// 2 horizontal pixels/thread fused Depth + MotionVectors (16x8 px per 64-thread wave):
// issues 4 texture loads upfront for memory-latency hiding while keeping register pressure minimal.
[numthreads(8, 8, 1)]
void CsDepthMv2D(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 2u;
    if (x0 >= gDstW) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - y) : y;
    if (x0 + 1u < gDstW)
    {
        float  d0 = gSrcDepth2D.Load(int3(x0 + 0u, sy, 0));
        float  d1 = gSrcDepth2D.Load(int3(x0 + 1u, sy, 0));
        float2 m0 = gSrcMv2D_T1.Load(int3(x0 + 0u, sy, 0));
        float2 m1 = gSrcMv2D_T1.Load(int3(x0 + 1u, sy, 0));
        gDstDepth[uint2(x0 + 0u, y)] = SanitizeDepth(d0);
        gDstDepth[uint2(x0 + 1u, y)] = SanitizeDepth(d1);
        gDstMv_U1[uint2(x0 + 0u, y)] = SanitizeMv(m0);
        gDstMv_U1[uint2(x0 + 1u, y)] = SanitizeMv(m1);
        return;
    }
    gDstDepth[uint2(x0, y)] = SanitizeDepth(gSrcDepth2D.Load(int3(x0, sy, 0)));
    gDstMv_U1[uint2(x0, y)] = SanitizeMv(gSrcMv2D_T1.Load(int3(x0, sy, 0)));
}

[numthreads(8, 8, 1)]
void CsDepthMv2DArray(uint3 tid : SV_DispatchThreadID)
{
    uint y = tid.y;
    if (y >= gDstH) return;
    uint x0 = tid.x * 2u;
    if (x0 >= gDstW) return;
    uint sy = (gFlipY != 0) ? (gDstH - 1u - y) : y;
    if (x0 + 1u < gDstW)
    {
        float  d0 = gSrcDepth2DArr.Load(int4(x0 + 0u, sy, 0, 0));
        float  d1 = gSrcDepth2DArr.Load(int4(x0 + 1u, sy, 0, 0));
        float2 m0 = gSrcMv2DArr_T1.Load(int4(x0 + 0u, sy, 0, 0));
        float2 m1 = gSrcMv2DArr_T1.Load(int4(x0 + 1u, sy, 0, 0));
        gDstDepth[uint2(x0 + 0u, y)] = SanitizeDepth(d0);
        gDstDepth[uint2(x0 + 1u, y)] = SanitizeDepth(d1);
        gDstMv_U1[uint2(x0 + 0u, y)] = SanitizeMv(m0);
        gDstMv_U1[uint2(x0 + 1u, y)] = SanitizeMv(m1);
        return;
    }
    gDstDepth[uint2(x0, y)] = SanitizeDepth(gSrcDepth2DArr.Load(int4(x0, sy, 0, 0)));
    gDstMv_U1[uint2(x0, y)] = SanitizeMv(gSrcMv2DArr_T1.Load(int4(x0, sy, 0, 0)));
}
)HLSL";

        bool CompileCS(ID3D11Device* dev, const char* entry, ComPtr<ID3D11ComputeShader>& outCs)
        {
            ComPtr<ID3DBlob> blob;
            ComPtr<ID3DBlob> err;
            HRESULT hr = D3DCompile(
                kCopyShadersHlsl,
                std::strlen(kCopyShadersHlsl),
                "FgNormalizer.hlsl",
                nullptr,
                nullptr,
                entry,
                "cs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3,
                0,
                &blob,
                &err);
            if (FAILED(hr))
            {
                LogError("D3DCompile(%s) failed: hr=0x%08X %s", entry, (uint32_t)hr,
                    err ? (const char*)err->GetBufferPointer() : "");
                return false;
            }
            hr = dev->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &outCs);
            if (FAILED(hr))
            {
                LogError("CreateComputeShader(%s) failed: hr=0x%08X", entry, (uint32_t)hr);
                return false;
            }
            return true;
        }
    }

    DXGI_FORMAT StripSrgbFormat(DXGI_FORMAT fmt)
    {
        switch (fmt)
        {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_UNORM;
        default: return fmt;
        }
    }

    DXGI_FORMAT MakeTypelessColorFormat(DXGI_FORMAT fmt)
    {
        switch (fmt)
        {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8X8_TYPELESS;
        default:
            return fmt;
        }
    }

    bool IsLinearFloatColorFormat(DXGI_FORMAT fmt)
    {
        switch (fmt)
        {
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
            return true;
        default:
            return false;
        }
    }

    DXGI_FORMAT GetSrvCompatibleFormat(DXGI_FORMAT fmt, bool isDepth)
    {
        if (isDepth)
        {
            switch (fmt)
            {
            case DXGI_FORMAT_D32_FLOAT:
            case DXGI_FORMAT_R32_TYPELESS:
            case DXGI_FORMAT_R32_FLOAT:
                return DXGI_FORMAT_R32_FLOAT;
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
                return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
                return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            case DXGI_FORMAT_D16_UNORM:
            case DXGI_FORMAT_R16_TYPELESS:
            case DXGI_FORMAT_R16_UNORM:
                return DXGI_FORMAT_R16_UNORM;
            default:
                return fmt;
            }
        }

        switch (fmt)
        {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16_TYPELESS:
            return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS:
            return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        default:
            return fmt;
        }
    }

    void TransitionResource(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource* res,
        D3D12_RESOURCE_STATES& curState,
        D3D12_RESOURCE_STATES newState)
    {
        if (!cmdList || !res || curState == newState)
            return;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource   = res;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = curState;
        barrier.Transition.StateAfter  = newState;
        cmdList->ResourceBarrier(1, &barrier);
        curState = newState;
    }

    bool SharedTexture::Ensure(
        ID3D11Device* d3d11Dev,
        ID3D12Device* d3d12Dev,
        uint32_t w,
        uint32_t h,
        DXGI_FORMAT fmt,
        UINT d3d11BindFlags,
        bool createUav,
        bool growOnly)
    {
        if (!d3d11Dev || !d3d12Dev || w == 0 || h == 0)
            return false;

        if (d3d11Tex && d3d12Res && format == fmt && uavEnabled == createUav)
        {
            if (growOnly ? (width >= w && height >= h) : (width == w && height == h))
                return true;
        }

        // In growOnly (high-water-mark DRS capacity) mode, keep the maximum width/height seen on this slot
        // while format & UAV flags match, avoiding per-frame cross-API texture recreation during DRS cycles.
        uint32_t allocW = w;
        uint32_t allocH = h;
        if (growOnly && d3d11Tex && format == fmt && uavEnabled == createUav)
        {
            allocW = std::max(width, w);
            allocH = std::max(height, h);
        }

        Reset();

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width              = allocW;
        desc.Height             = allocH;
        desc.MipLevels          = 1;
        desc.ArraySize          = 1;
        desc.Format             = fmt;
        desc.SampleDesc.Count   = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage              = D3D11_USAGE_DEFAULT;
        desc.BindFlags          = d3d11BindFlags | (createUav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
        desc.CPUAccessFlags     = 0;
        desc.MiscFlags          = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

        HRESULT hr = d3d11Dev->CreateTexture2D(&desc, nullptr, &d3d11Tex);
        if (FAILED(hr))
        {
            LogError("SharedTexture::Ensure CreateTexture2D(%ux%u fmt=%d bind=0x%X) failed: hr=0x%08X",
                allocW, allocH, (int)fmt, desc.BindFlags, (uint32_t)hr);
            return false;
        }

        if (createUav)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.Format        = StripSrgbFormat(fmt);
            uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            uavDesc.Texture2D.MipSlice = 0;
            hr = d3d11Dev->CreateUnorderedAccessView(d3d11Tex.Get(), &uavDesc, &d3d11Uav);
            if (FAILED(hr))
            {
                LogError("SharedTexture::Ensure CreateUnorderedAccessView failed: hr=0x%08X", (uint32_t)hr);
                Reset();
                return false;
            }
        }

        ComPtr<IDXGIResource1> dxgiRes;
        hr = d3d11Tex.As(&dxgiRes);
        if (FAILED(hr))
        {
            LogError("SharedTexture::Ensure QI IDXGIResource1 failed: hr=0x%08X", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = dxgiRes->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &sharedHandle);
        if (FAILED(hr) || !sharedHandle)
        {
            LogError("SharedTexture::Ensure CreateSharedHandle failed: hr=0x%08X", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = d3d12Dev->OpenSharedHandle(sharedHandle, IID_PPV_ARGS(&d3d12Res));
        if (FAILED(hr))
        {
            LogError("SharedTexture::Ensure D3D12 OpenSharedHandle failed: hr=0x%08X", (uint32_t)hr);
            Reset();
            return false;
        }

        width      = allocW;
        height     = allocH;
        format     = fmt;
        uavEnabled = createUav;
        d3d12State = D3D12_RESOURCE_STATE_COMMON;
        ++allocationCount;
        return true;
    }

    void SharedTexture::Reset()
    {
        d3d12Res.Reset();
        d3d11Uav.Reset();
        d3d11Tex.Reset();
        if (sharedHandle)
        {
            CloseHandle(sharedHandle);
            sharedHandle = nullptr;
        }
        width      = 0;
        height     = 0;
        format     = DXGI_FORMAT_UNKNOWN;
        uavEnabled = false;
        d3d12State = D3D12_RESOURCE_STATE_COMMON;
    }

    bool SharedFencePair::Initialize(ID3D11Device* d3d11Dev, ID3D12Device* d3d12Dev)
    {
        Reset();
        if (!d3d11Dev || !d3d12Dev)
            return false;

        ComPtr<ID3D11Device5> dev5;
        HRESULT hr = d3d11Dev->QueryInterface(IID_PPV_ARGS(&dev5));
        if (FAILED(hr))
        {
            LogError("SharedFencePair: D3D11 device does not support ID3D11Device5 (hr=0x%08X)", (uint32_t)hr);
            return false;
        }

        hr = dev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&d3d11To12_11));
        if (FAILED(hr))
        {
            LogError("SharedFencePair: ID3D11Device5::CreateFence failed (hr=0x%08X)", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = d3d11To12_11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h11To12);
        if (FAILED(hr) || !h11To12)
        {
            LogError("SharedFencePair: ID3D11Fence::CreateSharedHandle failed (hr=0x%08X)", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = d3d12Dev->OpenSharedHandle(h11To12, IID_PPV_ARGS(&d3d11To12_12));
        if (FAILED(hr))
        {
            LogError("SharedFencePair: ID3D12Device::OpenSharedHandle(fence) failed (hr=0x%08X)", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = d3d12Dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&d3d12To11_12));
        if (FAILED(hr))
        {
            LogError("SharedFencePair: ID3D12Device::CreateFence failed (hr=0x%08X)", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = d3d12Dev->CreateSharedHandle(d3d12To11_12.Get(), nullptr, GENERIC_ALL, nullptr, &h12To11);
        if (FAILED(hr) || !h12To11)
        {
            LogError("SharedFencePair: ID3D12Device::CreateSharedHandle(fence) failed (hr=0x%08X)", (uint32_t)hr);
            Reset();
            return false;
        }

        hr = dev5->OpenSharedFence(h12To11, IID_PPV_ARGS(&d3d12To11_11));
        if (FAILED(hr))
        {
            LogError("SharedFencePair: ID3D11Device5::OpenSharedFence failed (hr=0x%08X)", (uint32_t)hr);
            Reset();
            return false;
        }

        ComPtr<ID3D11DeviceContext> immCtx;
        d3d11Dev->GetImmediateContext(&immCtx);
        if (immCtx)
            immCtx.As(&d3d11Ctx4);

        val11To12 = 0;
        val12To11 = 0;
        return true;
    }

    void SharedFencePair::Reset()
    {
        d3d11Ctx4.Reset();
        d3d11To12_11.Reset();
        d3d11To12_12.Reset();
        d3d12To11_12.Reset();
        d3d12To11_11.Reset();
        if (h11To12) { CloseHandle(h11To12); h11To12 = nullptr; }
        if (h12To11) { CloseHandle(h12To11); h12To11 = nullptr; }
        val11To12 = 0;
        val12To11 = 0;
    }

    uint64_t SharedFencePair::SignalFrom11(ID3D11DeviceContext* ctx11)
    {
        if (!d3d11To12_11) return 0;
        ID3D11DeviceContext4* ctx4 = d3d11Ctx4.Get();
        ComPtr<ID3D11DeviceContext4> fallback;
        if (!ctx4)
        {
            if (!ctx11 || FAILED(ctx11->QueryInterface(IID_PPV_ARGS(&fallback))))
                return 0;
            ctx4 = fallback.Get();
        }
        const uint64_t v = ++val11To12;
        ctx4->Signal(d3d11To12_11.Get(), v);
        ctx4->Flush();
        return v;
    }

    void SharedFencePair::WaitOn12(ID3D12CommandQueue* queue12, uint64_t value)
    {
        if (queue12 && d3d11To12_12 && value > 0)
            queue12->Wait(d3d11To12_12.Get(), value);
    }

    uint64_t SharedFencePair::SignalFrom12(ID3D12CommandQueue* queue12)
    {
        if (!queue12 || !d3d12To11_12) return 0;
        const uint64_t v = ++val12To11;
        queue12->Signal(d3d12To11_12.Get(), v);
        return v;
    }

    void SharedFencePair::WaitOn11(ID3D11DeviceContext* ctx11, uint64_t value)
    {
        if (!d3d12To11_11 || value == 0) return;
        // Fast-path: if D3D12 GPU has already retired this fence value (the 99.9% case for 2-3 frame old ring slots),
        // skip ID3D11DeviceContext4::Wait entirely to avoid a WDDM command-buffer split & kernel sync packet on D3D11!
        if (d3d12To11_12)
        {
            const uint64_t completed = d3d12To11_12->GetCompletedValue();
            if (completed != UINT64_MAX && completed >= value)
                return;
        }
        ID3D11DeviceContext4* ctx4 = d3d11Ctx4.Get();
        ComPtr<ID3D11DeviceContext4> fallback;
        if (!ctx4)
        {
            if (!ctx11 || FAILED(ctx11->QueryInterface(IID_PPV_ARGS(&fallback))))
                return;
            ctx4 = fallback.Get();
        }
        ctx4->Wait(d3d12To11_11.Get(), value);
    }

    bool D3D11Normalizer::Initialize(ID3D11Device* d3d11Dev)
    {
        Reset();
        if (!d3d11Dev) return false;

        if (!CompileCS(d3d11Dev, "CsColor2D", m_CsColor2D)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DSrgb", m_CsColor2DSrgb)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DArray", m_CsColor2DArray)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DArraySrgb", m_CsColor2DArraySrgb)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DScaled", m_CsColor2DScaled)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DScaledSrgb", m_CsColor2DScaledSrgb)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DArrayScaled", m_CsColor2DArrayScaled)) return false;
        if (!CompileCS(d3d11Dev, "CsColor2DArrayScaledSrgb", m_CsColor2DArrayScaledSrgb)) return false;
        if (!CompileCS(d3d11Dev, "CsDepth2D", m_CsDepth2D)) return false;
        if (!CompileCS(d3d11Dev, "CsDepth2DArray", m_CsDepth2DArray)) return false;
        if (!CompileCS(d3d11Dev, "CsMv2D", m_CsMv2D)) return false;
        if (!CompileCS(d3d11Dev, "CsMv2DArray", m_CsMv2DArray)) return false;
        if (!CompileCS(d3d11Dev, "CsDepthMv2D", m_CsDepthMv2D)) return false;
        if (!CompileCS(d3d11Dev, "CsDepthMv2DArray", m_CsDepthMv2DArray)) return false;

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth      = sizeof(CopyConstants);
        cbDesc.Usage          = D3D11_USAGE_DEFAULT;
        cbDesc.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        HRESULT hr = d3d11Dev->CreateBuffer(&cbDesc, nullptr, &m_ConstBuf);
        if (FAILED(hr))
        {
            LogError("D3D11Normalizer: CreateBuffer(cb) failed hr=0x%08X", (uint32_t)hr);
            Reset();
            return false;
        }

        D3D11_SAMPLER_DESC sampDesc{};
        sampDesc.Filter         = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampDesc.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampDesc.MinLOD         = 0.0f;
        sampDesc.MaxLOD         = D3D11_FLOAT32_MAX;
        hr = d3d11Dev->CreateSamplerState(&sampDesc, &m_LinearSampler);
        if (FAILED(hr))
        {
            LogError("D3D11Normalizer: CreateSamplerState(linear) failed hr=0x%08X", (uint32_t)hr);
            Reset();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void D3D11Normalizer::InvalidateSrvCache()
    {
        for (uint32_t i = 0; i < kSrvCacheSize; ++i)
        {
            m_SrvCache[i].srv.Reset();
            m_SrvCache[i].texPtr    = nullptr;
            m_SrvCache[i].srvFormat = DXGI_FORMAT_UNKNOWN;
            m_SrvCache[i].width     = 0;
            m_SrvCache[i].height    = 0;
            m_SrvCache[i].arraySize = 0;
            m_SrvCache[i].lastUsed  = 0;
        }
        m_SrvUseClock = 0;
    }

    void D3D11Normalizer::Reset()
    {
        InvalidateSrvCache();
        for (UINT i = 0; i < m_BatchState.instanceCount; ++i)
        {
            if (m_BatchState.instances[i])
            {
                m_BatchState.instances[i]->Release();
                m_BatchState.instances[i] = nullptr;
            }
        }
        m_BatchState.cs.Reset();
        m_BatchState.srvs[0].Reset();
        m_BatchState.srvs[1].Reset();
        m_BatchState.uavs[0].Reset();
        m_BatchState.uavs[1].Reset();
        m_BatchState.cb.Reset();
        m_BatchState.sampler0.Reset();
        m_BatchState.instanceCount = 0;
        m_BatchState.active        = false;

        m_CsColor2D.Reset();
        m_CsColor2DSrgb.Reset();
        m_CsColor2DArray.Reset();
        m_CsColor2DArraySrgb.Reset();
        m_CsColor2DScaled.Reset();
        m_CsColor2DScaledSrgb.Reset();
        m_CsColor2DArrayScaled.Reset();
        m_CsColor2DArrayScaledSrgb.Reset();
        m_CsDepth2D.Reset();
        m_CsDepth2DArray.Reset();
        m_CsMv2D.Reset();
        m_CsMv2DArray.Reset();
        m_CsDepthMv2D.Reset();
        m_CsDepthMv2DArray.Reset();
        m_ConstBuf.Reset();
        m_LinearSampler.Reset();
        m_HasLastCb   = false;
        m_Initialized = false;
    }

    void D3D11Normalizer::BeginBatch(ID3D11DeviceContext* ctx)
    {
        if (!ctx || m_BatchState.active)
            return;
        m_BatchState.instanceCount = 8;
        ctx->CSGetShader(&m_BatchState.cs, m_BatchState.instances, &m_BatchState.instanceCount);
        ID3D11ShaderResourceView*  srvs[2] = { nullptr, nullptr };
        ID3D11UnorderedAccessView* uavs[2] = { nullptr, nullptr };
        ctx->CSGetShaderResources(0, 2, srvs);
        ctx->CSGetUnorderedAccessViews(0, 2, uavs);
        m_BatchState.srvs[0].Attach(srvs[0]);
        m_BatchState.srvs[1].Attach(srvs[1]);
        m_BatchState.uavs[0].Attach(uavs[0]);
        m_BatchState.uavs[1].Attach(uavs[1]);
        ctx->CSGetConstantBuffers(0, 1, &m_BatchState.cb);
        ctx->CSGetSamplers(0, 1, &m_BatchState.sampler0);
        m_BatchState.active = true;
    }

    void D3D11Normalizer::EndBatch(ID3D11DeviceContext* ctx)
    {
        if (!ctx || !m_BatchState.active)
            return;
        ID3D11ShaderResourceView*  nullSrvs[2] = { nullptr, nullptr };
        ID3D11UnorderedAccessView* nullUavs[2] = { nullptr, nullptr };
        ctx->CSSetShaderResources(0, 2, nullSrvs);
        ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);

        ID3D11Buffer*              restoreCbs[1]   = { m_BatchState.cb.Get() };
        ID3D11SamplerState*        restoreSamps[1] = { m_BatchState.sampler0.Get() };
        ID3D11ShaderResourceView*  restoreSrvs[2]  = { m_BatchState.srvs[0].Get(), m_BatchState.srvs[1].Get() };
        ID3D11UnorderedAccessView* restoreUavs[2]  = { m_BatchState.uavs[0].Get(), m_BatchState.uavs[1].Get() };
        ctx->CSSetConstantBuffers(0, 1, restoreCbs);
        ctx->CSSetSamplers(0, 1, restoreSamps);
        ctx->CSSetShaderResources(0, 2, restoreSrvs);
        ctx->CSSetUnorderedAccessViews(0, 2, restoreUavs, nullptr);
        ctx->CSSetShader(m_BatchState.cs.Get(), m_BatchState.instances, m_BatchState.instanceCount);
        for (UINT i = 0; i < m_BatchState.instanceCount; ++i)
        {
            if (m_BatchState.instances[i])
            {
                m_BatchState.instances[i]->Release();
                m_BatchState.instances[i] = nullptr;
            }
        }
        m_BatchState.cs.Reset();
        m_BatchState.srvs[0].Reset();
        m_BatchState.srvs[1].Reset();
        m_BatchState.uavs[0].Reset();
        m_BatchState.uavs[1].Reset();
        m_BatchState.cb.Reset();
        m_BatchState.sampler0.Reset();
        m_BatchState.instanceCount = 0;
        m_BatchState.active        = false;
    }

    ID3D11ShaderResourceView* D3D11Normalizer::GetOrCreateSrv(
        ID3D11Device* dev,
        ID3D11Texture2D* srcTex,
        const D3D11_TEXTURE2D_DESC& srcDesc,
        DXGI_FORMAT srvFormat)
    {
        const uint64_t stamp = ++m_SrvUseClock;
        uint32_t evictIdx = 0;
        uint64_t oldest   = UINT64_MAX;

        for (uint32_t i = 0; i < kSrvCacheSize; ++i)
        {
            SrvCacheEntry& e = m_SrvCache[i];
            if (e.srv
                && e.texPtr == srcTex
                && e.srvFormat == srvFormat
                && e.width == srcDesc.Width
                && e.height == srcDesc.Height
                && e.arraySize == srcDesc.ArraySize)
            {
                e.lastUsed = stamp;
                return e.srv.Get();
            }
            if (!e.srv)
            {
                evictIdx = i;
                oldest   = 0;
            }
            else if (e.lastUsed < oldest)
            {
                oldest   = e.lastUsed;
                evictIdx = i;
            }
        }

        const bool isArray = srcDesc.ArraySize > 1;
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = srvFormat;
        if (isArray)
        {
            srvDesc.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            srvDesc.Texture2DArray.MostDetailedMip = 0;
            srvDesc.Texture2DArray.MipLevels       = 1;
            srvDesc.Texture2DArray.FirstArraySlice = 0;
            srvDesc.Texture2DArray.ArraySize       = 1;
        }
        else
        {
            srvDesc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MostDetailedMip = 0;
            srvDesc.Texture2D.MipLevels       = 1;
        }

        ComPtr<ID3D11ShaderResourceView> srv;
        HRESULT hr = dev->CreateShaderResourceView(srcTex, &srvDesc, &srv);
        if (FAILED(hr))
        {
            static int s_SrvWarnCount = 0;
            if (s_SrvWarnCount++ < 5)
            {
                LogWarn("D3D11Normalizer: CreateShaderResourceView failed (srcFmt=%d, srvFmt=%d, arr=%u, bind=0x%X): hr=0x%08X",
                    (int)srcDesc.Format, (int)srvFormat, srcDesc.ArraySize, srcDesc.BindFlags, (uint32_t)hr);
            }
            return nullptr;
        }

        SrvCacheEntry& slot = m_SrvCache[evictIdx];
        slot.texPtr    = srcTex;
        slot.srvFormat = srvFormat;
        slot.width     = srcDesc.Width;
        slot.height    = srcDesc.Height;
        slot.arraySize = srcDesc.ArraySize;
        slot.lastUsed  = stamp;
        slot.srv       = srv;
        return slot.srv.Get();
    }

    bool D3D11Normalizer::CopyColor(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex, SharedTexture& dst, bool flipY, uint32_t activeW, uint32_t activeH)
    {
        if (!dev || !ctx || !srcTex || !dst.d3d11Tex || dst.width == 0 || dst.height == 0) return false;

        D3D11_TEXTURE2D_DESC srcDesc{};
        srcTex->GetDesc(&srcDesc);
        if (srcDesc.Width == 0 || srcDesc.Height == 0) return false;

        const uint32_t srcW = (activeW > 0) ? std::min(activeW, srcDesc.Width) : srcDesc.Width;
        const uint32_t srcH = (activeH > 0) ? std::min(activeH, srcDesc.Height) : srcDesc.Height;
        if (srcW == 0 || srcH == 0) return false;

        // Exact 1:1 native-resolution fast path (zero bilinear overhead)
        if (srcW == dst.width && srcH == dst.height)
        {
            if (!flipY && srcDesc.ArraySize == 1 && srcDesc.SampleDesc.Count == 1
                && StripSrgbFormat(srcDesc.Format) == StripSrgbFormat(dst.format))
            {
                D3D11_BOX box{ 0, 0, 0, srcW, srcH, 1 };
                ctx->CopySubresourceRegion(dst.d3d11Tex.Get(), 0, 0, 0, 0, srcTex, 0, &box);
                return true;
            }
            return DispatchCopy(dev, ctx, srcTex, srcDesc, dst, dst.width, dst.height, flipY ? 1u : 0u, 0u, GetSrvCompatibleFormat(srcDesc.Format, false), srcW, srcH);
        }

        // Aspect-scaled FullscreenWindow path (e.g. 2560x1440 HDRP camera output on a 3840x2160 SwapChain):
        // Hardware bilinear sample of [0..srcW, 0..srcH] into full [0..dst.width, 0..dst.height].
        return DispatchCopy(dev, ctx, srcTex, srcDesc, dst, dst.width, dst.height, flipY ? 1u : 0u, 3u, GetSrvCompatibleFormat(srcDesc.Format, false), srcW, srcH);
    }

    bool D3D11Normalizer::CopyDepth(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex, SharedTexture& dst, bool flipY, uint32_t activeW, uint32_t activeH)
    {
        if (!dev || !ctx || !srcTex || !dst.d3d11Tex) return false;
        D3D11_TEXTURE2D_DESC srcDesc{};
        srcTex->GetDesc(&srcDesc);
        const uint32_t reqW  = (activeW > 0) ? activeW : dst.width;
        const uint32_t reqH  = (activeH > 0) ? activeH : dst.height;
        const uint32_t copyW = std::min(reqW, std::min(dst.width, srcDesc.Width));
        const uint32_t copyH = std::min(reqH, std::min(dst.height, srcDesc.Height));
        if (copyW == 0 || copyH == 0) return false;
        return DispatchCopy(dev, ctx, srcTex, srcDesc, dst, copyW, copyH, flipY ? 1u : 0u, 1u, GetSrvCompatibleFormat(srcDesc.Format, true));
    }

    bool D3D11Normalizer::CopyMotionVectors(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* srcTex, SharedTexture& dst, bool flipY, uint32_t activeW, uint32_t activeH)
    {
        if (!dev || !ctx || !srcTex || !dst.d3d11Tex) return false;
        D3D11_TEXTURE2D_DESC srcDesc{};
        srcTex->GetDesc(&srcDesc);
        const uint32_t reqW  = (activeW > 0) ? activeW : dst.width;
        const uint32_t reqH  = (activeH > 0) ? activeH : dst.height;
        const uint32_t copyW = std::min(reqW, std::min(dst.width, srcDesc.Width));
        const uint32_t copyH = std::min(reqH, std::min(dst.height, srcDesc.Height));
        if (copyW == 0 || copyH == 0) return false;
        return DispatchCopy(dev, ctx, srcTex, srcDesc, dst, copyW, copyH, flipY ? 1u : 0u, 2u, GetSrvCompatibleFormat(srcDesc.Format, false));
    }

    bool D3D11Normalizer::CopyDepthAndMotionVectors(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* srcDepth,
        SharedTexture& dstDepth,
        ID3D11Texture2D* srcMv,
        SharedTexture& dstMv,
        bool flipY,
        uint32_t activeW,
        uint32_t activeH)
    {
        if (!m_Initialized || !dev || !ctx || !srcDepth || !srcMv
            || !dstDepth.d3d11Uav || !dstMv.d3d11Uav)
        {
            return CopyDepth(dev, ctx, srcDepth, dstDepth, flipY, activeW, activeH)
                && CopyMotionVectors(dev, ctx, srcMv, dstMv, flipY, activeW, activeH);
        }

        D3D11_TEXTURE2D_DESC dDesc{}, mDesc{};
        srcDepth->GetDesc(&dDesc);
        srcMv->GetDesc(&mDesc);

        const uint32_t reqW  = (activeW > 0) ? activeW : std::min(dstDepth.width, dstMv.width);
        const uint32_t reqH  = (activeH > 0) ? activeH : std::min(dstDepth.height, dstMv.height);
        const uint32_t copyW = std::min(reqW, std::min(std::min(dstDepth.width, dstMv.width), std::min(dDesc.Width, mDesc.Width)));
        const uint32_t copyH = std::min(reqH, std::min(std::min(dstDepth.height, dstMv.height), std::min(dDesc.Height, mDesc.Height)));
        if (copyW == 0 || copyH == 0)
            return false;

        const bool dArray = dDesc.ArraySize > 1;
        const bool mArray = mDesc.ArraySize > 1;
        if (dDesc.SampleDesc.Count > 1 || mDesc.SampleDesc.Count > 1 || dArray != mArray)
        {
            return CopyDepth(dev, ctx, srcDepth, dstDepth, flipY, copyW, copyH)
                && CopyMotionVectors(dev, ctx, srcMv, dstMv, flipY, copyW, copyH);
        }

        ID3D11ShaderResourceView* dSrv = GetOrCreateSrv(dev, srcDepth, dDesc, GetSrvCompatibleFormat(dDesc.Format, true));
        ID3D11ShaderResourceView* mSrv = GetOrCreateSrv(dev, srcMv,    mDesc, GetSrvCompatibleFormat(mDesc.Format, false));
        if (!dSrv || !mSrv)
            return false;

        const bool autoBatch = !m_BatchState.active;
        if (autoBatch)
            BeginBatch(ctx);

        CopyConstants cb{};
        cb.dstW         = copyW;
        cb.dstH         = copyH;
        cb.flipY        = flipY ? 1u : 0u;
        cb.linearToSrgb = 0u;
        if (!m_HasLastCb || std::memcmp(m_LastCb, &cb, sizeof(cb)) != 0)
        {
            ctx->UpdateSubresource(m_ConstBuf.Get(), 0, nullptr, &cb, 0, 0);
            std::memcpy(m_LastCb, &cb, sizeof(cb));
            m_HasLastCb = true;
        }

        ID3D11ShaderResourceView*  srvs[2] = { dSrv, mSrv };
        ID3D11UnorderedAccessView* uavs[2] = { dstDepth.d3d11Uav.Get(), dstMv.d3d11Uav.Get() };
        ID3D11Buffer*              cbs[1]  = { m_ConstBuf.Get() };
        ID3D11ComputeShader*       cs      = dArray ? m_CsDepthMv2DArray.Get() : m_CsDepthMv2D.Get();

        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        ctx->Dispatch((copyW + 15u) / 16u, (copyH + 7u) / 8u, 1u);

        ID3D11ShaderResourceView*  nullSrvs[2] = { nullptr, nullptr };
        ID3D11UnorderedAccessView* nullUavs[2] = { nullptr, nullptr };
        ctx->CSSetShaderResources(0, 2, nullSrvs);
        ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);

        if (autoBatch)
            EndBatch(ctx);
        return true;
    }

    bool D3D11Normalizer::DispatchCopy(
        ID3D11Device* dev,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* srcTex,
        const D3D11_TEXTURE2D_DESC& srcDesc,
        SharedTexture& dst,
        uint32_t copyW,
        uint32_t copyH,
        uint32_t flipY,
        uint32_t mode,
        DXGI_FORMAT srvFormat,
        uint32_t srcActiveW,
        uint32_t srcActiveH)
    {
        if (!m_Initialized || !dst.d3d11Uav || copyW == 0 || copyH == 0)
            return false;

        if (srcDesc.SampleDesc.Count > 1)
        {
            static bool s_LoggedMsaa = false;
            if (!s_LoggedMsaa)
            {
                s_LoggedMsaa = true;
                LogWarn("D3D11Normalizer: MSAA source texture (SampleCount=%u, fmt=%d, %ux%u) is unsupported for FG capture; disable MSAA and use DLSS/FSR/TAA",
                    srcDesc.SampleDesc.Count, (int)srcDesc.Format, srcDesc.Width, srcDesc.Height);
            }
            return false;
        }

        ID3D11ShaderResourceView* srv = GetOrCreateSrv(dev, srcTex, srcDesc, srvFormat);
        if (!srv)
            return false;

        const bool isArray  = srcDesc.ArraySize > 1;
        const bool isColor  = (mode == 0 || mode == 3);
        const bool isScaled = (mode == 3);
        const bool doSrgb   = (isColor && IsLinearFloatColorFormat(srcDesc.Format) && !IsLinearFloatColorFormat(dst.format));
        ID3D11ComputeShader* cs = nullptr;
        if (mode == 0)
        {
            if (doSrgb) cs = isArray ? m_CsColor2DArraySrgb.Get() : m_CsColor2DSrgb.Get();
            else        cs = isArray ? m_CsColor2DArray.Get()     : m_CsColor2D.Get();
        }
        else if (mode == 3)
        {
            if (doSrgb) cs = isArray ? m_CsColor2DArrayScaledSrgb.Get() : m_CsColor2DScaledSrgb.Get();
            else        cs = isArray ? m_CsColor2DArrayScaled.Get()     : m_CsColor2DScaled.Get();
        }
        else if (mode == 1) cs = isArray ? m_CsDepth2DArray.Get() : m_CsDepth2D.Get();
        else                cs = isArray ? m_CsMv2DArray.Get()    : m_CsMv2D.Get();

        const bool autoBatch = !m_BatchState.active;
        if (autoBatch)
            BeginBatch(ctx);

        CopyConstants cb{};
        cb.dstW         = copyW;
        cb.dstH         = copyH;
        cb.flipY        = flipY;
        cb.linearToSrgb = doSrgb ? 1u : 0u;
        if (isScaled)
        {
            const uint32_t effSrcW = (srcActiveW > 0 && srcActiveW <= srcDesc.Width) ? srcActiveW : srcDesc.Width;
            const uint32_t effSrcH = (srcActiveH > 0 && srcActiveH <= srcDesc.Height) ? srcActiveH : srcDesc.Height;
            const float invTexW = 1.0f / static_cast<float>(std::max<uint32_t>(1u, srcDesc.Width));
            const float invTexH = 1.0f / static_cast<float>(std::max<uint32_t>(1u, srcDesc.Height));
            cb.uvScaleX = static_cast<float>(effSrcW) * invTexW;
            cb.uvScaleY = static_cast<float>(effSrcH) * invTexH;
            cb.uvMinX   = 0.5f * invTexW;
            cb.uvMinY   = 0.5f * invTexH;
            cb.uvMaxX   = std::max(cb.uvMinX, (static_cast<float>(effSrcW) - 0.5f) * invTexW);
            cb.uvMaxY   = std::max(cb.uvMinY, (static_cast<float>(effSrcH) - 0.5f) * invTexH);
        }
        if (!m_HasLastCb || std::memcmp(m_LastCb, &cb, sizeof(cb)) != 0)
        {
            ctx->UpdateSubresource(m_ConstBuf.Get(), 0, nullptr, &cb, 0, 0);
            std::memcpy(m_LastCb, &cb, sizeof(cb));
            m_HasLastCb = true;
        }

        ID3D11ShaderResourceView*  srvs[1] = { srv };
        ID3D11UnorderedAccessView* uavs[1] = { dst.d3d11Uav.Get() };
        ID3D11Buffer*              cbs[1]  = { m_ConstBuf.Get() };

        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        if (isScaled)
        {
            ID3D11SamplerState* samps[1] = { m_LinearSampler.Get() };
            ctx->CSSetSamplers(0, 1, samps);
        }
        ctx->CSSetShaderResources(0, 1, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        if (isColor)
            ctx->Dispatch((copyW + 31u) / 32u, (copyH + 7u) / 8u, 1u);
        else
            ctx->Dispatch((copyW + 15u) / 16u, (copyH + 15u) / 16u, 1u);

        // Unbind SRV/UAV between dispatches to avoid D3D11 hazard warnings
        ID3D11ShaderResourceView*  nullSrvs[1] = { nullptr };
        ID3D11UnorderedAccessView* nullUavs[1] = { nullptr };
        ctx->CSSetShaderResources(0, 1, nullSrvs);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);

        if (autoBatch)
            EndBatch(ctx);
        return true;
    }
}
