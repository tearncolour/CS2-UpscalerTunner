#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// UpscalerTuner Frame Generation Bridge — Shared C ABI
// Used by:
//   1. dxgi.dll proxy (in CS2 game root)
//   2. UpscalerTunerFG.dll (in <GameRoot>\UpscalerTuner_FG\)
//   3. UpscalerTuner.dll (C# Harmony mod via P/Invoke + CommandBuffer.IssuePluginEventAndData)
// -----------------------------------------------------------------------------

#define UT_FG_ABI_VERSION 2u

enum FgBackendType : int32_t
{
    FG_BACKEND_NONE   = 0,
    FG_BACKEND_AUTO   = 1,  // Startup preference: NVIDIA RTX40/50 -> DLSS-G, else FSR 3.1/4 FG
    FG_BACKEND_FSR    = 2,  // AMD FidelityFX SDK v2.4.0 FrameGen (FSR 3.1.5 / FSR 4.0.2)
    FG_BACKEND_DLSS_G = 3,  // NVIDIA Streamline v2.14.16 DLSS-G (2x / 3x / 4x) + Reflex
};

enum FgHudMode : int32_t
{
    FG_HUD_HUDLESS_DIFF = 0, // BackBuffer has UI, HudlessColor is pure 3D; FG extracts UI diff cleanly
    FG_HUD_EXPLICIT_UI  = 1, // BackBuffer is HUDless 3D (UI blit suppressed), UI texture registered directly
    FG_HUD_NONE         = 2, // No HUD separation (fallback / A/B testing)
};

enum FgReflexMode : int32_t
{
    FG_REFLEX_OFF       = 0,
    FG_REFLEX_ON        = 1,
    FG_REFLEX_ON_BOOST  = 2,
};

enum FgDebugOverlayFlags : uint32_t
{
    FG_DEBUG_NONE         = 0u,
    FG_DEBUG_TEAR_LINES   = 1u << 0,
    FG_DEBUG_RESET_IND    = 1u << 1,
    FG_DEBUG_VIEW         = 1u << 2,
    FG_DEBUG_PACING_LINES = 1u << 3,
};

// AMD FFX SwapChain frame pacing presets (see ffx_framegeneration_api_types.h)
enum FgPacingMode : int32_t
{
    FG_PACING_CS2_ANTI_STALL    = 0, // safetyMargin=0.05ms, variance=0.30, hybridSpin+waitFence (frees CPU core, prevents downtown FPS lock-in)
    FG_PACING_BALANCED          = 1, // safetyMargin=0.10ms, variance=0.15, hybridSpin+waitFence
    FG_PACING_LOW_VARIANCE      = 2, // safetyMargin=0.10ms, variance=0.10, hybridSpin=false, waitFence=true (PresentMon lowest variance)
    FG_PACING_AMD_DEFAULT_SPIN  = 3, // Stock AMD SDK default (0.10ms, 0.10, busy spinlock)
};

// NVIDIA Streamline DLSS-G mode selection
enum FgDlssgDynamicMode : int32_t
{
    FG_DLSSG_MODE_FIXED   = 0, // Fixed multiplier (2x / 3x / 4x)
    FG_DLSSG_MODE_AUTO    = 1, // sl::DLSSGMode::eAuto (pauses on static menus/low motion)
    FG_DLSSG_MODE_DYNAMIC = 2, // sl::DLSSGMode::eDynamic (RTX 50 Dynamic MFG targeting monitor refresh - 3Hz)
};

// Runtime configuration synced live from C# Options UI (no restart needed for toggles)
struct FgRuntimeConfig
{
    uint32_t structSize;            // sizeof(FgRuntimeConfig) == 52
    int32_t  enabled;               // 0 = Off (passthrough), 1 = Frame Generation On
    int32_t  preferredBackend;      // FgBackendType (persisted to INI; switching FSR<->DLSS requires restart)
    int32_t  hudMode;               // FgHudMode
    int32_t  dlssgMultiplier;       // 2, 3, or 4 (numFramesToGenerate = multiplier - 1, clamped to GPU max)
    int32_t  reflexMode;            // FgReflexMode (DLSS-G forces at least FG_REFLEX_ON while active)
    int32_t  allowAsyncCompute;     // 0 or 1 (FSR FG async workload flag)
    int32_t  flipMotionVectorY;     // 0 = auto verified top-down (+renderH), 1 = invert Y sign (-renderH)
    uint32_t debugFlags;            // FgDebugOverlayFlags
    int32_t  pacingMode;            // FgPacingMode (AMD FFX SwapChain frame pacing & CPU spinlock control)
    int32_t  baseFpsCap;            // 0 = Off, -1 = Auto VRR ((RefreshHz - 3) / mult), 30..180 = manual base FPS cap
    int32_t  uiPremulAlpha;         // 1 = Premultiplied alpha (Coherent default), 0 = Straight alpha
    int32_t  dlssgDynamicMode;      // FgDlssgDynamicMode (NVIDIA Streamline Fixed / Auto / Dynamic MFG)
};

// Per-frame engine inputs passed from C# FrameGenCapturePass via IssuePluginEventAndData
// (executed strictly on Unity's Render Thread!)
struct FgFrameInput
{
    uint32_t structSize;            // sizeof(FgFrameInput)
    uint64_t frameIndex;            // Monotonic frame ID
    void*    hudlessColorTex;       // ID3D11Texture2D* (HDRP cameraColorBuffer at AfterPostProcess, bottom-up)
    void*    depthTex;              // ID3D11Texture2D* (HDRP cameraDepthBuffer, bottom-up, Reverse-Z)
    void*    motionVectorsTex;      // ID3D11Texture2D* (HDRP cameraMotionVectorsBuffer, bottom-up)
    void*    uiOverlayTex;          // ID3D11Texture2D* (Coherent UIView.ViewTexture, top-down, premul alpha)

    uint32_t renderWidth;
    uint32_t renderHeight;
    uint32_t displayWidth;
    uint32_t displayHeight;

    float    jitterX;               // HDRP taaJitter.x (subpixel render space)
    float    jitterY;               // HDRP taaJitter.y (subpixel render space)
    float    cameraNear;            // camera.nearClipPlane
    float    cameraFar;             // camera.farClipPlane
    float    cameraFovYRad;         // vertical FOV in radians
    float    cameraAspect;          // aspect ratio
    float    frameTimeDeltaMs;      // Time.unscaledDeltaTime * 1000.0f

    int32_t  depthInverted;         // 1 for CS2 HDRP Reverse-Z
    int32_t  resetHistory;          // 1 on camera cut / teleport / mode change
    int32_t  hudlessFlipY;          // 1 for HDRP RTHandles (bottom-up -> top-down)
    int32_t  uiFlipY;               // 0 for Coherent UIView.ViewTexture (already top-down)

    float    cameraPos[3];
    float    cameraUp[3];
    float    cameraRight[3];
    float    cameraForward[3];

    // Row-major 4x4 matrices (un-jittered) for NVIDIA Streamline DLSS-G
    float    viewToClip[16];
    float    clipToView[16];
    float    clipToPrevClip[16];
    float    prevClipToClip[16];
};

// Live telemetry returned to C# Options UI
struct FgStatus
{
    uint32_t structSize;            // sizeof(FgStatus)
    uint32_t abiVersion;            // UT_FG_ABI_VERSION
    int32_t  proxyActive;           // 1 if dxgi.dll proxy intercepted main swapchain
    int32_t  activeBackend;         // FgBackendType currently initialized (FG_BACKEND_FSR / FG_BACKEND_DLSS_G / NONE)
    int32_t  fgCurrentlyGenerating; // 1 if FG ran on the latest presented frame
    int32_t  fsrSupported;          // 1 if AMD FFX FG DLL loaded & context ready
    int32_t  dlssgSupported;        // 1 if NVIDIA Streamline DLSS-G supported on this GPU
    int32_t  dlssgMaxMultiplier;    // 2 for RTX 40, up to 4+ for RTX 50
    int32_t  hudModeActive;         // FgHudMode actually used last frame
    int32_t  lastErrorCode;         // 0 = OK
    uint64_t presentedFrames;       // Total frames passed through FgProxySwapChain::Present
    uint64_t generatedFrames;       // Frames where FG interpolation was active
    float    baseFps;               // Smoothed real game FPS (pre-FG)
    float    presentedFps;          // Estimated display FPS (with FG multiplier)
    char     backendVersion[64];    // e.g. "FSR 3.1.6" / "FSR 4.0.2" / "DLSS-G 2.14.16"
    char     gpuName[128];          // Adapter description
    char     lastErrorText[128];    // Human-readable diagnostic if something failed
    float    monitorRefreshHz;      // Detected monitor refresh rate (e.g. 144.0f, 165.0f, 60.0f)
    int32_t  effectiveBaseFpsCap;   // Active base FPS cap currently enforced (0 = uncapped)
    int32_t  effectivePacingMode;   // Active FgPacingMode applied on backend
    int32_t  dlssgDynamicSupported; // 1 if RTX 50 Dynamic MFG is supported
};

// Render thread event IDs for Unity CommandBuffer.IssuePluginEventAndData
#define UT_FG_EVENT_CAPTURE_FRAME     0x46470001
#define UT_FG_EVENT_CAPTURE_FRAME_ACK 0x46470002

// Capability bitmask returned by UtFg_GetCapabilities() for safe mixed-version C#/native handshakes
#define UT_FG_CAP_TRACKED_CAPTURE_ACK (1u << 0)

#define UT_FG_CAP_UI_FALLBACK (1u << 1)
#define UT_FG_PKT_FLAG_UNITY_UI_FALLBACK (1u << 1)

// Separate optional export keeps ABI 2's 400-byte FgStatus compatible.
struct FgMetrics {
    uint32_t structSize;
    uint32_t samples;
    float baseHz;
    float generatedHz;
    float p95Ms;
    float p99Ms;
    uint64_t channelSkips;
    uint64_t backendSkips;
    uint64_t historyResets;
    uint64_t textureBytes;
};

// Optional per-packet flag bits carried in FgTrackedFramePacket::reserved (zero ABI size change)
#define UT_FG_PKT_FLAG_DRS_ACTIVE     (1u << 0) // Pipeline Dynamic Resolution Scaling is actively varying render rect

// Tracked packet layout for UT_FG_EVENT_CAPTURE_FRAME_ACK (state: 0=free, 1=queued, 2=consumed by Render Thread)
struct FgTrackedFramePacket
{
    struct FgFrameInput input;
    volatile long       state;
    uint32_t            reserved;
};

typedef void(__stdcall* PfnUnityRenderEventAndData)(int eventId, void* data);

#ifdef UT_FG_EXPORTS
#define UT_FG_API __declspec(dllexport)
#else
#define UT_FG_API __declspec(dllimport)
#endif

// C ABI exported by UpscalerTunerFG.dll
UT_FG_API uint32_t __cdecl UtFg_GetAbiVersion(void);
UT_FG_API uint32_t __cdecl UtFg_GetCapabilities(void);
UT_FG_API void     __cdecl UtFg_SetConfig(const FgRuntimeConfig* cfg);
UT_FG_API void     __cdecl UtFg_GetConfig(FgRuntimeConfig* outCfg);
UT_FG_API void     __cdecl UtFg_GetMetrics(FgMetrics* outMetrics);
UT_FG_API void     __cdecl UtFg_GetStatus(FgStatus* outStatus);
UT_FG_API void     __cdecl UtFg_SaveConfigToIni(void);
UT_FG_API int32_t  __cdecl UtFg_ShouldSuppressUnityUiBlit(void);
UT_FG_API void     __cdecl UtFg_NotifyMainThreadFrameStart(uint64_t frameIndex);
UT_FG_API void     __cdecl UtFg_NotifyRenderSubmitPhase(int32_t phase);
UT_FG_API PfnUnityRenderEventAndData __cdecl UtFg_GetRenderEventCallback(void);

// Internal hook entrypoint called by dxgi.dll proxy
UT_FG_API void     __cdecl UtFg_SetRealDxgiModule(void* hRealDxgi);
UT_FG_API long     __cdecl UtFg_WrapDxgiFactory(void** ppFactory);

#ifdef __cplusplus
}
#endif
