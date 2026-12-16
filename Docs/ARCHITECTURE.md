# Upscaler Tuner — Architecture & Design Guide

[中文架构文档](ARCHITECTURE.zh-CN.md)

This document explains the internal architecture of **Upscaler Tuner (`v2.4.17`)** for *Cities: Skylines II* (`1.7.x`, Unity `2022.3.71f1`, HDRP, Direct3D 11). Every subsystem described here maps directly to the source tree.

---

## 1. Design Goals & Architectural Overview

*Cities: Skylines II* ships official DLSS 4.5 and FSR 4 support via **The Naked Dev (TND) Upscaling Framework** on Unity 2022.3 HDRP over **Direct3D 11**. That baseline suffers from two distinct classes of limitations:

1. **Managed HDRP / TND Integration Defects**: Half-amplitude 8-phase TAA jitter, uncompensated Virtual Texturing (VT) mip bias, redundant FSR 4 `BiasColorMask` texture copies, stale Auto-Reactive masks, mis-mapped DLSS 4.5 `PerfQuality` / `DestroyFeature` UAF hazards, and root `nvngx_dlss.dll (3.1.11.0)` shadowing.
2. **No Native Frame Generation on DX11**: Both **AMD FidelityFX Frame Generation (SDK v2.4.0)** and **NVIDIA DLSS-G + Reflex (Streamline SDK v2.14.16)** require a **Direct3D 12** swapchain and command queue, whereas CS2 runs on **Direct3D 11** (`-force-d3d12` is unstable in CS2's Unity 2022.3 runtime).

Upscaler Tuner solves both with a strictly decoupled **two-layer architecture**:

- **Layer 1 — Managed C# Mod (`UpscalerTuner.dll`)**: Pure Harmony runtime patches + HDRP `CustomPass` capture + Settings UI + lifecycle diagnostics. Works standalone with **zero native hooks** if the optional DXGI bridge is not installed or **Upscaler-Only Mode** is enabled.
- **Layer 2 — Native C++17 DXGI Proxy & D3D11-on-D3D12 Bridge (`dxgi.dll` + `UpscalerTunerFG.dll`)**: Intercepts Unity's D3D11 `IDXGISwapChain` creation before frame 0, exposes a virtual D3D11 backbuffer to Unity, transfers normalized engine buffers across D3D11 ↔ D3D12 via NT-handle shared textures and zero-CPU-stall GPU fences, and drives official AMD FFX or NVIDIA Streamline D3D12 swapchains.

```mermaid
flowchart TB
    subgraph Managed["Layer 1: Managed C# Mod (Unity .NET Framework 4.8)"]
        GM["GameManager.Update Prefix<br/>(Pre-Input Reflex / PCL FrameStart)"]
        SR["Super-Resolution Harmony Patches<br/>HDRPJitter · FSR4DupCopy · AutoReactiveLeak<br/>DLSS4Preset · VtMipBias · UpscalerRuntime"]
        CAP["FrameGenCapturePass<br/>(HDRP AfterPostProcess, priority = -100)"]
        UIP["FrameGenUiBlitPatch<br/>(Colossal.UI.UISystem.OnEndFrame)"]
        OPT["UpscalerSettings + WarmupProgressMonitor<br/>+ BridgeInstaller / DlssShadowFixer / LegacyCleaner"]
    end

    subgraph ABI["C ABI v2 + Capability Negotiation (FgBridgeApi.h)"]
        EVT["IssuePluginEventAndData<br/>0x46470001 / 0x46470002 (16-slot ACK ring)"]
        CFG["UtFg_SetConfig / GetStatus / GetMetrics"]
    end

    subgraph Native["Layer 2: Native C++17 Bridge (dxgi.dll + UpscalerTunerFG.dll)"]
        PROXY["dxgi.dll Proxy (20 ordinal exports)<br/>+ IDXGIFactory VTable/COM Hook"]
        VBB["FgProxySwapChain (IDXGISwapChain4)<br/>Typeless Virtual BackBuffer + CreateSRV/RTV Shims"]
        NORM["D3D11Normalizer (14 HLSL CS 5.0 Shaders)<br/>FlipY · IEC sRGB · Fused Depth+MV · 8-slot SRV Cache"]
        RING["Ring Buffers & Cross-API Sync<br/>4x Cmd/BB Slots · 5x FSR / 6x DLSS-G Input Slots<br/>SharedFencePair (11->12 & 12->11 GPU Fences)"]
        FSR["FgBackendFsr<br/>AMD FidelityFX SDK v2.4.0<br/>(FSR FG 3.1.6 / 4.0.2 + Pacing)"]
        DLSS["FgBackendDlss<br/>NVIDIA Streamline SDK v2.14.16<br/>(DLSS-G 2x-4x/Dynamic + Reflex/PCL)"]
    end

    GM -->|"UtFg_NotifyMainThreadFrameStart"| DLSS
    OPT --> CFG
    CAP -->|"HUDLess, Reverse-Z Depth, MV, Camera/Matrices"| EVT
    UIP -->|"Coherent UIView.ViewTexture + UT_FG_PKT_FLAG_UNITY_UI_FALLBACK"| EVT
    EVT -->|"Unity Render Thread"| NORM
    PROXY --> VBB
    VBB -->|"Virtual BackBuffer Copy"| RING
    NORM -->|"NT-Handle SharedTextures"| RING
    RING -->|"BarrierBatch + SharedFence"| FSR
    RING -->|"BarrierBatch + SharedFence"| DLSS
    FSR --> DISP["D3D12 SwapChain Present -> Display"]
    DLSS --> DISP
```

---

## 2. Layer 1: Managed Super-Resolution Patches (`Patches/`)

`Mod.OnLoad` registers **7 Harmony patch groups** cleanly without requiring an ECS `GameSystemBase`, ensuring consistent behavior across the main menu, active city simulation, editor, and photo mode. Every patch is independently guarded and cleanly undone in `Mod.OnDispose`.

| Module | Hook Target | Root Cause Fixed | Key Design Details |
|---|---|---|---|
| `HDRPJitterPatch` | `HDCamera.GetJitteredProjectionMatrix` (Prefix) | HDRP hardcodes `taaFrameIndex % 8` and multiplies `Halton - 0.5` by `0.5f` (`[-0.25, +0.25]` px). | Active only when `HDCamera.IsDLSSEnabled()`; preserves XR & `FrameDebugger` zero-jitter guards; precomputed 256-entry Halton(2,3) LUT; scales phases by `clamp(ceil(8 * (dispW/renW)^2), 8, 256)`; analytical `m02`/`m12` perspective fast path avoids `decomposeProjection` + `Matrix4x4.Frustum`. |
| `FSR4DuplicateCopyPatch` | `FSR4UnityPlugin.ExecuteFeature` (IL Transpiler) | Passes `inputReactiveMask` to both `TextureSlot.ReactiveMask(6)` and `BiasColorMask(7)`, causing redundant DX11-on-12 shared texture allocation and full-screen `CopyResource`. | Matches exact 5-instruction IL sequence for slot 7 and inserts `FilterBiasColorMask`; returns `null` when enabled (live A/B toggleable). |
| `AutoReactiveLeakPatch` | `UpscalerController_HDRP.AutoReactiveMask` (Postfix) | Disabling `autoGenerateReactiveMask` leaves `_reactiveMask` RTHandle populated with stale frame data, triggering per-frame `MergeReactive` blits and ghosting. | Returns `null` whenever `autoGenerateReactiveMask == false`. |
| `DLSS4PresetPatch` | `DLSS4UnityPlugin.CreateFeature`, `ExecuteFeature`, `DestroyFeature` (Prefixes) | (1) HDRP's full-res initial `maxRenderSize` mis-maps Quality/Balanced to `NativeAA`; (2) `DestroyFeature` calls `FreeHGlobal` on Main Thread while Render Thread still holds `execData`; (3) preset switches leave stale exposure/NaN causing Bloom explosions. | Maps `PerfQuality` from the true user-selected `UpscalerQuality`; supports `Smart45Balanced` (K for high scale, M for Balanced/Perf, L for UltraPerf), `Smart45Quality`, and fixed presets; defers `DLSS4Context.Dispose()` by 8 frames; forces `reset=1` for 2 frames post-create + clamps `preExposure`; runtime sub-rect guard catches any `NativeAA` mismatch. |
| `UpscalerRuntimePatch` | `UpscalerManager.Apply`, `UpscalerController_HDRP.Update/OnDisable`, `GameManager.Update`, `RenderPipelineManager.beginCameraRendering`, `Application.focusChanged` | No NativeAA/custom scale, hardcoded sharpening, no camera-cut / InfoView / underground / FOV history resets, no FSR 4 DX11 queue guard, no pre-input Reflex sleep. | Zero-GC cached controller/camera/transform refs; dirty-checked `ConfigVersion` sync; `CustomScale` dynamic resolution callback; `maxQueuedFrames = 1` guard on FSR 4 + DX11; motion-blur suppression guard during FG; tunnels `Application.focusChanged` to Render Thread via `OnRenderSubmitPhase(100/101)`. |
| `VtMipBiasPatch` | `TextureStreamingSystem.UpdateWorkingSetMipBias` (Postfix) | HDRP applies `_GlobalMipBias` to standard materials only, leaving CS2's VT roads/markings/terrain blurry under upscaling. | Adds `clamp(0.5 * log2(renderW / displayW) + extraOffset, -1.25, +0.50)` onto `colossal_WorkingSetLodBias`. Falls back to `DynamicResolutionHandler` if jitter fix is disabled. |
| `FrameGenUiBlitPatch` | `Colossal.UI.UISystem.OnEndFrame` (IL Transpiler) | Need fresh Coherent UI texture (`UIView.ViewTexture`) right at UI composition, without breaking fallback or NVIDIA's composited backbuffer contract. | Replaces `CommandBuffer.Blit(Texture, RenderTargetIdentifier, Material)` with `ConditionalUiBlit`; zero-P/Invoke fast path (`s_ExplicitUiMayBeActive == false`) when FG or Explicit UI is off; submits 16-slot ACK-tracked UI packet; skips Unity's blit **only** on legacy non-fallback FSR bridge after confirmed UI texture submission. |

---

## 3. Managed Frame Generation Capture & C ABI v2 (`FrameGen/` + `FgBridgeApi.h`)

### 3.1 Capture Timing & Coordinate Alignment
`FrameGenCaptureHost` creates a global `CustomPassVolume` at **`CustomPassInjectionPoint.AfterPostProcess`** with **`priority = -100`**.
- Because HDRP executes custom passes in descending priority order, CS2's `OutlinesWorldUIPass` (`priority = 0`) renders 3D road guides, zoning grids, and selection outlines into `cameraColorBuffer` first.
- `FrameGenCapturePass` (`priority = -100`) then captures the complete pure-3D scene color, Reverse-Z depth (`cameraDepthBuffer`), and per-pixel motion vectors (`cameraMotionVectorsBuffer`) strictly **before** `Colossal.UI.UISystem.OnEndFrame` runs in `endContextRendering`.
- Non-fullscreen auxiliary/preview cameras created by third-party mods are ignored so they cannot clobber the main camera's capture slot.

### 3.2 Dynamic Binding & Mixed-Version Capability Handshake
`FrameGenNative.TryBind()` dynamically resolves `UpscalerTunerFG.dll` via `GetModuleHandleW` + `GetProcAddress` (never static P/Invoke), so missing native files never throw `DllNotFoundException`.

- **ABI Version**: `UT_FG_ABI_VERSION = 2` (`FgRuntimeConfig` = 52 B, `FgStatus` = 400 B).
- **Optional Metrics Export**: `UtFg_GetMetrics(FgMetrics*)` (56 B) stays decoupled from `FgStatus` so ABI v2 compatibility is preserved across minor bridge updates.
- **Capability Bitmask (`UtFg_GetCapabilities()`)**:
  - `UT_FG_CAP_TRACKED_CAPTURE_ACK (1 << 0)`: Enables event `0x46470002` with `FgTrackedFramePacket.state` (`0=free`, `1=queued`, `2=consumed by Render Thread`). Prevents 16-slot ring exhaustion and UAF on unload/pause; automatically falls back to legacy `0x46470001` if a user has not yet restarted to update an older native DLL.
  - `UT_FG_CAP_UI_FALLBACK (1 << 1)`: Negotiates pre-blit scene preservation for AMD FSR Explicit UI (`UT_FG_PKT_FLAG_UNITY_UI_FALLBACK`).
- **Per-Packet Flags (`FgTrackedFramePacket.reserved`)**:
  - `UT_FG_PKT_FLAG_DRS_ACTIVE (1 << 0)`: Signals true Dynamic Resolution Scaling (only set when render rect varies under identical output size & quality preset).
  - `UT_FG_PKT_FLAG_UNITY_UI_FALLBACK (1 << 1)`: Tells `CaptureUnityFrameOnRenderThread` to snapshot the pre-UI `m_VirtualBackBuffer` into the current shared backbuffer slot before Unity blits Coherent UI.

### 3.3 Streamline Double-Precision Reprojection Matrices
Only computed when the active backend is `FG_BACKEND_DLSS_G` (skipped entirely on AMD FSR):
- Converts Unity's right-handed `-Z` GPU projection (`GL.GetGPUProjectionMatrix(cam.projectionMatrix, false)`) to Streamline's left-handed `+Z` row-major convention (`FillStreamlineViewToClipRowMajor`).
- Computes camera-centered relative transforms in `double` precision on the stack (`stackalloc double[16]`, zero GC), matching `sl_matrix_helpers.h`. Eliminates FP32 cancellation jitter at large CS2 city coordinates (verified `<= 0.000062` output-pixel worst-case round-trip error at 50 km coordinates).

---

## 4. Layer 2: Native DXGI Proxy & D3D11-on-D3D12 Bridge (`native/`)

### 4.1 Zero-Conflict Interception (`dxgi_proxy.cpp` & `FgExports.cpp`)
- `dxgi.dll` (compiled `/MT`, zero external CRT dependency) forwards all 20 Windows `System32\dxgi.dll` exports with matching ordinals (`@1..@20`), remaining completely orthogonal to `winhttp.dll` / BepInEx Doorstop.
- On `CreateDXGIFactory / Factory1 / Factory2`, `dxgi.dll` loads `<GameRoot>\UpscalerTuner_FG\UpscalerTunerFG.dll` with `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR` (isolating vendor SDK DLL lookup from the game root) and hooks swapchain creation via both COM wrapping (`FgProxyFactory`) and `IDXGIFactory::CreateSwapChain[10]` / `IDXGIFactory2::CreateSwapChainForHwnd[15]` VTable interception.
- Only intercepts main-window D3D11 swapchains (`>= 320×240`, `ID3D11Device` QI succeeds, `ProxyEnabled != 0`); internal D3D12 swapchains created by backends bypass via `thread_local bool t_InInternalCreate`.

### 4.2 Typeless Virtual Backbuffer & View Shims (`FgProxySwapChain`)
Unity HDRP in Linear color space creates **both** `R8G8B8A8_UNORM` and `R8G8B8A8_UNORM_SRGB` RTVs on a flip-model swapchain backbuffer, whereas a normal D3D11 `CreateTexture2D` only allows sRGB RTV aliasing when created as `*_TYPELESS`.
- `FgProxySwapChain::EnsureVirtualBackBuffer` allocates `m_VirtualBackBuffer` as `*_TYPELESS` (`R8G8B8A8_TYPELESS` / `B8G8R8A8_TYPELESS` / `R10G10B10A2_TYPELESS`) and installs minimal `ID3D11Device` VTable shims on `CreateShaderResourceView[7]` and `CreateRenderTargetView[9]` that fill in the concrete format **only** when `pResource == m_VirtualBackBuffer && pDesc == nullptr`.
- Unity's `SetMaximumFrameLatency` / `GetFrameLatencyWaitableObject` calls are intentionally isolated from the underlying AMD FFX / NVIDIA Streamline swapchains (returning `nullptr` for waitable object) to prevent Unity 2022.3 from double-decrementing internal SDK pacing semaphores when `maxQueuedFrames` changes.

### 4.3 Ring Buffers, Cross-API Fences & Memory Budget
```mermaid
sequenceDiagram
    participant U11 as Unity D3D11 Render Thread
    participant NORM as D3D11Normalizer (CS 5.0)
    participant FENCE as SharedFencePair (NT Handle)
    participant D12 as D3D12 Direct Queue
    participant SDK as AMD FFX / NVIDIA Streamline

    U11->>NORM: IssuePluginEventAndData (Capture)
    Note over NORM: WaitOn11(inputSlotReleaseFence)<br/>BeginBatch() -> Fused Depth+MV CS<br/>+ HUDLess/UI CS -> EndBatch()
    U11->>U11: Unity UI Blit (or Pre-Blit Snapshot)
    U11->>D12: FgProxySwapChain::DoPresent()
    Note over U11: CopyVirtualBuffer -> m_SharedBackBuffer[slot]
    U11->>FENCE: SignalFrom11(ctx11)
    FENCE->>D12: WaitOn12(queue12, fence11)
    Note over D12: WaitForSlotFence(slot) (4 frames old)<br/>CopyResource(sharedBB -> realBB)<br/>Backend->PrepareFrame()
    D12->>FENCE: SignalFrom12(queue12) (post-ExecuteCommandLists)
    FENCE->>U11: WaitOn11(ctx11) (pre-Present overlap!)
    D12->>SDK: Backend->Present() (Async FG + Scanout)
```

Key invariants:
- **Command / Backbuffer Ring (`kCmdSlots = 4`)**: 4 `ID3D12CommandAllocator`s + 4 shared backbuffer `SharedTexture`s (`m_SharedBackBuffer[4]`), eliminating both single-allocator D3D12 reset hazards and D3D11↔D3D12 backbuffer copy serialization bubbles.
- **Input Texture Ring (`5` active slots for FSR, `6` for DLSS-G; `kRetireAfter = 4`)**: Each slot tracks `m_InputSlotLastUsedFrame` and `m_InputSlotReleaseFence` (GPU fence signaled after D3D12 finishes reading & transitions back to `D3D12_RESOURCE_STATE_COMMON`), ensuring no in-flight texture is overwritten.
- **Grow-Only DRS Capacity Pool**: Depth (`R32_FLOAT`) and Motion Vectors (`R16G16_FLOAT`) use high-water-mark `growOnly = true` allocation across all ring slots. During 5-step DRS cycles, this reduces cross-API allocations from `362` down to `12` (once per slot) and keeps DLSS-G's physical `mvecDepthWidth/Height` invariant.
- **Overlapped GPU Execution**: `SignalFrom12` / `WaitOn11` is issued right after `ExecuteCommandLists` and **before** `Backend->Present()`, so Unity's frame `N+1` D3D11 rendering overlaps with frame `N` interpolation & presentation.
- **Idle VRAM Reclamation**: When FG is disabled for `kCmdSlots + 1` frames and D3D12 drains cleanly, all capture `SharedTexture`s and backend FG contexts are released with zero stall.
- **Thread-Safe COM Lifetime**: Global `g_ActiveSwapChain` uses `TryAddRef()` CAS acquisition and unregisters **before** `delete this` in `Release()`, preventing concurrent `UtFg_GetStatus` / Render Thread callbacks from reviving a destructing swapchain.

### 4.4 `D3D11Normalizer` Compute Pipeline (`FgSharedResources.cpp`)
Unity HDRP render targets can be `Texture2DArray` (XR/stereo layout), oversized RTHandles, typeless depth buffers, bottom-up Y orientation, or linear `R16G16B16A16_FLOAT` HDR buffers. `D3D11Normalizer` normalizes all of them cleanly in D3D11 before cross-API handoff:
- **14 compiled HLSL CS 5.0 kernels**: 2D and 2DArray variants for Color (copy / IEC 61966-2-1 linear→sRGB / bilinear-scaled / scaled+sRGB), Depth, Motion Vectors, and **Fused single-pass Depth+MV** (`CsDepthMv2D` / `CsDepthMv2DArray`, halving dispatch & state overhead).
- **4 horizontal pixels/thread** (`[numthreads(8, 8, 1)]` = `32×8` tile per 64-thread wave — native AMD RDNA Wave64 & 2× NVIDIA Warps), issuing 4 loads upfront for memory-latency ILP and 16-byte coalesced stores.
- **Exact IEC 61966-2-1 sRGB**: Fast `exp2(log2(max(c, 0.0031308)) * 0.41666665673)` curve matching D3D11 `UNORM_SRGB` hardware rounding to prevent 1-LSB dark-area noise in `HudlessDiff`.
- **Zero Per-Frame Kernel Overhead**: 8-slot LRU SRV cache (`m_SrvCache`), dirty-checked 48-byte constant buffer, and single `BeginBatch`/`EndBatch` CS state save/restore per frame.
- **D3D12 Barrier Coalescing**: `BarrierBatch<N>` batches independent resource state transitions into a single `ResourceBarrier()` call.

### 4.5 Pre-Blit Scene Preservation & Explicit UI Fallback (`v2.4.17`)
Prior to v2.4.17, Explicit UI mode on AMD FSR suppressed Unity's UI blit based on the *previous* frame's state — risking missing UI or black frames if the current frame's `RegisterUi`, `Configure`, or `PrepareV2` failed, or if the game rendered at a scaled resolution inside a larger swapchain (`2560×1440` inside `3840×2160`).
- In **v2.4.17**, `MatchesViewport` validates aspect-preserving scaled viewports within `1.5%` tolerance while rejecting distorted/stale captures.
- When `UT_FG_CAP_UI_FALLBACK` is negotiated on FSR, `FrameGenUiBlitPatch` leaves Unity's UI blit **intact** and sends the pre-blit UI event with `UT_FG_PKT_FLAG_UNITY_UI_FALLBACK`.
- On the Render Thread, `CaptureUnityFrameOnRenderThread` immediately snapshots the pre-UI `m_VirtualBackBuffer` into `m_SharedBackBuffer[nextSlot]` (`preBlitSaved = true`) and captures the scaled UI texture.
- In `DoPresent`, if FSR `PrepareFrame` succeeds, the clean pre-UI scene + registered explicit UI texture are handed to FFX; if any step fails, `DoPresent` falls back to Unity's already-composited `m_VirtualBackBuffer` so the player sees a clean native frame with full HUD and zero flicker.

---

## 5. Vendor Frame Generation Backends

### 5.1 AMD FidelityFX Backend (`FgBackendFsr`)
- Loads `amd_fidelityfx_loader_dx12.dll` (`SDK v2.4.0`), auto-selecting **FSR FG 4.0.2** on RDNA 4 or **FSR FG 3.1.6** on all other DX12 GPUs (AMD RDNA 2/3, Intel Arc, NVIDIA RTX 20/30).
- Strips `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` when creating the FFX swapchain so Unity cannot deadlock FFX's internal pacing semaphore.
- **Per-Frame Reset Table (`m_PendingResets[16]`)**: Records `resetNow` keyed by `(frameID, contextGen)` before `Present()` invokes the asynchronous `FrameGenDispatchCallback`, OR-ing it with the SDK's own reset flag so camera cuts are never dropped by race conditions.
- **Frame Pacing Tuning (`FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING`)**:
  - `Cs2AntiStall` (`0.05 ms` safety margin, `0.30` variance, hybrid spin + wait fence): frees CPU core otherwise consumed by AMD's default spinlock.
  - `Balanced` (`0.10 ms`, `0.15`, hybrid spin + wait fence).
  - `LowVariance` (`0.10 ms`, `0.10`, hybrid spin OFF + wait fence ON): empirically eliminates 31 ms double-frame long tails under manual 60 FPS caps (see [2.4.17 audit](Docs/Audits/2026-12-14/2.4.17.md)).
  - `AmdDefaultSpin` (stock AMD defaults).
  - `FollowCap` (UI policy: maps manual FPS cap / Auto VRR to `LowVariance`, uncapped to `Cs2AntiStall`).
- **Reverse-Z & Motion Vector Conventions**: Swaps `cameraNear`/`cameraFar` when `depthInverted != 0`; scales top-down normalized MVs by `(-renderW, +renderH)` (or `-renderH` if inverted).
- **Explicit UI**: Registers UI via `FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12` with `ENABLE_INTERNAL_UI_DOUBLE_BUFFERING` and `USE_PREMUL_ALPHA`.

### 5.2 NVIDIA Streamline Backend (`FgBackendDlss`)
- Loads `sl.interposer.dll` (`SDK v2.14.16`) with `kFeatureDLSS_G`, `kFeatureReflex`, and `kFeaturePCL`, using **`eUseManualHooking | eDisableCLStateTracking | eUseFrameBasedResourceTagging`** to prevent recursive DXGI hook conflicts with `dxgi.dll`.
- Keeps `m_NativeDevice` raw for D3D11↔D3D12 shared handle/fence interop while upgrading `m_Device` once for Streamline.
- **6-Slot Main-Thread Frame Token Ring (`m_TokenQueue[6]`)**:
  - `GameManager.Update` Prefix calls `UtFg_NotifyMainThreadFrameStart(frameIndex)`, running `slReflexSleep` + PCL `SimulationStart` + `slGetNewFrameToken` before `InputManager.Update`.
  - `PrepareFrame` matches `frameData->frameIndex` strictly 1:1 against the token queue; on token mismatch or SDK rejection (`SetConstants` / `SetTagForFrame` / `SetOptions`), it cleanly disables generation (`eOff`) for that frame and forces `reset=1` on recovery rather than submitting misaligned motion vectors.
- **DRS-Aware Configuration Caching (`CachedDlssgOpts`)**: Stabilizes physical buffer dimensions and updates per-frame depth/MV extents in `slSetTagForFrame` without thrashing `slDLSSGSetOptions` or resetting `GetState` sampling windows.
- **Reflex Cap Ownership Separation**: Tracks `m_RequestedReflexLimitUs` separately from `m_AcceptedReflexLimitUs` with rate-limited retry; `HandlesBaseFpsCap()` only returns `true` when Reflex actually accepted the limit, preventing silent double-limiting or missing caps.
- **Multi-Frame Generation Modes**: Supports `Fixed` (`2×`/`3×`/`4×`, clamped to GPU `maxMultiplier`), `Auto` (`eAuto`), and RTX 50 `Dynamic VRR` (`eDynamic`, targeting `monitorRefreshHz - 3 Hz` at >60 Hz).
- **Menu-Aware Watchdog**: Tracks camera motion and SDK `eOk` status so legitimate `1×` fullscreen-menu pauses never trigger false hard recoveries.

---

## 6. Deployment, Diagnostics & Maintenance Safety Invariants

- **`.payload` Packaging (`FrameGenBridgeInstaller`)**: All 10 native files live in `FGPayload\*.payload` inside the mod folder so CS2's managed mod loader never attempts to load native C++ DLLs as .NET assemblies.
- **Conflict & Atomic Update Safety**:
  - Refuses to overwrite non-UpscalerTuner `dxgi.dll` files (verifies `install.manifest` SHA-256 or binary export fingerprint `UtFg_WrapDxgiFactory`).
  - Uses same-volume rename hot-swap (`*.ut-old-*`) for locked in-use DLLs (cleaned automatically on next startup).
  - `DlssShadowFixer` backs up root `nvngx_dlss.dll` to `nvngx_dlss.dll.bak` once before syncing from `Cities2_Data\Plugins\x86_64\`, and supports lossless one-click restore.
  - `LocalLegacyCleaner` detects active-playset Paradox Mods vs local shadowing conflicts, multi-version `170832_*` cache duplicates, and stale temp files — strictly never touching `ModsSettings\UpscalerTuner\`, third-party `dxgi.dll`, `.bak` backups, or source repos containing `.csproj`/`.git`.
  - `GameRestarter` launches a hidden Base64-encoded PowerShell waiter (stripping `DOORSTOP_*` env vars so Doorstop re-injects cleanly) that waits for `Cities2.exe` to exit, executes optional post-exit cleanup, and relaunches via Steam (`steam://rungameid/949230`) or direct CLI.

---

## 7. Verification Architecture & Known Boundaries

1. **Managed Offline Suite (`tests/PatchTest/Program.cs`)**: Runs without launching the game against `Cities2_Data\Managed` assemblies; verifies all 7 Harmony patches, `FgRuntimeConfig` (52 B) / `FgFrameInput` / `FgTrackedFramePacket` / `FgStatus` (400 B) / `FgMetrics` (56 B) ABI layouts, Streamline double-precision matrix round-trips, bridge installer/uninstaller/conflict states, DLSS shadow fixer, legacy cleaner, and full EN/ZH locale coverage.
2. **Hardware GPU Smoke Test (`native/tests/FgSmokeTest.cpp`)**: Instantiates a live D3D11 device + `dxgi.dll` proxy + `FgProxySwapChain` on the local GPU, drives real FSR FG frames across HUDless Diff, Explicit UI, scaled viewports (`2560×1440` into `3840×2160`), UI fallback, resize, and metric sampling.
3. **D3D12 WARP + Mock Streamline Unit Test (`native/tests/FgDlssUnitTest.cpp`)**: Exercises 9 NVIDIA DLSS-G scenarios on real D3D11↔D3D12 WARP shared textures without needing an RTX GPU installed (fixed 2×, 2-step & 5-step cyclic DRS allocation counts, `PreResize`/`PostResize`, Reflex cap rejection & retry, 200-frame legitimate 1× fullscreen menu, token mismatch skip & reset recovery, SDK rejection recovery, and explicit UI disappear null-tag clearing).
4. **External Display-Pacing Capture (`Tools/Measure-FgSession.ps1`)**: Wraps Intel PresentMon v2.6.1+ with pre/post session hash integrity checks (bridge DLL, INI, process start time, adapter/backend verification) and per-swapchain percentile reports (`P50/P95/P99`, `>33.3 ms` display holds, `FrameType` breakdown).

### Honest Boundaries & Pending Validation
- In-game telemetry displays `≈` estimates for generated output FPS (host callback dispatch / Streamline interval ratio), not physical monitor scanout timestamps.
- Hardware pacing and image-quality verification on **physical RTX 40 / RTX 50 GPUs** (3×/4×/Dynamic MFG, Reflex latency, visible-window PresentMon display intervals) and **live heavily-modded cities** remain ongoing; see [Docs/Audits/2026-12-14/2.4.17.md](Docs/Audits/2026-12-14/2.4.17.md) for the exact acceptance test protocol.
