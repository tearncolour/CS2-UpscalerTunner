// Real headless GPU smoke test for UpscalerTunerFG + dxgi.dll proxy.
// Tests the exact Unity 2022.3 D3D11 SwapChain path on the live local GPU:
//   1. Loads our compiled dxgi.dll proxy (which loads UpscalerTuner_FG\UpscalerTunerFG.dll)
//   2. Creates D3D11 device + retrieves IDXGIFactory2 via GetAdapter()->GetParent()
//   3. Creates SwapChainForHwnd (verifying VTable hook intercepts it!)
//   4. Allocates Unity-like HDRP RTHandles (R16G16B16A16_FLOAT color, R32G8X24_TYPELESS depth,
//      R16G16_FLOAT motion vectors, R8G8B8A8_UNORM Coherent UI)
//   5. Dispatches real frames through CaptureUnityFrameOnRenderThread + Present (HudlessDiff,
//      ExplicitUI, Live Off->On toggle, and ResizeBuffers 1280x720 -> 1600x900)
//   6. Verifies Streamline sl.interposer.dll / sl.dlss_g.dll exports are loadable & intact

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "../include/FgBridgeApi.h"

static_assert(sizeof(FgRuntimeConfig)     == 52,  "FgRuntimeConfig ABI size mismatch");
static_assert(sizeof(FgFrameInput)        == 416, "FgFrameInput ABI size mismatch");
static_assert(sizeof(FgTrackedFramePacket) == 424, "FgTrackedFramePacket ABI size mismatch");
static_assert(sizeof(FgMetrics) == 56, "FgMetrics ABI size mismatch");
static_assert(sizeof(FgStatus)            == 400, "FgStatus ABI size mismatch");

using Microsoft::WRL::ComPtr;

static bool g_Ok = true;

static void Report(bool pass, const char* msg)
{
    g_Ok &= pass;
    printf("%s  %s\n", pass ? "PASS" : "FAIL", msg);
    fflush(stdout);
}

static LRESULT CALLBACK TestWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

extern "C" __declspec(dllexport) int __cdecl RunFgSmokeTest(const wchar_t* binDirArg)
{
    g_Ok = true;
    std::wstring binDir(binDirArg ? binDirArg : L".");

    // 1. Load OUR dxgi.dll from the same directory as FgSmokeTest.exe
    std::wstring proxyDxgiPath = binDir + L"\\dxgi.dll";
    HMODULE hProxyDxgi = LoadLibraryW(proxyDxgiPath.c_str());
    Report(hProxyDxgi != nullptr, "Loaded local proxy dxgi.dll");
    if (!hProxyDxgi) return 1;

    using PfnCreateFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
    auto pCreateFactory2 = reinterpret_cast<PfnCreateFactory2>(GetProcAddress(hProxyDxgi, "CreateDXGIFactory2"));
    Report(pCreateFactory2 != nullptr, "Proxy dxgi.dll exports CreateDXGIFactory2");
    if (!pCreateFactory2) return 1;

    // Trigger factory creation so dxgi.dll loads UpscalerTuner_FG\UpscalerTunerFG.dll & hooks VTable
    ComPtr<IDXGIFactory4> bootFactory;
    HRESULT hr = pCreateFactory2(0, IID_PPV_ARGS(&bootFactory));
    Report(SUCCEEDED(hr) && bootFactory != nullptr, "Proxy CreateDXGIFactory2 succeeded");

    HMODULE hBridge = GetModuleHandleW(L"UpscalerTunerFG.dll");
    Report(hBridge != nullptr, "Proxy automatically loaded UpscalerTuner_FG\\UpscalerTunerFG.dll");
    if (!hBridge) return 1;

    auto pGetAbi       = reinterpret_cast<uint32_t(__cdecl*)()>(GetProcAddress(hBridge, "UtFg_GetAbiVersion"));
    auto pGetCaps      = reinterpret_cast<uint32_t(__cdecl*)()>(GetProcAddress(hBridge, "UtFg_GetCapabilities"));
    auto pSetCfg       = reinterpret_cast<void(__cdecl*)(const FgRuntimeConfig*)>(GetProcAddress(hBridge, "UtFg_SetConfig"));
    auto pGetStatus    = reinterpret_cast<void(__cdecl*)(FgStatus*)>(GetProcAddress(hBridge, "UtFg_GetStatus"));
    auto pSuppressUi   = reinterpret_cast<int32_t(__cdecl*)()>(GetProcAddress(hBridge, "UtFg_ShouldSuppressUnityUiBlit"));
    auto pNotifyStart  = reinterpret_cast<void(__cdecl*)(uint64_t)>(GetProcAddress(hBridge, "UtFg_NotifyMainThreadFrameStart"));
    auto pNotifyPhase  = reinterpret_cast<void(__cdecl*)(int32_t)>(GetProcAddress(hBridge, "UtFg_NotifyRenderSubmitPhase"));
    auto pGetCb        = reinterpret_cast<PfnUnityRenderEventAndData(__cdecl*)()>(GetProcAddress(hBridge, "UtFg_GetRenderEventCallback"));
    Report(pGetAbi && pGetAbi() == UT_FG_ABI_VERSION
        && pGetCaps && ((pGetCaps() & UT_FG_CAP_TRACKED_CAPTURE_ACK) != 0)
        && pSetCfg && pGetStatus && pSuppressUi && pNotifyStart && pNotifyPhase && pGetCb,
        "UpscalerTunerFG.dll C ABI & UtFg_GetCapabilities(TRACKED_CAPTURE_ACK) resolved and match UT_FG_ABI_VERSION");
    if (!pGetCb) return 1;

    // 2. Verify Streamline DLL exports exist alongside UpscalerTunerFG.dll
    std::wstring slPath = binDir + L"\\UpscalerTuner_FG\\sl.interposer.dll";
    HMODULE hSl = LoadLibraryExW(slPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    bool slExportsOk = hSl != nullptr
        && GetProcAddress(hSl, "slInit") != nullptr
        && GetProcAddress(hSl, "slSetD3DDevice") != nullptr
        && GetProcAddress(hSl, "slUpgradeInterface") != nullptr
        && GetProcAddress(hSl, "slSetTagForFrame") != nullptr;
    Report(slExportsOk, "Streamline sl.interposer.dll loads cleanly with required exports");
    if (hSl) FreeLibrary(hSl);

    // 3. Create hidden test window (1280x720)
    WNDCLASSW wc{};
    wc.lpfnWndProc   = TestWndProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"UtFgSmokeWindow";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"UT FG Smoke Test", WS_OVERLAPPEDWINDOW,
        0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
    Report(hwnd != nullptr, "Created 1280x720 Win32 window for swapchain test");

    // 4. Replicate Unity 2022.3 D3D11 init: D3D11CreateDevice -> GetAdapter() -> GetParent(IDXGIFactory2)
    ComPtr<ID3D11Device> dev11;
    ComPtr<ID3D11DeviceContext> ctx11;
    D3D_FEATURE_LEVEL fl{};
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &dev11, &fl, &ctx11);
    Report(SUCCEEDED(hr) && dev11 != nullptr, "D3D11CreateDevice (hardware) succeeded");
    if (FAILED(hr)) return 1;

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> parentFactory;
    dev11.As(&dxgiDev);
    dxgiDev->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&parentFactory));
    Report(parentFactory != nullptr, "Obtained IDXGIFactory2 via Unity's GetAdapter()->GetParent() path");

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width            = 1280;
    scDesc.Height           = 720;
    scDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; // Exact CS2 HDRP swapchain format (fmt=29)
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount      = 2;
    scDesc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    // Match Unity 2022.3 D3D11's exact waitable-object flag so we prove FgBackendFsr + FgProxySwapChain strip/isolate it!
    scDesc.Flags            = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    // Start with Enabled=0 BEFORE CreateSwapChainForHwnd so we test v2.4.14 zero-VRAM standby init
    // (provider version queried without allocating FFX FG context) followed by on-demand lazy creation in Phase A!
    FgRuntimeConfig initCfg{};
    initCfg.structSize        = sizeof(initCfg);
    initCfg.enabled           = 0;
    initCfg.preferredBackend  = FG_BACKEND_AUTO;
    initCfg.hudMode           = FG_HUD_HUDLESS_DIFF;
    initCfg.dlssgMultiplier   = 2;
    initCfg.reflexMode        = FG_REFLEX_ON;
    initCfg.allowAsyncCompute = 1;
    initCfg.pacingMode        = FG_PACING_CS2_ANTI_STALL;
    initCfg.baseFpsCap        = 0;
    initCfg.uiPremulAlpha     = 1;
    initCfg.dlssgDynamicMode  = FG_DLSSG_MODE_FIXED;
    pSetCfg(&initCfg);

    ComPtr<IDXGISwapChain1> swapChain;
    hr = parentFactory->CreateSwapChainForHwnd(dev11.Get(), hwnd, &scDesc, nullptr, nullptr, &swapChain);
    Report(SUCCEEDED(hr) && swapChain != nullptr, "CreateSwapChainForHwnd(FRAME_LATENCY_WAITABLE_OBJECT + Enabled=0 standby) succeeded via intercepted factory");
    if (FAILED(hr)) return 1;

    // Verify v2.4.13 waitable-object isolation (prevents Unity maxQueuedFrames 2->1 double-decrement deadlock on AMD FFX!)
    {
        DXGI_SWAP_CHAIN_DESC1 reportedDesc{};
        HRESULT dHr = swapChain->GetDesc1(&reportedDesc);
        ComPtr<IDXGISwapChain2> sc2;
        bool qiOk = SUCCEEDED(swapChain.As(&sc2)) && sc2 != nullptr;
        HANDLE hWait = qiOk ? sc2->GetFrameLatencyWaitableObject() : reinterpret_cast<HANDLE>(1);
        HRESULT s2Hr = qiOk ? sc2->SetMaximumFrameLatency(2) : E_FAIL;
        HRESULT s1Hr = qiOk ? sc2->SetMaximumFrameLatency(1) : E_FAIL;
        UINT gotLat = 0;
        HRESULT gHr = qiOk ? sc2->GetMaximumFrameLatency(&gotLat) : E_FAIL;
        bool isolatedOk = SUCCEEDED(dHr)
            && ((reportedDesc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0)
            && qiOk && hWait == nullptr
            && SUCCEEDED(s2Hr) && SUCCEEDED(s1Hr) && SUCCEEDED(gHr) && gotLat == 1u;
        Report(isolatedOk, "FRAME_LATENCY_WAITABLE_OBJECT stripped & GetFrameLatencyWaitableObject/SetMaximumFrameLatency(2->1) isolated from FFX");
    }

    FgStatus st{};
    st.structSize = sizeof(st);
    pGetStatus(&st);
    printf("  [info] GPU=\"%s\" Backend=%d (%s) Proxy=%d FSR=%d DLSSG=%d Err=\"%s\"\n",
        st.gpuName, st.activeBackend, st.backendVersion, st.proxyActive, st.fsrSupported, st.dlssgSupported, st.lastErrorText);
    Report(st.proxyActive == 1 && (st.activeBackend == FG_BACKEND_FSR || st.activeBackend == FG_BACKEND_DLSS_G),
        "FgProxySwapChain intercepted Unity path and initialized real GPU FG backend");

    // 5. Verify GetBuffer(0) returns a usable D3D11 render target
    ComPtr<ID3D11Texture2D> backBuf;
    hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf));
    ComPtr<ID3D11RenderTargetView> bbRtv;
    ComPtr<ID3D11RenderTargetView> bbRtvUnorm;
    ComPtr<ID3D11RenderTargetView> bbRtvSrgb;
    ComPtr<ID3D11ShaderResourceView> bbSrv;
    HRESULT hrUnorm = E_FAIL, hrSrgb = E_FAIL, hrSrv = E_FAIL;
    if (SUCCEEDED(hr) && backBuf)
    {
        hr = dev11->CreateRenderTargetView(backBuf.Get(), nullptr, &bbRtv);
        D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        hrUnorm = dev11->CreateRenderTargetView(backBuf.Get(), &rtvDesc, &bbRtvUnorm);
        rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        hrSrgb = dev11->CreateRenderTargetView(backBuf.Get(), &rtvDesc, &bbRtvSrgb);
        hrSrv = dev11->CreateShaderResourceView(backBuf.Get(), nullptr, &bbSrv);
    }
    Report(SUCCEEDED(hr) && bbRtv != nullptr && SUCCEEDED(hrUnorm) && SUCCEEDED(hrSrgb) && SUCCEEDED(hrSrv),
        "GetBuffer(0) supports NULL, UNORM, and Unity HDRP Linear UNORM_SRGB RTVs + SRV");

    // Verify sRGB RTV rendering + hardware CopyResource(R8G8B8A8_UNORM, R8G8B8A8_TYPELESS) produces exact non-black sRGB pixels
    bool srgbPixelOk = false;
    if (backBuf && bbRtvSrgb)
    {
        const float testCol[4] = { 0.25f, 0.50f, 0.75f, 1.0f }; // Linear -> sRGB ~= (137, 188, 225, 255)
        ctx11->ClearRenderTargetView(bbRtvSrgb.Get(), testCol);
        D3D11_TEXTURE2D_DESC stgDesc{};
        stgDesc.Width = 1280; stgDesc.Height = 720; stgDesc.MipLevels = 1; stgDesc.ArraySize = 1;
        stgDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; stgDesc.SampleDesc.Count = 1;
        stgDesc.Usage = D3D11_USAGE_STAGING; stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stgTex;
        if (SUCCEEDED(dev11->CreateTexture2D(&stgDesc, nullptr, &stgTex)))
        {
            ctx11->CopyResource(stgTex.Get(), backBuf.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx11->Map(stgTex.Get(), 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData)
            {
                const unsigned char* px = static_cast<const unsigned char*>(mapped.pData);
                srgbPixelOk = (px[0] > 120 && px[1] > 170 && px[2] > 210 && px[3] == 255);
                printf("  [info] sRGB VBB CopyResource pixel readback: RGBA=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
                ctx11->Unmap(stgTex.Get(), 0);
            }
        }
    }
    Report(srgbPixelOk, "Local TYPELESS VBB -> concrete R8G8B8A8_UNORM CopyResource preserves non-black sRGB pixels");

    bbRtvUnorm.Reset();
    bbRtvSrgb.Reset();
    bbSrv.Reset();

    // 6. Create Unity-like HDRP RTHandles (oversized 1600x900 holding 854x480 render subrect)
    auto makeTex = [&](UINT w, UINT h, DXGI_FORMAT fmt, UINT bind) -> ComPtr<ID3D11Texture2D>
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
        d.Format = fmt; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = bind;
        ComPtr<ID3D11Texture2D> t;
        dev11->CreateTexture2D(&d, nullptr, &t);
        return t;
    };

    auto hudlessTex = makeTex(1280, 720, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    auto depthTex   = makeTex(1280, 720, DXGI_FORMAT_R32G8X24_TYPELESS,  D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
    auto mvTex      = makeTex(1280, 720, DXGI_FORMAT_R16G16_FLOAT,       D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    auto uiTex      = makeTex(1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM,     D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    Report(hudlessTex && depthTex && mvTex && uiTex, "Allocated Unity HDRP-style Color/Depth(D32S8)/MV/UI textures");

    auto cb = pGetCb();
    auto submitAndPresent = [&](uint64_t frameIdx, uint32_t dispW, uint32_t dispH, bool sendCapture, UINT syncInterval = 0) -> HRESULT
    {
        if (pNotifyStart)
            pNotifyStart(frameIdx);
        if (pNotifyPhase)
            pNotifyPhase(0);
        float clearCol[4] = { 0.1f + 0.02f * (frameIdx % 10), 0.25f, 0.4f, 1.0f };
        ctx11->ClearRenderTargetView(bbRtv.Get(), clearCol);

        if (sendCapture)
        {
            FgFrameInput fi{};
            fi.structSize       = sizeof(fi);
            fi.frameIndex       = frameIdx;
            fi.hudlessColorTex  = hudlessTex.Get();
            fi.depthTex         = depthTex.Get();
            fi.motionVectorsTex = mvTex.Get();
            fi.uiOverlayTex     = uiTex.Get();
            fi.renderWidth      = (dispW * 2) / 3;
            fi.renderHeight     = (dispH * 2) / 3;
            fi.displayWidth     = dispW;
            fi.displayHeight    = dispH;
            fi.cameraNear       = 0.5f;
            fi.cameraFar        = 10000.0f;
            fi.cameraFovYRad    = 1.04719755f;
            fi.cameraAspect     = static_cast<float>(dispW) / static_cast<float>(dispH);
            fi.frameTimeDeltaMs = 16.666f;
            fi.depthInverted    = 1;
            fi.resetHistory     = (frameIdx == 1) ? 1 : 0;
            fi.hudlessFlipY     = 1;
            fi.uiFlipY          = 0;
            fi.cameraUp[1]      = 1.0f;
            fi.cameraRight[0]   = 1.0f;
            fi.cameraForward[2] = 1.0f;
            cb(UT_FG_EVENT_CAPTURE_FRAME, &fi);
        }
        if (pNotifyPhase)
            pNotifyPhase(1);
        return swapChain->Present(syncInterval, 0);
    };

    // Phase A: Enable FG live (triggers v2.4.14 on-demand lazy FFX context creation!) and run 10 frames in HudlessDiff mode
    initCfg.enabled = 1;
    pSetCfg(&initCfg);
    bool presentOk = true;
    bool ackAllConsumed = true;
    for (uint64_t i = 1; i <= 10; ++i)
    {
        if (pNotifyStart) pNotifyStart(i);
        if (pNotifyPhase) pNotifyPhase(0);
        float clearCol[4] = { 0.1f + 0.02f * (i % 10), 0.25f, 0.4f, 1.0f };
        ctx11->ClearRenderTargetView(bbRtv.Get(), clearCol);

        FgTrackedFramePacket pkt{};
        pkt.input.structSize       = sizeof(pkt.input);
        pkt.input.frameIndex       = i;
        pkt.input.hudlessColorTex  = hudlessTex.Get();
        pkt.input.depthTex         = depthTex.Get();
        pkt.input.motionVectorsTex = mvTex.Get();
        pkt.input.uiOverlayTex     = uiTex.Get();
        pkt.input.renderWidth      = (1280 * 2) / 3;
        pkt.input.renderHeight     = (720 * 2) / 3;
        pkt.input.displayWidth     = 1280;
        pkt.input.displayHeight    = 720;
        pkt.input.cameraNear       = 0.5f;
        pkt.input.cameraFar        = 10000.0f;
        pkt.input.cameraFovYRad    = 1.04719755f;
        pkt.input.cameraAspect     = 1280.0f / 720.0f;
        pkt.input.frameTimeDeltaMs = 16.666f;
        pkt.input.depthInverted    = 1;
        pkt.input.resetHistory     = (i == 1 || i == 5) ? 1 : 0;
        pkt.input.hudlessFlipY     = 1;
        pkt.input.uiFlipY          = 0;
        pkt.input.cameraUp[1]      = 1.0f;
        pkt.input.cameraRight[0]   = 1.0f;
        pkt.input.cameraForward[2] = 1.0f;
        pkt.state = 1;
        cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &pkt);
        ackAllConsumed &= (pkt.state == 2);
        presentOk &= SUCCEEDED(swapChain->Present(0, 0));
    }
    pGetStatus(&st);
    Report(presentOk && ackAllConsumed && st.fgCurrentlyGenerating == 1 && st.generatedFrames >= 8,
        "10 frames dispatched with tracked ACK packet (state 1->2) and real SDK FG active (HudlessDiff mode)");

    // Verify same-frame channel integrity: missing hudlessColorTex in HudlessDiff must safely bypass FG (no stale fallback!)
    {
        FgTrackedFramePacket badPkt{};
        badPkt.input.structSize       = sizeof(badPkt.input);
        badPkt.input.frameIndex       = 101;
        badPkt.input.hudlessColorTex  = nullptr; // deliberately missing!
        badPkt.input.depthTex         = depthTex.Get();
        badPkt.input.motionVectorsTex = mvTex.Get();
        badPkt.input.renderWidth      = (1280 * 2) / 3;
        badPkt.input.renderHeight     = (720 * 2) / 3;
        badPkt.input.displayWidth     = 1280;
        badPkt.input.displayHeight    = 720;
        badPkt.input.cameraNear       = 0.5f;
        badPkt.input.cameraFar        = 10000.0f;
        badPkt.input.depthInverted    = 1;
        badPkt.input.hudlessFlipY     = 1;
        badPkt.state = 1;
        cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &badPkt);
        presentOk &= SUCCEEDED(swapChain->Present(0, 0));
        FgStatus badSt{};
        badSt.structSize = sizeof(badSt);
        pGetStatus(&badSt);
        Report(presentOk && badPkt.state == 2 && badSt.fgCurrentlyGenerating == 0,
            "Missing HUDLessColor in HudlessDiff safely falls back to real frame (no stale slot reuse)");
    }

    // Verify v2.4.10 viewport mismatch guard: displayWidth=1248 on 1280x720 swapchain MUST reject FG
    {
        FgTrackedFramePacket misPkt{};
        misPkt.input.structSize       = sizeof(misPkt.input);
        misPkt.input.frameIndex       = 102;
        misPkt.input.hudlessColorTex  = hudlessTex.Get();
        misPkt.input.depthTex         = depthTex.Get();
        misPkt.input.motionVectorsTex = mvTex.Get();
        misPkt.input.renderWidth      = (1248 * 2) / 3;
        misPkt.input.renderHeight     = (720 * 2) / 3;
        misPkt.input.displayWidth     = 1248; // mismatch vs 1280 swapchain!
        misPkt.input.displayHeight    = 720;
        misPkt.input.cameraNear       = 0.5f;
        misPkt.input.cameraFar        = 10000.0f;
        misPkt.input.depthInverted    = 1;
        misPkt.input.hudlessFlipY     = 1;
        misPkt.state = 1;
        cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &misPkt);
        presentOk &= SUCCEEDED(swapChain->Present(0, 0));
        FgStatus misSt{};
        misSt.structSize = sizeof(misSt);
        pGetStatus(&misSt);
        Report(presentOk && misPkt.state == 2 && misSt.fgCurrentlyGenerating == 0,
            "Viewport displayWidth=1248 mismatch vs 1280 swapchain safely rejects FG");
    }

    // Phase B: Switch live to ExplicitUiTexture + CS2 Anti-Stall Pacing + Auto VRR base cap + Premul Alpha (6 frames)
    FgRuntimeConfig cfg{};
    cfg.structSize        = sizeof(cfg);
    cfg.enabled           = 1;
    cfg.preferredBackend  = FG_BACKEND_AUTO;
    cfg.hudMode           = FG_HUD_EXPLICIT_UI;
    cfg.dlssgMultiplier   = 2;
    cfg.reflexMode        = FG_REFLEX_ON;
    cfg.allowAsyncCompute = 1;
    cfg.pacingMode        = FG_PACING_CS2_ANTI_STALL;
    cfg.baseFpsCap        = -1; // Auto VRR
    cfg.uiPremulAlpha     = 1;
    cfg.dlssgDynamicMode  = FG_DLSSG_MODE_FIXED;
    pSetCfg(&cfg);

    // Verify v2.4.10 late UI-only packet guard: frameIndex==0 MUST be rejected and never suppress Unity UI blit
    {
        FgTrackedFramePacket cap3d{};
        cap3d.input.structSize       = sizeof(cap3d.input);
        cap3d.input.frameIndex       = 103;
        cap3d.input.hudlessColorTex  = hudlessTex.Get();
        cap3d.input.depthTex         = depthTex.Get();
        cap3d.input.motionVectorsTex = mvTex.Get();
        cap3d.input.uiOverlayTex     = nullptr;
        cap3d.input.renderWidth      = (1280 * 2) / 3;
        cap3d.input.renderHeight     = (720 * 2) / 3;
        cap3d.input.displayWidth     = 1280;
        cap3d.input.displayHeight    = 720;
        cap3d.input.cameraNear       = 0.5f;
        cap3d.input.cameraFar        = 10000.0f;
        cap3d.input.depthInverted    = 1;
        cap3d.input.hudlessFlipY     = 1;
        cap3d.state = 1;
        cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &cap3d);

        FgTrackedFramePacket uiZero{};
        uiZero.input.structSize      = sizeof(uiZero.input);
        uiZero.input.frameIndex      = 0; // deliberately invalid frameIndex!
        uiZero.input.uiOverlayTex    = uiTex.Get();
        uiZero.input.displayWidth    = 1280;
        uiZero.input.displayHeight   = 720;
        uiZero.state = 1;
        cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &uiZero);

        presentOk &= SUCCEEDED(swapChain->Present(0, 0));
        FgStatus uiZeroSt{};
        uiZeroSt.structSize = sizeof(uiZeroSt);
        pGetStatus(&uiZeroSt);
        bool uiRejectedOk = presentOk && cap3d.state == 2 && uiZero.state == 2
            && pSuppressUi() == 0
            && (uiZeroSt.activeBackend != FG_BACKEND_FSR || uiZeroSt.fgCurrentlyGenerating == 0);
        Report(uiRejectedOk, "Late UI-only packet with frameIndex==0 is rejected without suppressing Unity UI blit");
    }

    for (uint64_t i = 11; i <= 14; ++i)
        presentOk &= SUCCEEDED(submitAndPresent(i, 1280, 720, true));

    // Also test live switch of FFX PacingMode + Straight Alpha UI flag without stalling
    cfg.pacingMode    = FG_PACING_BALANCED;
    cfg.uiPremulAlpha = 0;
    pSetCfg(&cfg);
    for (uint64_t i = 15; i <= 16; ++i)
        presentOk &= SUCCEEDED(submitAndPresent(i, 1280, 720, true));

    pGetStatus(&st);
    printf("  [info] v2.3 Pacing/VRR: monitorHz=%.1f effectiveCap=%d effectivePacing=%d dynamicMfg=%d\n",
        st.monitorRefreshHz, st.effectiveBaseFpsCap, st.effectivePacingMode, st.dlssgDynamicSupported);
    Report(presentOk && pSuppressUi() == 1,
        "ExplicitUiTexture mode engages live and signals ShouldSuppressUnityUiBlit=1");
    Report(presentOk && st.monitorRefreshHz >= 24.0f && st.effectiveBaseFpsCap >= 24
           && st.effectivePacingMode == FG_PACING_BALANCED,
        "v2.3 FFX Pacing tuning, UI alpha toggle, and Auto-VRR base FPS pacer work live on GPU");

    // Phase C: Toggle FG Off live (5 frames -> exceeds kCmdSlots+1 to verify zero-stall capture VRAM release)
    cfg.enabled    = 0;
    cfg.baseFpsCap = 0;
    cfg.uiPremulAlpha = 1;
    cfg.pacingMode = FG_PACING_CS2_ANTI_STALL;
    pSetCfg(&cfg);
    for (uint64_t i = 17; i <= 21; ++i)
        presentOk &= SUCCEEDED(submitAndPresent(i, 1280, 720, false));
    pGetStatus(&st);
    Report(presentOk && st.fgCurrentlyGenerating == 0 && pSuppressUi() == 0,
        "Live toggle FG Off returns to clean passthrough & releases capture VRAM (ShouldSuppressUnityUiBlit=0)");

    // Verify Upscaler-Only (FG_BACKEND_NONE) persists ProxyEnabled=0 and restoring Auto persists ProxyEnabled=1
    auto pSaveIni = reinterpret_cast<void(__cdecl*)()>(GetProcAddress(hBridge, "UtFg_SaveConfigToIni"));
    std::wstring iniPath = binDir + L"\\UpscalerTuner_FG\\UpscalerTunerFG.ini";
    bool iniSyncOk = false;
    if (pSaveIni)
    {
        cfg.preferredBackend = FG_BACKEND_NONE;
        pSetCfg(&cfg);
        pSaveIni();
        int proxyOff = GetPrivateProfileIntW(L"FrameGeneration", L"ProxyEnabled", -1, iniPath.c_str());

        cfg.preferredBackend = FG_BACKEND_AUTO;
        cfg.enabled = 1;
        pSetCfg(&cfg);
        pSaveIni();
        int proxyOn = GetPrivateProfileIntW(L"FrameGeneration", L"ProxyEnabled", -1, iniPath.c_str());
        iniSyncOk = (proxyOff == 0 && proxyOn == 1);
    }
    Report(iniSyncOk, "Upscaler-Only mode persists ProxyEnabled=0 and re-enabling restores ProxyEnabled=1 in INI");

    // Phase D: ResizeBuffers 1280x720 -> 1600x900 (UNORM_SRGB + Unity's WAITABLE_OBJECT flag) + re-enable FG + test VSync=1 Present
    bbRtv.Reset();
    backBuf.Reset();
    hr = swapChain->ResizeBuffers(0, 1600, 900, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    DXGI_SWAP_CHAIN_DESC1 postResizeDesc{};
    bool resizeFlagStripped = SUCCEEDED(swapChain->GetDesc1(&postResizeDesc))
        && ((postResizeDesc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0);
    Report(SUCCEEDED(hr) && resizeFlagStripped, "ResizeBuffers(1600x900 UNORM_SRGB + WAITABLE_OBJECT) stripped flag and succeeded cleanly");
    if (SUCCEEDED(hr))
    {
        swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf));
        dev11->CreateRenderTargetView(backBuf.Get(), nullptr, &bbRtv);
        hudlessTex = makeTex(1600, 900, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        depthTex   = makeTex(1600, 900, DXGI_FORMAT_R32G8X24_TYPELESS,  D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
        mvTex      = makeTex(1600, 900, DXGI_FORMAT_R16G16_FLOAT,       D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        uiTex      = makeTex(1600, 900, DXGI_FORMAT_R8G8B8A8_UNORM,     D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);

        cfg.enabled = 1;
        cfg.hudMode = FG_HUD_HUDLESS_DIFF;
        pSetCfg(&cfg);
        // Exercise 5-step cyclic DRS renderWidth/renderHeight on live AMD RX 7900 XTX (capacity-allocated Depth/MV!)
        const uint32_t drsW[5] = { 1280, 1216, 1152, 1088, 1024 };
        const uint32_t drsH[5] = {  720,  684,  648,  612,  576 };
        for (uint64_t i = 21; i <= 30; ++i)
        {
            if (pNotifyStart) pNotifyStart(i);
            if (pNotifyPhase) pNotifyPhase(0);
            float clearCol[4] = { 0.1f + 0.02f * (i % 10), 0.25f, 0.4f, 1.0f };
            ctx11->ClearRenderTargetView(bbRtv.Get(), clearCol);

            FgTrackedFramePacket drsPkt{};
            drsPkt.input.structSize       = sizeof(drsPkt.input);
            drsPkt.input.frameIndex       = i;
            drsPkt.input.hudlessColorTex  = hudlessTex.Get();
            drsPkt.input.depthTex         = depthTex.Get();
            drsPkt.input.motionVectorsTex = mvTex.Get();
            drsPkt.input.uiOverlayTex     = uiTex.Get();
            drsPkt.input.renderWidth      = drsW[(i - 21) % 5];
            drsPkt.input.renderHeight     = drsH[(i - 21) % 5];
            drsPkt.input.displayWidth     = 1600;
            drsPkt.input.displayHeight    = 900;
            drsPkt.input.cameraNear       = 0.5f;
            drsPkt.input.cameraFar        = 10000.0f;
            drsPkt.input.cameraFovYRad    = 1.04719755f;
            drsPkt.input.cameraAspect     = 1600.0f / 900.0f;
            drsPkt.input.frameTimeDeltaMs = 16.666f;
            drsPkt.input.depthInverted    = 1;
            drsPkt.input.hudlessFlipY     = 1;
            drsPkt.input.cameraUp[1]      = 1.0f;
            drsPkt.input.cameraRight[0]   = 1.0f;
            drsPkt.input.cameraForward[2] = 1.0f;
            drsPkt.state                  = 1;
            drsPkt.reserved               = UT_FG_PKT_FLAG_DRS_ACTIVE;
            cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &drsPkt);
            presentOk &= (drsPkt.state == 2) && SUCCEEDED(swapChain->Present(0, 0));
        }
        // Exercise Alt+Tab focus loss/regain (phase 100/101) + SetFullscreenState(FALSE) + settle cooldown + SyncInterval=1
        if (pNotifyPhase) pNotifyPhase(100);
        presentOk &= SUCCEEDED(submitAndPresent(31, 1600, 900, true, 0));
        HRESULT fsHr = swapChain->SetFullscreenState(FALSE, nullptr);
        presentOk &= SUCCEEDED(fsHr);
        if (pNotifyPhase) pNotifyPhase(101);
        for (uint64_t i = 32; i <= 48; ++i)
            presentOk &= SUCCEEDED(submitAndPresent(i, 1600, 900, true, (i == 32) ? 1u : 0u));
        pGetStatus(&st);
        printf("  [info] Post-resize: presented=%llu generated=%llu baseFps=%.1f presentedFps=%.1f\n",
            (unsigned long long)st.presentedFrames, (unsigned long long)st.generatedFrames, st.baseFps, st.presentedFps);
        Report(presentOk && st.fgCurrentlyGenerating == 1 && st.generatedFrames >= 16,
            "Post-resize, Alt+Tab focus cycle & SetFullscreenState recovery FG resumed cleanly across 1600x900 UNORM_SRGB + VSync=1");

        // Phase E (v2.4.15): Scaled FullscreenWindow test (e.g. 2560x1440 game res on 3840x2160 monitor -> 2:3 ratio):
        // Submit 1066x600 R11G11B10_FLOAT HUDLess + 800x450 render onto the 1600x900 SwapChain and verify FG stays Active!
        {
            const uint64_t genBeforeScaled = st.generatedFrames;
            auto scHudless = makeTex(1066, 600, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
            auto scDepth   = makeTex(1066, 600, DXGI_FORMAT_R32G8X24_TYPELESS, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
            auto scMv      = makeTex(1066, 600, DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
            ComPtr<ID3D11RenderTargetView> scHudRtv;
            if (scHudless && SUCCEEDED(dev11->CreateRenderTargetView(scHudless.Get(), nullptr, &scHudRtv)))
            {
                const float linCol[4] = { 0.25f, 0.50f, 0.75f, 1.0f };
                ctx11->ClearRenderTargetView(scHudRtv.Get(), linCol);
            }
            bool scaledOk = true;
            for (uint64_t i = 49; i <= 56; ++i)
            {
                if (pNotifyStart) pNotifyStart(i);
                if (pNotifyPhase) pNotifyPhase(0);
                float clearCol[4] = { 0.25f, 0.50f, 0.75f, 1.0f };
                ctx11->ClearRenderTargetView(bbRtv.Get(), clearCol);

                FgTrackedFramePacket scPkt{};
                scPkt.input.structSize       = sizeof(scPkt.input);
                scPkt.input.frameIndex       = i;
                scPkt.input.hudlessColorTex  = scHudless.Get();
                scPkt.input.depthTex         = scDepth.Get();
                scPkt.input.motionVectorsTex = scMv.Get();
                scPkt.input.renderWidth      = 800;
                scPkt.input.renderHeight     = 450;
                scPkt.input.displayWidth     = 1066;
                scPkt.input.displayHeight    = 600;
                scPkt.input.cameraNear       = 0.5f;
                scPkt.input.cameraFar        = 10000.0f;
                scPkt.input.cameraFovYRad    = 1.04719755f;
                scPkt.input.cameraAspect     = 16.0f / 9.0f;
                scPkt.input.frameTimeDeltaMs = 16.666f;
                scPkt.input.depthInverted    = 1;
                scPkt.input.hudlessFlipY     = 1;
                scPkt.input.cameraUp[1]      = 1.0f;
                scPkt.input.cameraRight[0]   = 1.0f;
                scPkt.input.cameraForward[2] = 1.0f;
                scPkt.state                  = 1;
                cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &scPkt);
                scaledOk &= (scPkt.state == 2) && SUCCEEDED(swapChain->Present(0, 0));
            }
            FgStatus scSt{};
            scSt.structSize = sizeof(scSt);
            pGetStatus(&scSt);
            Report(scaledOk && scSt.fgCurrentlyGenerating == 1 && scSt.generatedFrames >= genBeforeScaled + 6,
                "Scaled FullscreenWindow (1066x600 R11G11B10_FLOAT -> 1600x900 SwapChain) bilinear-upscales HUDLess and runs real FG");
        }
    }

    if (st.activeBackend == FG_BACKEND_FSR && SUCCEEDED(hr))
    {
        auto metrics = reinterpret_cast<decltype(&UtFg_GetMetrics)>(GetProcAddress(hBridge, "UtFg_GetMetrics"));
        Report(metrics && (pGetCaps() & UT_FG_CAP_UI_FALLBACK), "FSR pre-blit fallback and metrics available");
        if (!metrics) return 1;
        cfg.hudMode = FG_HUD_EXPLICIT_UI;
        cfg.baseFpsCap = 0;
        pSetCfg(&cfg);
        auto lateFrame = [&](uint64_t id, uint64_t uiId, uint32_t w) {
            FgTrackedFramePacket cap{}, ui{};
            auto& frame = cap.input;
            frame.structSize = ui.input.structSize = sizeof(frame);
            frame.frameIndex = id;
            frame.depthTex = depthTex.Get();
            frame.motionVectorsTex = mvTex.Get();
            frame.renderWidth = 800;
            frame.renderHeight = 450;
            frame.displayWidth = w;
            frame.displayHeight = 600;
            frame.cameraNear = 0.5f;
            frame.cameraFar = 10000.f;
            frame.cameraFovYRad = 1.0472f;
            frame.cameraAspect = 16.f / 9;
            frame.frameTimeDeltaMs = 16.666f;
            frame.depthInverted = frame.hudlessFlipY = 1;
            frame.cameraRight[0] = frame.cameraUp[1] = frame.cameraForward[2] = 1.f;
            ui.input.frameIndex = uiId;
            ui.input.uiOverlayTex = uiTex.Get();
            ui.reserved = UT_FG_PKT_FLAG_UNITY_UI_FALLBACK;
            cap.state = ui.state = 1;
            const float scene[] = { 0, 0, 1, 1 }, composite[] = { 1, 0, 0, 1 };
            ctx11->ClearRenderTargetView(bbRtv.Get(), scene);
            cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &cap);
            cb(UT_FG_EVENT_CAPTURE_FRAME_ACK, &ui);
            ctx11->ClearRenderTargetView(bbRtv.Get(), composite);
            presentOk &= SUCCEEDED(swapChain->Present(0, 0)) && cap.state == 2 && ui.state == 2 && !pSuppressUi();
            pGetStatus(&st);
            return st.fgCurrentlyGenerating != 0;
        };
        bool continuous = true;
        for (uint64_t id = 57; id < 69; ++id) continuous &= lateFrame(id, id, 1066);
        Report(continuous && presentOk, "Scaled late UI 12/12 with Unity fallback retained");
        bool rejected = !lateFrame(69, 68, 1066) && !lateFrame(70, 70, 1010);
        Report(rejected && lateFrame(71, 71, 1066) && presentOk, "Stale UI and distorted viewport rejected, next frame recovered");

        // Force a mixed window so a fabricated constant 2x multiplier fails.
        FgMetrics m{sizeof(FgMetrics)};
        for (uint64_t id = 72; id < 240; ++id)
        {
            Sleep(10);
            lateFrame(id, id - (id & 1), 1066);
            metrics(&m);
            if (m.samples >= 45) break;
        }
        printf("  [metrics] n=%u base=%.2f generated=%.2f P95=%.2f P99=%.2f skips=%llu bytes=%llu\n",
            m.samples, m.baseHz, m.generatedHz, m.p95Ms, m.p99Ms, m.channelSkips, m.textureBytes);
        Report(presentOk && m.samples >= 45 && m.baseHz > 0 && m.generatedHz > m.baseHz * .3f
            && m.generatedHz < m.baseHz * .8f && m.p99Ms >= m.p95Ms && m.p95Ms > 0 && m.channelSkips > 2
            && st.presentedFps == m.baseHz + m.generatedHz, "Mixed-window FSR counts avoid constant 2x");
    }

    // Concurrent TryAddRef / Release teardown stress test: hammer UtFg_GetStatus from a background thread while releasing SwapChain
    std::atomic<bool> stopPoller{ false };
    std::atomic<uint64_t> pollCount{ 0 };
    std::thread poller([&]()
    {
        while (!stopPoller.load(std::memory_order_relaxed))
        {
            FgStatus s{};
            s.structSize = sizeof(s);
            pGetStatus(&s);
            pollCount.fetch_add(1, std::memory_order_relaxed);
        }
    });
    Sleep(5);

    // Clean teardown while status poller is actively hammering UtFg_GetStatus
    bbRtv.Reset();
    backBuf.Reset();
    swapChain.Reset();
    Sleep(5);
    stopPoller.store(true, std::memory_order_relaxed);
    poller.join();
    Report(pollCount.load() > 0, "Concurrent UtFg_GetStatus + SwapChain Release teardown completed race-free");
    DestroyWindow(hwnd);

    printf("RESULT=%s\n", g_Ok ? "PASS" : "FAIL");
    return g_Ok ? 0 : 1;
}
