// Standalone D3D11+D3D12 WARP + Mock Streamline unit test exercising the REAL production
// FgBackendDlss & SharedTexture/D3D11Normalizer code against every scenario from
// Docs/Audits/2026-12-06/UpscalerTuner-2.4.10-NVIDIA审计.md:
//   1. Fixed 1920x1200 (181 frames): 1 SetOptions, 1 config GetState, 2 periodic GetState, 180 gen / 2.00x
//   2. 2-step alternating DRS (1920/1792, 181 frames) WITH and WITHOUT pipeline DRS flag
//   3. 5-step cyclic DRS (1920..1792, 181 frames) on real D3D11<->D3D12 WARP 6-slot capacity pool (12 allocs vs 362)
//      + odd-size (853x479) sentinel border pixel readback verification
//   4. Display output resolution change (PreResize/PostResize) triggers clean reconfiguration
//   5. Reflex base-FPS cap rejection -> HandlesBaseFpsCap()==false -> rate-limited retry -> accepted
//   6. Legitimate 1x fullscreen menu (200 frames, status=eOk) -> 0 false HardResetDlssg / eOff calls;
//      genuine post-Alt+Tab moving-camera 1x -> HardResetDlssg fires cleanly
//   7. Frame token mismatch (capture 100,101,102 vs mainQueue [101,102]): SKIP(eOff) -> 101(reset=1) -> 102
//   8. SDK rejection (SetConstants / SetTagForFrame / SetOptions fail) in armed->fail->recover sequence
//   9. Explicit UI disappearing -> explicit null kBufferTypeUIColorAndAlpha clear tag emitted

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../bridge/FgBackendDlss.h"
#include "../bridge/FgSharedResources.h"

using Microsoft::WRL::ComPtr;
using namespace utfg;

static bool g_Ok = true;

static void Report(bool pass, const char* msg)
{
    g_Ok &= pass;
    printf("%s  %s\n", pass ? "PASS" : "FAIL", msg);
    fflush(stdout);
}

// Controllable mock Streamline SDK state
struct MockSlState
{
    uint32_t nextTokenId           = 1;
    uint32_t tokenStorage[1024]{};
    uint32_t tokenCursor           = 0;

    uint32_t setOptionsCalls       = 0;
    uint32_t setOptionsOnCalls     = 0;
    uint32_t setOptionsOffCalls    = 0;
    uint32_t configGetStateCalls   = 0;
    uint32_t periodicGetStateCalls = 0;
    uint32_t freeResourcesCalls    = 0;
    uint32_t reflexSetCalls        = 0;
    uint32_t depthTag1920Count     = 0;
    uint32_t depthTag1792Count     = 0;
    uint32_t uiClearTagCount       = 0;

    uint32_t pclRenderSubmitStart  = 0;
    uint32_t pclRenderSubmitEnd    = 0;

    uint32_t pendingPresented      = 0;
    uint32_t simulatedMultiplier   = 2;
    uint32_t maxInserted = 3;
    bool dynamic = true;
    sl::ReflexOptions reflex{};
    sl::DLSSGStatus simulatedStatus = sl::DLSSGStatus::eOk;

    bool failNextSetConstants      = false;
    bool failNextSetTag            = false;
    bool failNextSetOptions        = false;
    bool failNextReflexSet         = false;

    sl::DLSSGOptions lastOpts{};
    sl::Constants    lastConstants{};
    uint32_t         lastConstTokenId = 0;
    std::vector<uint32_t> constTokenLog;
    std::vector<bool>     constResetLog;

    void Reset()
    {
        nextTokenId           = 1;
        tokenCursor           = 0;
        setOptionsCalls       = 0;
        setOptionsOnCalls     = 0;
        setOptionsOffCalls    = 0;
        configGetStateCalls   = 0;
        periodicGetStateCalls = 0;
        freeResourcesCalls    = 0;
        reflexSetCalls        = 0;
        depthTag1920Count     = 0;
        depthTag1792Count     = 0;
        uiClearTagCount       = 0;
        pclRenderSubmitStart  = 0;
        pclRenderSubmitEnd    = 0;
        pendingPresented      = 0;
        simulatedMultiplier   = 2;
        maxInserted = 3;
        dynamic = true;
        reflex = {};
        simulatedStatus       = sl::DLSSGStatus::eOk;
        failNextSetConstants  = false;
        failNextSetTag        = false;
        failNextSetOptions    = false;
        failNextReflexSet     = false;
        lastOpts              = {};
        lastConstants         = {};
        lastConstTokenId      = 0;
        constTokenLog.clear();
        constResetLog.clear();
    }

    void SimulateArmedPresent()
    {
        pendingPresented += simulatedMultiplier;
    }
};

static MockSlState g_Sl;

static sl::Result MockGetNewFrameToken(sl::FrameToken*& token, const uint32_t* frameIndex)
{
    uint32_t id = (frameIndex && *frameIndex != 0) ? *frameIndex : g_Sl.nextTokenId++;
    uint32_t slot = g_Sl.tokenCursor++ % 1024u;
    g_Sl.tokenStorage[slot] = id;
    token = reinterpret_cast<sl::FrameToken*>(&g_Sl.tokenStorage[slot]);
    return sl::Result::eOk;
}

static sl::Result MockSetConstants(const sl::Constants& values, const sl::FrameToken& frame, const sl::ViewportHandle&)
{
    if (g_Sl.failNextSetConstants)
    {
        g_Sl.failNextSetConstants = false;
        return sl::Result::eErrorInvalidParameter;
    }
    const uint32_t tokId = *reinterpret_cast<const uint32_t*>(&frame);
    g_Sl.lastConstants    = values;
    g_Sl.lastConstTokenId = tokId;
    g_Sl.constTokenLog.push_back(tokId);
    g_Sl.constResetLog.push_back(values.reset == sl::Boolean::eTrue);
    return sl::Result::eOk;
}

static sl::Result MockSetTagForFrame(const sl::FrameToken&, const sl::ViewportHandle&, const sl::ResourceTag* tags, uint32_t numTags, sl::CommandBuffer*)
{
    if (g_Sl.failNextSetTag)
    {
        g_Sl.failNextSetTag = false;
        return sl::Result::eErrorInvalidParameter;
    }
    for (uint32_t i = 0; i < numTags; ++i)
    {
        if (tags[i].type == sl::kBufferTypeDepth && tags[i].resource != nullptr)
        {
            if (tags[i].extent.width == 1920) ++g_Sl.depthTag1920Count;
            else if (tags[i].extent.width == 1792) ++g_Sl.depthTag1792Count;
        }
        if (tags[i].type == sl::kBufferTypeUIColorAndAlpha && tags[i].resource == nullptr)
        {
            ++g_Sl.uiClearTagCount;
        }
    }
    return sl::Result::eOk;
}

static sl::Result MockDLSSGSetOptions(const sl::ViewportHandle&, const sl::DLSSGOptions& opts)
{
    if (g_Sl.failNextSetOptions && opts.mode != sl::DLSSGMode::eOff)
    {
        g_Sl.failNextSetOptions = false;
        return sl::Result::eErrorInvalidParameter;
    }
    ++g_Sl.setOptionsCalls;
    if (opts.mode == sl::DLSSGMode::eOff)
        ++g_Sl.setOptionsOffCalls;
    else
        ++g_Sl.setOptionsOnCalls;
    g_Sl.lastOpts = opts;
    return sl::Result::eOk;
}

static sl::Result MockDLSSGGetState(const sl::ViewportHandle&, sl::DLSSGState& state, const sl::DLSSGOptions* opts)
{
    if (opts != nullptr)
        ++g_Sl.configGetStateCalls;
    else
        ++g_Sl.periodicGetStateCalls;

    state = {};
    state.status = g_Sl.simulatedStatus;
    state.numFramesToGenerateMax = g_Sl.maxInserted;
    state.bIsDynamicMFGSupported = g_Sl.dynamic ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    state.numFramesActuallyPresented = g_Sl.pendingPresented;
    g_Sl.pendingPresented = 0; // Per SL SDK contract: resets on every GetState call
    return sl::Result::eOk;
}

static sl::Result MockReflexSetOptions(const sl::ReflexOptions& opts)
{
    g_Sl.reflex = opts;
    ++g_Sl.reflexSetCalls;
    if (g_Sl.failNextReflexSet)
    {
        g_Sl.failNextReflexSet = false;
        return sl::Result::eErrorInvalidParameter;
    }
    return sl::Result::eOk;
}

static sl::Result MockReflexSleep(const sl::FrameToken&)
{
    return sl::Result::eOk;
}

static sl::Result MockPCLSetMarker(sl::PCLMarker marker, const sl::FrameToken&)
{
    if (marker == sl::PCLMarker::eRenderSubmitStart) ++g_Sl.pclRenderSubmitStart;
    if (marker == sl::PCLMarker::eRenderSubmitEnd)   ++g_Sl.pclRenderSubmitEnd;
    return sl::Result::eOk;
}

static sl::Result MockFreeResources(sl::Feature, const sl::ViewportHandle&)
{
    ++g_Sl.freeResourcesCalls;
    return sl::Result::eOk;
}

namespace utfg
{
    struct DlssTestAccess
    {
        static void BindMock(FgBackendDlss& b, ID3D12Device* dev12, ID3D12CommandQueue* q12, uint32_t w, uint32_t h)
        {
            b.Shutdown();
            b.m_SlInitialized        = true;
            b.m_NativeDevice         = dev12;
            b.m_Device               = dev12;
            b.m_Queue                = q12;
            b.m_Width                = w;
            b.m_Height               = h;
            b.m_Format               = DXGI_FORMAT_R8G8B8A8_UNORM;
            b.m_BufferCount          = 4;
            b.m_MaxMultiplier        = static_cast<int>(g_Sl.maxInserted + 1);
            b.m_DynamicMfgSupported  = g_Sl.dynamic;
            b.m_slGetNewFrameToken   = &MockGetNewFrameToken;
            b.m_slSetConstants       = &MockSetConstants;
            b.m_slSetTagForFrame     = &MockSetTagForFrame;
            b.m_slDLSSGSetOptions    = &MockDLSSGSetOptions;
            b.m_slDLSSGGetState      = &MockDLSSGGetState;
            b.m_slReflexSetOptions   = &MockReflexSetOptions;
            b.m_slReflexSleep        = &MockReflexSleep;
            b.m_slPCLSetMarker       = &MockPCLSetMarker;
            b.m_slFreeResources      = &MockFreeResources;
            if (dev12 && SUCCEEDED(dev12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&b.m_DrainFence))))
                b.m_DrainEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }

        static void SimulatePresentMarkerEnd(FgBackendDlss& b)
        {
            if (b.m_PresentToken && b.m_slPCLSetMarker)
            {
                b.m_slPCLSetMarker(sl::PCLMarker::eRenderSubmitEnd, *b.m_PresentToken);
                b.m_PresentToken = nullptr;
            }
        }

        static uint32_t GetTokenQueueCount(const FgBackendDlss& b) { return b.m_TokenCount; }
        static uint64_t GetDiagTokenMismatch(const FgBackendDlss& b) { return b.m_DiagTokenMismatch; }
        static uint64_t GetDiagSetConstFail(const FgBackendDlss& b) { return b.m_DiagSetConstantsFail; }
        static uint64_t GetDiagSetTagFail(const FgBackendDlss& b) { return b.m_DiagSetTagFail; }
        static uint64_t GetDiagSetOptsFail(const FgBackendDlss& b) { return b.m_DiagSetOptionsFail; }
    };
}

static bool CreateWarpDevices(
    ComPtr<ID3D11Device>& dev11,
    ComPtr<ID3D11DeviceContext>& ctx11,
    ComPtr<ID3D12Device>& dev12,
    ComPtr<ID3D12CommandQueue>& q12,
    ComPtr<ID3D12CommandAllocator>& alloc12,
    ComPtr<ID3D12GraphicsCommandList>& cl12)
{
    D3D_FEATURE_LEVEL fl{};
    const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fls, 2, D3D11_SDK_VERSION, &dev11, &fl, &ctx11);
    if (FAILED(hr))
    {
        printf("  [info] WARP unavailable (hr=0x%08X), falling back to hardware D3D11/D3D12 adapter\n", (uint32_t)hr);
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, fls, 2, D3D11_SDK_VERSION, &dev11, &fl, &ctx11);
    }
    if (FAILED(hr)) { printf("  [err] D3D11CreateDevice hr=0x%08X\n", (uint32_t)hr); return false; }

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    hr = dev11.As(&dxgiDev);
    if (SUCCEEDED(hr)) hr = dxgiDev->GetAdapter(&adapter);
    if (FAILED(hr) || !adapter) { printf("  [err] GetAdapter hr=0x%08X\n", (uint32_t)hr); return false; }

    hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev12));
    if (FAILED(hr))
        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12));
    if (FAILED(hr)) { printf("  [err] D3D12CreateDevice hr=0x%08X\n", (uint32_t)hr); return false; }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&q12)))) return false;
    if (FAILED(dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc12)))) return false;
    if (FAILED(dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc12.Get(), nullptr, IID_PPV_ARGS(&cl12)))) return false;
    cl12->Close();
    return true;
}

static FgRuntimeConfig MakeDefaultRuntimeCfg()
{
    FgRuntimeConfig cfg{};
    cfg.structSize       = sizeof(cfg);
    cfg.enabled          = 1;
    cfg.preferredBackend = FG_BACKEND_DLSS_G;
    cfg.hudMode          = FG_HUD_HUDLESS_DIFF;
    cfg.dlssgMultiplier  = 2;
    cfg.reflexMode       = FG_REFLEX_ON;
    cfg.dlssgDynamicMode = FG_DLSSG_MODE_FIXED;
    return cfg;
}

static FgFrameInput MakeFrameInput(uint64_t frameId, uint32_t rw, uint32_t rh, uint32_t dw, uint32_t dh, float camX = 0.0f)
{
    FgFrameInput fd{};
    fd.structSize       = sizeof(fd);
    fd.frameIndex       = frameId;
    fd.renderWidth      = rw;
    fd.renderHeight     = rh;
    fd.displayWidth     = dw;
    fd.displayHeight    = dh;
    fd.cameraNear       = 0.5f;
    fd.cameraFar        = 10000.0f;
    fd.cameraFovYRad    = 1.04719755f;
    fd.cameraAspect     = static_cast<float>(dw) / static_cast<float>(dh);
    fd.frameTimeDeltaMs = 16.666f;
    fd.depthInverted    = 1;
    fd.cameraPos[0]     = camX;
    fd.cameraUp[1]      = 1.0f;
    fd.cameraRight[0]   = 1.0f;
    fd.cameraForward[2] = 1.0f;
    return fd;
}

extern "C" __declspec(dllexport) int __cdecl RunFgDlssUnitTest()
{
    g_Ok = true;
    ComPtr<ID3D11Device> dev11;
    ComPtr<ID3D11DeviceContext> ctx11;
    ComPtr<ID3D12Device> dev12;
    ComPtr<ID3D12CommandQueue> q12;
    ComPtr<ID3D12CommandAllocator> alloc12;
    ComPtr<ID3D12GraphicsCommandList> cl12;
    Report(CreateWarpDevices(dev11, ctx11, dev12, q12, alloc12, cl12), "Initialized D3D11 + D3D12 WARP test environment");
    if (!g_Ok) return 1;

    SharedTexture depthTex, mvTex, hudlessTex, uiTex;
    Report(depthTex.Ensure(dev11.Get(), dev12.Get(), 1920, 1200, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true)
        && mvTex.Ensure(dev11.Get(), dev12.Get(), 1920, 1200, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true)
        && hudlessTex.Ensure(dev11.Get(), dev12.Get(), 2880, 1800, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, true)
        && uiTex.Ensure(dev11.Get(), dev12.Get(), 2880, 1800, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, true),
        "Created real D3D11<->D3D12 WARP shared textures (1920x1200 depth/MV, 2880x1800 color/UI)");

    auto runFrame = [&](FgBackendDlss& b, const FgRuntimeConfig& cfg, const FgFrameInput& fd, uint64_t presentIdx,
                        bool drsFlag, bool includeUi, float capFps = 0.0f, uint32_t drsOptW = 0, uint32_t drsOptH = 0) -> bool
    {
        alloc12->Reset();
        cl12->Reset(alloc12.Get(), nullptr);
        depthTex.d3d12State   = D3D12_RESOURCE_STATE_COMMON;
        mvTex.d3d12State      = D3D12_RESOURCE_STATE_COMMON;
        hudlessTex.d3d12State = D3D12_RESOURCE_STATE_COMMON;
        uiTex.d3d12State      = D3D12_RESOURCE_STATE_COMMON;

        FgPresentFrameInputs in{};
        in.cmdList                 = cl12.Get();
        in.hudlessTex              = &hudlessTex;
        in.depthTex                = &depthTex;
        in.mvTex                   = &mvTex;
        in.uiTex                   = includeUi ? &uiTex : nullptr;
        in.frameData               = &fd;
        in.config                  = &cfg;
        in.displayWidth            = 2880;
        in.displayHeight           = 1800;
        in.backBufferFormat        = DXGI_FORMAT_R8G8B8A8_UNORM;
        in.frameIndex              = presentIdx;
        in.monitorRefreshHz        = 120.0f;
        in.baseFps                 = 60.0f;
        in.effectiveBaseFpsCap     = capFps;
        in.dynamicResolutionActive = drsFlag;
        in.drsOptimalWidth         = drsOptW;
        in.drsOptimalHeight        = drsOptH;

        bool usingExplicitUi = false;
        bool armed = b.PrepareFrame(in, usingExplicitUi);
        cl12->Close();
        if (armed)
        {
            DlssTestAccess::SimulatePresentMarkerEnd(b);
            g_Sl.SimulateArmedPresent();
        }
        return armed;
    };

    // === Test 1: Fixed 1920x1200 (181 host frames) ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        for (uint64_t f = 1; f <= 181; ++f)
        {
            b.OnMainThreadFrameStart(f);
            auto fd = MakeFrameInput(f, 1920, 1200, 2880, 1800);
            runFrame(b, cfg, fd, f, false, false);
        }
        bool drsOff = (static_cast<uint32_t>(g_Sl.lastOpts.flags) & static_cast<uint32_t>(sl::DLSSGFlags::eDynamicResolutionEnabled)) == 0;
        bool ok = g_Sl.setOptionsCalls == 1 && g_Sl.configGetStateCalls == 1 && g_Sl.periodicGetStateCalls == 2
            && b.GetActualGeneratedFrames() == 180 && std::fabs(b.GetMeasuredMultiplier() - 2.0f) < 0.01f
            && drsOff && g_Sl.depthTag1920Count == 181 && g_Sl.depthTag1792Count == 0;
        printf("  [info] T1 Fixed 1920: SetOpts=%u cfgGetState=%u perGetState=%u gen=%llu mult=%.2f drsOff=%d tags1920=%u\n",
            g_Sl.setOptionsCalls, g_Sl.configGetStateCalls, g_Sl.periodicGetStateCalls,
            (unsigned long long)b.GetActualGeneratedFrames(), b.GetMeasuredMultiplier(), drsOff ? 1 : 0, g_Sl.depthTag1920Count);
        Report(ok, "Test 1 (Fixed 1920x1200, 181f): 1 SetOptions, DRS OFF, 180 confirmed gen frames, 2.00x mult");
    }

    // === Test 2a: 2-step alternating DRS (1920 <-> 1792) WITH pipeline DRS flag ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        for (uint64_t f = 1; f <= 181; ++f)
        {
            b.OnMainThreadFrameStart(f);
            bool hi = (f % 2 == 1);
            auto fd = MakeFrameInput(f, hi ? 1920u : 1792u, hi ? 1200u : 1120u, 2880, 1800);
            runFrame(b, cfg, fd, f, true, false, 0.0f, 1856, 1160);
        }
        bool drsOn = (static_cast<uint32_t>(g_Sl.lastOpts.flags) & static_cast<uint32_t>(sl::DLSSGFlags::eDynamicResolutionEnabled)) != 0;
        bool ok = g_Sl.setOptionsCalls == 1 && g_Sl.configGetStateCalls == 1 && g_Sl.periodicGetStateCalls == 2
            && b.GetActualGeneratedFrames() == 180 && std::fabs(b.GetMeasuredMultiplier() - 2.0f) < 0.01f
            && drsOn && g_Sl.lastOpts.mvecDepthWidth == 1920 && g_Sl.lastOpts.dynamicResWidth == 1856
            && g_Sl.depthTag1920Count == 91 && g_Sl.depthTag1792Count == 90;
        printf("  [info] T2a DRS+Hint: SetOpts=%u cfgGetState=%u perGetState=%u gen=%llu mult=%.2f tags=91(%u)/90(%u)\n",
            g_Sl.setOptionsCalls, g_Sl.configGetStateCalls, g_Sl.periodicGetStateCalls,
            (unsigned long long)b.GetActualGeneratedFrames(), b.GetMeasuredMultiplier(),
            g_Sl.depthTag1920Count, g_Sl.depthTag1792Count);
        Report(ok, "Test 2a (2-step DRS + hint, 181f): 1 SetOptions, DRS ON, 180 gen / 2.00x, 91x1920 + 90x1792 tags");
    }

    // === Test 2b: 2-step alternating DRS WITHOUT hint (auto-detected on frame 2, unified GetState accumulator) ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        for (uint64_t f = 1; f <= 181; ++f)
        {
            b.OnMainThreadFrameStart(f);
            bool hi = (f % 2 == 1);
            auto fd = MakeFrameInput(f, hi ? 1920u : 1792u, hi ? 1200u : 1120u, 2880, 1800);
            runFrame(b, cfg, fd, f, false, false);
        }
        bool drsOn = (static_cast<uint32_t>(g_Sl.lastOpts.flags) & static_cast<uint32_t>(sl::DLSSGFlags::eDynamicResolutionEnabled)) != 0;
        bool ok = g_Sl.setOptionsCalls == 2 && g_Sl.periodicGetStateCalls >= 1
            && b.GetActualGeneratedFrames() >= 91 && std::fabs(b.GetMeasuredMultiplier() - 2.0f) < 0.01f
            && drsOn && g_Sl.depthTag1920Count == 91 && g_Sl.depthTag1792Count == 90;
        printf("  [info] T2b DRS Auto: SetOpts=%u cfgGetState=%u perGetState=%u gen=%llu mult=%.2f\n",
            g_Sl.setOptionsCalls, g_Sl.configGetStateCalls, g_Sl.periodicGetStateCalls,
            (unsigned long long)b.GetActualGeneratedFrames(), b.GetMeasuredMultiplier());
        Report(ok, "Test 2b (2-step DRS auto-detect, 181f): 2 SetOptions (vs 181), unified telemetry preserves 2.00x");
    }

    // === Test 3: 5-step cyclic DRS on 6-slot SharedTexture capacity pool + odd-size sentinel boundary readback ===
    {
        SharedTexture ringD[6], ringM[6];
        const uint32_t widths[5]  = { 1920, 1888, 1856, 1824, 1792 };
        const uint32_t heights[5] = { 1200, 1180, 1160, 1140, 1120 };
        uint32_t capW = 0, capH = 0;
        bool ensureOk = true;
        for (uint32_t f = 0; f < 181; ++f)
        {
            uint32_t s = f % 6;
            uint32_t k = f % 5;
            capW = (widths[k]  > capW) ? widths[k]  : capW;
            capH = (heights[k] > capH) ? heights[k] : capH;
            ensureOk &= ringD[s].Ensure(dev11.Get(), dev12.Get(), capW, capH, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true);
            ensureOk &= ringM[s].Ensure(dev11.Get(), dev12.Get(), capW, capH, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true);
        }
        uint64_t totalAllocs = 0;
        bool uniformCap = true;
        for (uint32_t s = 0; s < 6; ++s)
        {
            totalAllocs += ringD[s].allocationCount + ringM[s].allocationCount;
            uniformCap &= (ringD[s].width == 1920u && ringD[s].height == 1200u && ringM[s].width == 1920u && ringM[s].height == 1200u);
        }
        printf("  [info] T3 5-step DRS 6-slot capacity pool total allocations across 181 frames: %llu (expected 12, uniform1920=%d)\n",
            (unsigned long long)totalAllocs, uniformCap ? 1 : 0);
        Report(ensureOk && totalAllocs == 12u && uniformCap, "Test 3a (5-step cyclic DRS, 6-slot ring-wide pool, 181f): exactly 12 allocations & uniform 1920x1200 capacity");

        // Odd-size (853x479) active rect inside 1280x720 capacity texture with sentinel pixels outside active rect
        D3D11Normalizer norm;
        bool normInit = norm.Initialize(dev11.Get());
        SharedTexture capD, capM;
        bool capOk = capD.Ensure(dev11.Get(), dev12.Get(), 1280, 720, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true)
            && capM.Ensure(dev11.Get(), dev12.Get(), 1280, 720, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_SHADER_RESOURCE, true, true);

        const uint32_t actW = 853, actH = 479;
        // Fill capacity destination with sentinel values via UAV clear
        const float sentD[4] = { 0.777f, 0.777f, 0.777f, 0.777f };
        const float sentM[4] = { 0.33f, -0.44f, 0.0f, 0.0f };
        ctx11->ClearUnorderedAccessViewFloat(capD.d3d11Uav.Get(), sentD);
        ctx11->ClearUnorderedAccessViewFloat(capM.d3d11Uav.Get(), sentM);

        // Create 1280x720 source depth (R32_FLOAT) and MV (R32G32_FLOAT -> easier CPU fill, R16G16_FLOAT output)
        std::vector<float> srcDepthData(1280u * 720u, 0.5f);
        std::vector<float> srcMvData(1280u * 720u * 2u, 0.0f);
        // Bottom row y=0 (will flip to dst y=actH-1 = 478)
        for (uint32_t x = 0; x < actW; ++x)
        {
            srcDepthData[0u * 1280u + x] = 0.25f;
            srcMvData[(0u * 1280u + x) * 2u + 0u] = 0.125f;
            srcMvData[(0u * 1280u + x) * 2u + 1u] = -0.25f;
        }
        // Top active row y=actH-1 = 478 (will flip to dst y=0)
        for (uint32_t x = 0; x < actW; ++x)
        {
            srcDepthData[(actH - 1u) * 1280u + x] = 0.90f;
            srcMvData[((actH - 1u) * 1280u + x) * 2u + 0u] = -0.50f;
            srcMvData[((actH - 1u) * 1280u + x) * 2u + 1u] = 0.75f;
        }

        auto makeSrc = [&](DXGI_FORMAT fmt, const void* init, UINT pitch) -> ComPtr<ID3D11Texture2D>
        {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = 1280; d.Height = 720; d.MipLevels = 1; d.ArraySize = 1;
            d.Format = fmt; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{ init, pitch, 0 };
            ComPtr<ID3D11Texture2D> t;
            dev11->CreateTexture2D(&d, &sd, &t);
            return t;
        };
        auto srcD = makeSrc(DXGI_FORMAT_R32_FLOAT, srcDepthData.data(), 1280u * 4u);
        auto srcM = makeSrc(DXGI_FORMAT_R32G32_FLOAT, srcMvData.data(), 1280u * 8u);

        bool copyOk = normInit && capOk && srcD && srcM
            && norm.CopyDepthAndMotionVectors(dev11.Get(), ctx11.Get(), srcD.Get(), capD, srcM.Get(), capM, true, actW, actH);

        // Read back capD via staging texture and verify both corners + untouched outside sentinel pixels
        D3D11_TEXTURE2D_DESC stgDesc{};
        stgDesc.Width = 1280; stgDesc.Height = 720; stgDesc.MipLevels = 1; stgDesc.ArraySize = 1;
        stgDesc.Format = DXGI_FORMAT_R32_FLOAT; stgDesc.SampleDesc.Count = 1;
        stgDesc.Usage = D3D11_USAGE_STAGING; stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stgD;
        dev11->CreateTexture2D(&stgDesc, nullptr, &stgD);
        ctx11->CopyResource(stgD.Get(), capD.d3d11Tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        bool borderOk = false;
        if (copyOk && stgD && SUCCEEDED(ctx11->Map(stgD.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            auto at = [&](uint32_t x, uint32_t y) -> float
            {
                return reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch)[x];
            };
            float pTopLeft     = at(0, 0);              // expects 0.90 (flipped from row 478)
            float pBotRightIn  = at(actW - 1, actH - 1);// expects 0.25 (flipped from row 0, odd column 852!)
            float pOutRight    = at(actW, actH - 1);    // expects 0.777 sentinel!
            float pOutBottom   = at(actW - 1, actH);    // expects 0.777 sentinel!
            float pOutCorner   = at(actW, actH);        // expects 0.777 sentinel!
            ctx11->Unmap(stgD.Get(), 0);
            borderOk = std::fabs(pTopLeft - 0.90f) < 1e-3f
                && std::fabs(pBotRightIn - 0.25f) < 1e-3f
                && std::fabs(pOutRight - 0.777f) < 1e-3f
                && std::fabs(pOutBottom - 0.777f) < 1e-3f
                && std::fabs(pOutCorner - 0.777f) < 1e-3f;
            printf("  [info] T3b Odd 853x479 sentinel readback: TL=%.3f BR_in=%.3f OutR=%.3f OutB=%.3f OutC=%.3f\n",
                pTopLeft, pBotRightIn, pOutRight, pOutBottom, pOutCorner);
        }
        Report(borderOk, "Test 3b (Odd 853x479 in 1280x720 capacity): active flipY exact & outside sentinel untouched");
    }

    // === Test 4: Display output resolution change triggers clean reconfiguration ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        b.OnMainThreadFrameStart(1);
        runFrame(b, cfg, MakeFrameInput(1, 1920, 1200, 2880, 1800), 1, true, false);
        uint32_t beforeResizeOpts = g_Sl.setOptionsOnCalls;
        b.PreResize(1920, 1080, DXGI_FORMAT_R8G8B8A8_UNORM);
        b.PostResize(1920, 1080, DXGI_FORMAT_R8G8B8A8_UNORM);
        bool rearmed = false;
        for (uint64_t f = 2; f <= 12; ++f)
        {
            b.OnMainThreadFrameStart(f);
            if (runFrame(b, cfg, MakeFrameInput(f, 1280, 720, 1920, 1080), f, false, false))
                rearmed = true;
        }
        Report(beforeResizeOpts == 1 && rearmed && g_Sl.setOptionsOnCalls == 2
            && g_Sl.lastOpts.colorWidth == 1920 && g_Sl.lastOpts.colorHeight == 1080,
            "Test 4 (Output resolution resize 2880x1800 -> 1920x1080): cleanly reconfigures DLSS-G options");
    }

    // === Test 5: Reflex cap rejection -> HandlesBaseFpsCap()==false -> rate-limited retry -> accepted ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        g_Sl.failNextReflexSet = true;
        b.OnMainThreadFrameStart(1);
        runFrame(b, cfg, MakeFrameInput(1, 1920, 1200, 2880, 1800), 1, false, false, 60.0f);
        bool capFalseAfterReject = !b.HandlesBaseFpsCap();
        uint32_t callsAfter1 = g_Sl.reflexSetCalls;

        // Next 2 frames must NOT spam Reflex setter while in cooldown
        for (uint64_t f = 2; f <= 3; ++f)
        {
            b.OnMainThreadFrameStart(f);
            runFrame(b, cfg, MakeFrameInput(f, 1920, 1200, 2880, 1800), f, false, false, 60.0f);
        }
        bool noSpam = (g_Sl.reflexSetCalls == callsAfter1) && !b.HandlesBaseFpsCap();

        // Advance past 30-frame retry cooldown -> Reflex succeeds and takes ownership
        for (uint64_t f = 4; f <= 33; ++f)
        {
            b.OnMainThreadFrameStart(f);
            runFrame(b, cfg, MakeFrameInput(f, 1920, 1200, 2880, 1800), f, false, false, 60.0f);
        }
        bool capTrueAfterRetry = b.HandlesBaseFpsCap() && (g_Sl.reflexSetCalls == callsAfter1 + 1);
        Report(capFalseAfterReject && noSpam && capTrueAfterRetry,
            "Test 5 (Reflex cap rejection ownership): Hands cap back on failure, rate-limits retry, reclaims on success");
    }

    // === Test 6: Legitimate 1x fullscreen menu (200 frames, eOk) -> ZERO false hard resets ===
    {
        g_Sl.Reset();
        g_Sl.simulatedMultiplier = 1; // Simulating Streamline §6.5 fullscreen menu 1x pause with status==eOk
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        cfg.hudMode = FG_HUD_EXPLICIT_UI;
        uint32_t armedCount = 0;
        for (uint64_t f = 1; f <= 200; ++f)
        {
            b.OnMainThreadFrameStart(f);
            if (runFrame(b, cfg, MakeFrameInput(f, 1920, 1200, 2880, 1800, 0.0f), f, false, true))
                ++armedCount;
        }
        bool steadyNoReset = (armedCount == 200u && g_Sl.setOptionsOffCalls == 0u && g_Sl.freeResourcesCalls == 0u);

        // Now simulate genuine Alt+Tab focus regain + actively moving 3D camera + stuck at 1x -> MUST hard-reset!
        b.OnFocusOrModeReset();
        uint32_t freeBefore = g_Sl.freeResourcesCalls;
        for (uint64_t f = 201; f <= 360; ++f)
        {
            b.OnMainThreadFrameStart(f);
            runFrame(b, cfg, MakeFrameInput(f, 1920, 1200, 2880, 1800, static_cast<float>(f) * 2.0f), f, false, true);
        }
        bool postFocusRecovered = (g_Sl.freeResourcesCalls > freeBefore);
        Report(steadyNoReset && postFocusRecovered,
            "Test 6 (Watchdog menu vs Alt+Tab): 0 false hard resets in 200f 1x menu, real recovery on post-focus moving 1x stall");
    }

    // === Test 7: Frame token mismatch (capture 100,101,102 vs mainQueue [101,102]) ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        // Arm frame 99 first so DLSS-G is actively eOn before mismatch!
        b.OnMainThreadFrameStart(99);
        bool armed99 = runFrame(b, cfg, MakeFrameInput(99, 1920, 1200, 2880, 1800), 1, false, false);
        uint32_t offBefore = g_Sl.setOptionsOffCalls;

        // Pre-queue main-thread tokens 101 and 102 (100 missing!)
        b.OnMainThreadFrameStart(101);
        b.OnMainThreadFrameStart(102);
        g_Sl.constTokenLog.clear();
        g_Sl.constResetLog.clear();

        bool armed100 = runFrame(b, cfg, MakeFrameInput(100, 1920, 1200, 2880, 1800), 2, false, false);
        bool offSentOn100 = (g_Sl.setOptionsOffCalls == offBefore + 1u);
        uint32_t qAfter100 = DlssTestAccess::GetTokenQueueCount(b);

        bool armed101 = runFrame(b, cfg, MakeFrameInput(101, 1920, 1200, 2880, 1800), 3, false, false);
        bool armed102 = runFrame(b, cfg, MakeFrameInput(102, 1920, 1200, 2880, 1800), 4, false, false);

        bool ok = armed99 && !armed100 && offSentOn100 && qAfter100 == 2u
            && armed101 && armed102
            && g_Sl.constTokenLog.size() == 2u
            && g_Sl.constTokenLog[0] == 101u && g_Sl.constResetLog[0] == true
            && g_Sl.constTokenLog[1] == 102u
            && DlssTestAccess::GetDiagTokenMismatch(b) == 1u;
        Report(ok, "Test 7 (Token mismatch 100,101,102 vs [101,102]): SKIP+eOff on 100 (queue preserved), exact 101(reset=1) & 102");
    }

    // === Test 8: SDK rejection (SetConstants / SetTag / SetOptions fail) in armed->fail->recover ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();

        auto testInject = [&](bool& failFlag, uint64_t baseId) -> bool
        {
            // Step A: armed frame
            b.OnMainThreadFrameStart(baseId);
            if (!runFrame(b, cfg, MakeFrameInput(baseId, 1920, 1200, 2880, 1800), baseId, false, false))
                return false;
            uint32_t offBefore = g_Sl.setOptionsOffCalls;

            // Step B: injected SDK rejection
            failFlag = true;
            b.OnMainThreadFrameStart(baseId + 1);
            bool armedOnFail = runFrame(b, cfg, MakeFrameInput(baseId + 1, 1920, 1200, 2880, 1800), baseId + 1, false, false);
            bool offSent = (g_Sl.setOptionsOffCalls == offBefore + 1u);
            bool pclBalanced = (g_Sl.pclRenderSubmitStart == g_Sl.pclRenderSubmitEnd);

            // Step C: recovery frame must set reset=eTrue
            g_Sl.constResetLog.clear();
            b.OnMainThreadFrameStart(baseId + 2);
            bool armedRecover = runFrame(b, cfg, MakeFrameInput(baseId + 2, 1920, 1200, 2880, 1800), baseId + 2, false, false);
            bool resetOnRecover = (!g_Sl.constResetLog.empty() && g_Sl.constResetLog.back() == true);
            return !armedOnFail && offSent && pclBalanced && armedRecover && resetOnRecover;
        };

        bool okConst = testInject(g_Sl.failNextSetConstants, 10);
        bool okTag   = testInject(g_Sl.failNextSetTag,       20);
        // Trigger options call by toggling multiplier before injecting SetOptions failure
        b.OnMainThreadFrameStart(30);
        bool armed30 = runFrame(b, cfg, MakeFrameInput(30, 1920, 1200, 2880, 1800), 30, false, false);
        uint32_t offBeforeOpt = g_Sl.setOptionsOffCalls;
        cfg.dlssgMultiplier = 3;
        g_Sl.failNextSetOptions = true;
        b.OnMainThreadFrameStart(31);
        bool armed31 = runFrame(b, cfg, MakeFrameInput(31, 1920, 1200, 2880, 1800), 31, false, false);
        bool offOnOptFail = (g_Sl.setOptionsOffCalls == offBeforeOpt + 1u);
        g_Sl.constResetLog.clear();
        b.OnMainThreadFrameStart(32);
        bool armed32 = runFrame(b, cfg, MakeFrameInput(32, 1920, 1200, 2880, 1800), 32, false, false);
        bool okOpts = armed30 && !armed31 && offOnOptFail && armed32 && (!g_Sl.constResetLog.empty() && g_Sl.constResetLog.back());

        Report(okConst && okTag && okOpts && (g_Sl.pclRenderSubmitStart == g_Sl.pclRenderSubmitEnd)
            && DlssTestAccess::GetDiagSetConstFail(b) == 1u
            && DlssTestAccess::GetDiagSetTagFail(b) == 1u
            && DlssTestAccess::GetDiagSetOptsFail(b) == 1u,
            "Test 8 (SDK rejection armed->fail->recover): SetConstants, SetTag, SetOptions all return false, send eOff, keep PCL balanced, reset next");
    }

    // === Test 9: Explicit UI disappearing emits null kBufferTypeUIColorAndAlpha clear tag ===
    {
        g_Sl.Reset();
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        cfg.hudMode = FG_HUD_EXPLICIT_UI;

        b.OnMainThreadFrameStart(1);
        bool a1 = runFrame(b, cfg, MakeFrameInput(1, 1920, 1200, 2880, 1800), 1, false, true);
        uint32_t clearBefore = g_Sl.uiClearTagCount;
        b.OnMainThreadFrameStart(2);
        bool a2 = runFrame(b, cfg, MakeFrameInput(2, 1920, 1200, 2880, 1800), 2, false, false);
        Report(a1 && a2 && g_Sl.uiClearTagCount == clearBefore + 1u,
            "Test 9 (Explicit UI drop): emits explicit null kBufferTypeUIColorAndAlpha clear tag");
    }

    // A hardware capability limit and an observed multiplier are independent.
    for (unsigned profile = 0; profile < 4; ++profile)
    {
        g_Sl.Reset();
        const bool limited = profile == 0;
        const bool dynamic = profile == 3;
        g_Sl.maxInserted = limited ? 1 : 3;
        g_Sl.dynamic = !limited;
        g_Sl.simulatedMultiplier = limited ? 2 : (profile == 2 ? 4 : 3);
        FgBackendDlss b;
        DlssTestAccess::BindMock(b, dev12.Get(), q12.Get(), 2880, 1800);
        auto cfg = MakeDefaultRuntimeCfg();
        cfg.dlssgMultiplier = profile == 1 ? 3 : 4;
        cfg.dlssgDynamicMode = (limited || dynamic) ? FG_DLSSG_MODE_DYNAMIC : FG_DLSSG_MODE_FIXED;
        cfg.reflexMode = profile == 2 ? FG_REFLEX_ON_BOOST : FG_REFLEX_ON;
        bool ok = true;
        for (uint64_t frame = 1; frame <= 181; ++frame)
        {
            b.OnMainThreadFrameStart(frame);
            ok &= runFrame(b, cfg, MakeFrameInput(frame, 1920, 1200, 2880, 1800), frame, false, false,
                dynamic ? 0.f : 60.f);
        }
        ok &= g_Sl.lastOpts.mode == (dynamic ? sl::DLSSGMode::eDynamic : sl::DLSSGMode::eOn)
            && g_Sl.lastOpts.numFramesToGenerate == (limited ? 1u : (profile == 1 ? 2u : 3u))
            && g_Sl.lastOpts.dynamicTargetFrameRate == (dynamic ? 117.f : 0.f)
            && g_Sl.reflex.mode == (profile == 2 ? sl::ReflexMode::eLowLatencyWithBoost : sl::ReflexMode::eLowLatency)
            && g_Sl.reflex.frameLimitUs == (dynamic ? 0u : 16667u)
            && b.GetActualGeneratedFrames() == 180u * (g_Sl.simulatedMultiplier - 1u)
            && std::fabs(b.GetMeasuredMultiplier() - g_Sl.simulatedMultiplier) < 0.01f;
        const char* names[] = {"2x capability clamp", "3x fixed", "4x fixed + Boost", "Dynamic VRR 117 Hz"};
        Report(ok, names[profile]);
    }

    printf("RESULT=%s\n", g_Ok ? "PASS" : "FAIL");
    return g_Ok ? 0 : 1;
}
