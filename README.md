# Upscaler Tuner (`CS2-UpscalerTunner`)

[中文说明](#中文说明)

**Super-Resolution fixes and optional engine-level Frame Generation for *Cities: Skylines II* (`1.7.x`).**

Upscaler Tuner (`v2.4.17 [Beta]`) is a hybrid C# (Harmony) + native C++17 (D3D11-on-D3D12 DXGI bridge) code mod for *Cities: Skylines II* (`Unity 2022.3.71f1`, HDRP, Direct3D 11). It repairs systemic Unity HDRP and TND Upscaling Framework integration bugs across **NVIDIA DLSS 4.5**, **AMD FSR 4 / FSR 3.1**, and **Intel XeSS**, and optionally bridges Unity's D3D11 HDRP buffers into an isolated D3D12 Frame Generation pipeline backed by **AMD FidelityFX SDK v2.4.0** (`FSR FG 3.1.6` / `4.0.2`) or **NVIDIA Streamline SDK v2.14.16** (`DLSS-G 2×–4×` / RTX 50 Dynamic VRR MFG + `Reflex`).

- **Paradox Mods**: https://mods.paradoxplaza.com/mods/170832/Windows (`v2.4.17 [Beta]`, Game `1.7.*`)
- **Architecture & Deep Dive**: [Docs/ARCHITECTURE.md](Docs/ARCHITECTURE.md) ([中文架构介绍](Docs/ARCHITECTURE.zh-CN.md))
- **Engineering Audits & Verification**: [Docs/Audits/2026-12-14/2.4.17.md](Docs/Audits/2026-12-14/2.4.17.md) · [2.4.8 FSR Audit](Docs/Audits/2026-12-06/UpscalerTuner-2.4.8-审计.md) · [2.4.10 NVIDIA Audit](Docs/Audits/2026-12-06/UpscalerTuner-2.4.10-NVIDIA审计.md)
- **Third-Party Notices & Licences**: [NOTICE.md](NOTICE.md) · [LICENSE](LICENSE) (AGPL-3.0)

> **Beta & Verification Status**: This mod is in active **Beta**. It does **not** modify save files and can be enabled or removed safely at any time. Automated managed tests (`PatchTest`), local hardware GPU FSR smoke tests (`FgSmokeTest` on RX 7900 XTX / FSR FG 3.1.6), and D3D12 WARP + mock Streamline unit tests (`FgDlssUnitTest`) pass; full live-city capture and physical RTX 40/50 hardware pacing/display-latency verification remain ongoing (see [2.4.17 verification notes](Docs/Audits/2026-12-14/2.4.17.md)).

---

## Features

### 1. Super-Resolution Fixes (Pure C# — Works Immediately with Zero Native Hooks)
1. **HDRP Halton Jitter Fix (`HDRPJitterPatch`)**: Replaces Unity HDRP's hardcoded 8-phase, half-amplitude (`[-0.25, +0.25]` px) TAA jitter with an official `ceil(8 × (displayWidth / renderWidth)²)` phase sequence (up to 256 precomputed phases) and full `[-0.5, +0.5]` rendering-pixel coverage using an analytical perspective fast path. Eliminates sub-pixel shimmer on road markings, overhead lines, dense high-rise facades, and foliage.
2. **FSR 4 Duplicate Copy Fix & DX11 Queue Guard (`FSR4DuplicateCopyPatch`, `UpscalerRuntimePatch`)**: IL-transpiles `FSR4UnityPlugin.ExecuteFeature` to prevent slot 7 (`BiasColorMask`) from redundantly allocating and copying `inputReactiveMask` every frame, and tightens `QualitySettings.maxQueuedFrames = 1` when FSR 4 runs on DX11 to mitigate TND's single-`CommandAllocator` reset hazard.
3. **Auto-Reactive Stale Texture Leak Fix (`AutoReactiveLeakPatch`)**: Forces `UpscalerController_HDRP.AutoReactiveMask` to return `null` when auto-reactive generation is disabled, eliminating stale-frame ghosting and redundant `MergeReactive` blits. Defaults to `AutoByUpscaler` (Off for DLSS 4.5, On for FSR/XeSS).
4. **DLSS 4.5 Quality Mapping, Live Presets & Dual-DLL Shadowing Fix (`DLSS4PresetPatch`, `DlssShadowFixer`)**:
   - Maps NGX `PerfQuality` from the true user-selected quality mode (preventing HDRP's full-res initial `maxRenderSize` from mis-creating Quality/Balanced contexts as `NativeAA`).
   - Supports live preset hot-switching (`Smart45Balanced`, `Smart45Quality`, `Preset K / M / L / J / F`, `Default`), 8-frame deferred `DLSS4Context` disposal to prevent Render Thread UAF, and 2-frame post-rebuild `reset=1` + `preExposure` NaN clamping.
   - Detects and provides an in-game one-click **Fix dual `nvngx_dlss.dll` conflict & restart** button (with `.bak` backup & one-click restore) for CS2's legacy root `nvngx_dlss.dll (3.1.11.0)` shadowing `Cities2_Data/Plugins/x86_64/nvngx_dlss.dll (310.9.16.0)`.
5. **Virtual Texturing (VT) Mip Bias Linkage & Runtime Controls (`VtMipBiasPatch`, `UpscalerRuntimePatch`)**:
   - Compensates `colossal_WorkingSetLodBias` (`0.5 × log2(renderW / displayW) + extraOffset`, safely clamped to `[-1.25, +0.50]`) so VT roads, markings, and terrain stay sharp under upscaling.
   - Unlocks **NativeAA (100% — DLAA / FSR Native AA)** and **50%–100% custom render scale**, configurable RCAS sharpening (`0.0–1.0`), and automatic temporal history resets on camera cuts, InfoView/underground transitions, game-mode changes, and FOV jumps.

### 2. Engine-Level Frame Generation (Optional Native D3D11-on-D3D12 DXGI Bridge)
1. **Unified Dual Official Backends**:
   - **NVIDIA DLSS-G + Reflex / PCL** (`Streamline SDK v2.14.16`): RTX 40/50 with HAGS enabled; supports `2× / 3× / 4×` Fixed MFG, `Auto`, and RTX 50 `Dynamic VRR` MFG, true main-thread pre-input Reflex sleep (`GameManager.Update` prefix), camera-centered `double`-precision reprojection matrices, DRS-aware configuration caching, and 6-slot frame-token pairing.
   - **AMD FSR Frame Generation** (`FidelityFX SDK v2.4.0`): `FSR FG 3.1.6` on any DX12-capable GPU (AMD RDNA 2/3/4, Intel Arc, RTX 20/30) and `FSR FG 4.0.2` on RDNA 4; supports async compute, 4 `FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING` presets (`CS2 Anti-Stall`, `Balanced`, `Low Variance`, `AMD Default Spin`) plus `Follow Cap`, and 5-slot input ring sizing.
2. **True Engine Inputs & Dual HUD Separation**:
   - Captures pure 3D `AfterPostProcess` HDRP color (`priority = -100`, preserving CS2's 3D world outlines/grids while staying strictly before Coherent 2D UI), Reverse-Z depth, and motion vectors on Unity's Render Thread.
   - **HUDless Diff (Default)**: Submits both pure 3D and composited buffers; compatible with Coherent UI and all IMGUI mods, using exact IEC 61966-2-1 sRGB conversion in D3D11 CS 5.0.
   - **Explicit UI Texture**: Intercepts `Colossal.UI.UISystem.OnEndFrame` to pass `UIView.ViewTexture` directly with `USE_PREMUL_ALPHA` and proportional scaling support. In `v2.4.17+`, capability `UT_FG_CAP_UI_FALLBACK` saves the pre-blit 3D scene while keeping Unity's UI composite intact as a zero-flicker fallback if SDK submission fails.
3. **Upscaler-Only Zero-Overhead Mode & One-Click In-Game Lifecycle**:
   - Toggle **Upscaler-Only Mode** at the top of Settings to immediately destroy the HDRP capture volume, reclaim bridge VRAM, bypass UI blit hooks, and persist `ProxyEnabled=0` (next launch bypasses the DXGI proxy entirely).
   - Native runtime files are packaged as `FGPayload\*.payload` for Paradox Mods and deployed/updated/uninstalled in-game with SHA-256 manifest verification, third-party `dxgi.dll` (ReShade / OptiScaler / Special K) conflict protection, and automatic game relaunch.
4. **Live Telemetry, Warmup Monitor & Diagnostics**:
   - Status bar reports estimated display rate (`≈`, using ~1s base present rate + FSR dispatched generated frames or Streamline measured multiplier), base-frame `P95/P99` present intervals, channel/backend skip counters, and logical bridge texture memory.
   - `WarmupProgressMonitor` surfaces CS2 Virtual Texturing & shader warmup progress via the native notification bar and briefly pauses FG until warmup settles.
   - Built-in EN / ZH-HANS / ZH-HANT localization with zero external localization mod dependencies.

---

## Repository Layout

| Path | Description |
|---|---|
| `Mod.cs`, `PatchLog.cs`, `UpscalerTuner.csproj` | Mod entry point (`IMod`), logger wrapper, and `.NET Framework 4.8` project definition |
| `Patches/` | 7 Harmony patch modules (`HDRPJitterPatch`, `FSR4DuplicateCopyPatch`, `AutoReactiveLeakPatch`, `DLSS4PresetPatch`, `UpscalerRuntimePatch`, `FrameGenUiBlitPatch`, `VtMipBiasPatch`) |
| `FrameGen/` | HDRP `AfterPostProcess` capture pass & Streamline double-precision matrix math, dynamic ABI v2 native binding, SHA-256 payload installer, VT warmup monitor, safe game restarter |
| `Diagnostics/` | GPU/API/DLL environment probe, one-click dual-`nvngx_dlss.dll` fixer, local/Paradox Mods legacy conflict cleaner |
| `Settings/` | Three-tab Mod Options UI (`General`, `FrameGen`, `Vendor`) and built-in EN/ZH localization sources |
| `native/include/FgBridgeApi.h` | Shared C ABI v2 + capability bitmask + optional 56-byte `FgMetrics` contract |
| `native/proxy/` | Thin `/MT` `dxgi.dll` proxy (`dxgi_proxy.cpp`, 20 ordinal-matched exports in `dxgi.def`) |
| `native/bridge/` | `UpscalerTunerFG.dll`: DXGI factory/swapchain interception, typeless virtual backbuffer shims, 4-slot cmd & 5/6-slot input ring, D3D11 CS 5.0 normalizer, cross-API shared fences, `FgBackendFsr`, `FgBackendDlss` |
| `native/sdk/` | MIT-licensed AMD FidelityFX v2.4.0 & NVIDIA Streamline v2.14.16 headers (vendor signed runtime `.dll`s excluded from Git — see [native/sdk/README.md](native/sdk/README.md)) |
| `native/tests/` | Hardware GPU FSR smoke test (`FgSmokeTest.cpp`) and D3D12 WARP + mock Streamline unit test (`FgDlssUnitTest.cpp`) |
| `tests/PatchTest/` | Offline C# test harness verifying Harmony patches, C#/C++ ABI alignment, matrices, installer/cleaner lifecycles, and EN/ZH locales |
| `Tools/` | PresentMon v2.6.1 session capture & pacing analyzer (`Measure-FgSession.ps1`) and Paradox Mods publisher (`Publish.ps1`) |
| `Docs/` | Architecture guides ([EN](Docs/ARCHITECTURE.md) / [ZH](Docs/ARCHITECTURE.zh-CN.md)) and forensic audit reports (`Docs/Audits/`) |
| `Package.ps1`, `Install.bat`, `Uninstall.bat`, `CleanupLocal.ps1` | End-to-end build/test/package script, standalone installer/uninstaller, and local legacy diagnostic cleaner |

---

## Installation

### Paradox Mods (Recommended)
1. Subscribe to **Upscaler Tuner [Beta]** (`ModId 170832`) on Paradox Mods and launch the game.
2. All Super-Resolution fixes work immediately out of the box.
3. *(Optional, for Frame Generation)* Open **Options → Upscaler & FrameGen Tuner → Frame Generation** and click **Install FG bridge & restart**.

### Manual Release Package
1. Extract the release zip and run **`Install.bat`** (auto-detects *Cities: Skylines II*, installs the C# mod to `AppData\LocalLow\Colossal Order\Cities Skylines II\Mods\UpscalerTuner\` and the native proxy to `<GameRoot>\dxgi.dll` + `<GameRoot>\UpscalerTuner_FG\`).
2. To uninstall cleanly, run **`Uninstall.bat`** (checks binary fingerprints so third-party `dxgi.dll` files are never deleted).

---

## Building from Source

### Prerequisites
- *Cities: Skylines II* `1.7.x` installed (set `CSII_INSTALLATIONPATH` / `CSII_MANAGEDPATH` or pass `-p:CS2Path="..."`).
- **.NET SDK** (8.0+ / 10.0) with `.NET Framework 4.8` reference assemblies (restored automatically via NuGet).
- **Visual Studio 2022 Build Tools** (MSVC x64 C++17 + Windows 10/11 SDK) for the native bridge.
- *(Optional, required only for running/packaging live Frame Generation)* Official signed AMD FidelityFX SDK v2.4.0 and NVIDIA Streamline SDK v2.14.16 runtime DLLs placed as documented in [native/sdk/README.md](native/sdk/README.md).

### 1. Build Managed C# Mod
```powershell
dotnet build UpscalerTuner.csproj -c Release -p:DeployToGame=false
```
Override the game path if not in the default Steam library:
```powershell
dotnet build UpscalerTuner.csproj -c Release -p:DeployToGame=false -p:CS2Path="D:\SteamLibrary\steamapps\common\Cities Skylines II"
```

### 2. Build Native C++ Bridge & Native Tests
```cmd
native\build_native.cmd
```
This compiles `native\bin\UpscalerTuner_FG\UpscalerTunerFG.dll`, `native\bin\dxgi.dll`, `native\bin\FgSmokeTest.dll`, and `native\obj\ut\FgDlssUnitTest.dll`.

### 3. Run Automated Tests
```powershell
# Managed offline test suite (all 7 patches, ABI layout, matrices, installer/cleaner/fixer, EN/ZH locales)
powershell -ExecutionPolicy Bypass -File tests\RunTests.ps1

# Full pipeline: native build + hardware GPU smoke test + WARP DLSS-G unit tests + C# build + PatchTest + zip packaging
powershell -ExecutionPolicy Bypass -File Package.ps1 -SkipLocalInstall
```
For live display-pacing measurement with Intel PresentMon v2.6.1+:
```powershell
.\Tools\Measure-FgSession.ps1 -PresentMon <path\to\PresentMon.exe> -Profile FSR -Scenario city-pan -Seconds 60
```

---

## Licence & Credits

- **Source Code**: Licensed under the **GNU Affero General Public License, version 3** ([LICENSE](LICENSE)).
- **Third-Party Components**: See [NOTICE.md](NOTICE.md) for MIT notices covering `Lib.Harmony`, AMD FidelityFX SDK v2.4.0 headers, and NVIDIA Streamline SDK v2.14.16 headers, as well as trademark disclaimers and redistribution rules for vendor binaries.

— MeroT

---

## 中文说明

**《都市：天际线 2》（*Cities: Skylines II* `v1.7.x`）的超分辨率管线修复与可选引擎级帧生成（插帧）一体化 Mod。**

Upscaler Tuner（`v2.4.17 [Beta]`）采用 **C# Harmony 运行时补丁 + 原生 C++17 D3D11-on-D3D12 DXGI 代理桥接**双层架构：既可零原生挂钩独立修复 Unity 2022.3 HDRP 与 TND Upscaling 框架在 **NVIDIA DLSS 4.5 / AMD FSR 4 & FSR 3.1 / Intel XeSS** 下的核心画质与稳定性缺陷，也支持可选部署官方 **AMD FidelityFX SDK v2.4.0**（`FSR FG 3.1.6` 全显卡 / `FSR FG 4.0.2` RDNA 4）与 **NVIDIA Streamline SDK v2.14.16**（`DLSS-G 2×/3×/4×`、RTX 50 动态 VRR 多帧生成与 `Reflex`）真插帧引擎。

- **Paradox Mods**：https://mods.paradoxplaza.com/mods/170832/Windows（`ModId 170832`）
- **完整架构解析**：[Docs/ARCHITECTURE.zh-CN.md](Docs/ARCHITECTURE.zh-CN.md) · [English](Docs/ARCHITECTURE.md)
- **实测与深度审计**：[2.4.17 候选验证](Docs/Audits/2026-12-14/2.4.17.md) · [2.4.8 FSR 审计](Docs/Audits/2026-12-06/UpscalerTuner-2.4.8-审计.md) · [2.4.10 NVIDIA 审计](Docs/Audits/2026-12-06/UpscalerTuner-2.4.10-NVIDIA审计.md)
- **开源协议与第三方声明**：[LICENSE](LICENSE)（AGPL-3.0）· [NOTICE.md](NOTICE.md)

> **Beta 与实测口径说明**：本 Mod 不修改游戏本体与存档文件，可随时开启或彻底卸载。状态栏的 `≈` 呈现帧率为估算值（FSR 按约 1 秒窗口内的基础提交与 SDK 成功派发帧之和计算，DLSS-G 按 Streamline 报告倍率计算），并附带基础帧 `P95/P99` 间隔与跳帧计数；实际显示扫描节奏与端到端输入延迟需以显示端工具测量。当前托管离线测试、RX 7900 XTX 硬件 GPU 冒烟与 D3D12 WARP 模拟 Streamline 单元测试均已通过，城市实景与 RTX 真机长时验收仍在进行中。

### 核心能力速览

#### 一、超分管线修复（纯 C#，订阅即生效，无需安装原生代理）
1. **HDRP Halton 抖动相位与幅度修复（`HDRPJitterPatch`）**：将原版固定 8 相位、`[-0.25, +0.25]` 半幅抖动替换为 `ceil(8 × 缩放比²)` 相位（256 相位预计算查表）与完整 `[-0.5, +0.5]` 像素覆盖，透视矩阵走解析直改快路径，显著改善道路标线、接触网、高楼幕墙与树叶闪烁。
2. **FSR 4 冗余拷贝修复与 DX11 队列保护（`FSR4DuplicateCopyPatch` / `UpscalerRuntimePatch`）**：IL 拦截 `FSR4UnityPlugin.ExecuteFeature` 消除 slot 7 (`BiasColorMask`) 重复分配与每帧拷贝；DX11 下启用 FSR 4 时自动收紧 `maxQueuedFrames = 1`，规避 TND 单 `CommandAllocator` 重置风险。
3. **Auto-Reactive 旧帧残留修复（`AutoReactiveLeakPatch`）**：关闭自动响应遮罩后强制返回 `null`，彻底消除残余纹理引起的车辆与云层拖影；默认 `按超分器自动`（DLSS 4.5 关、FSR/XeSS 开）。
4. **DLSS 4.5 档位映射、预设热切与双 DLL 冲突一键修复（`DLSS4PresetPatch` / `DlssShadowFixer`）**：
   - 按玩家真实超分档位映射 NGX `PerfQuality`，修复 HDRP 首帧全尺寸建上下文误判为 `NativeAA` 的问题；
   - 支持 `Smart45Balanced / Smart45Quality / Preset K·M·L·J·F / Default` 热切换、8 帧延迟销毁防渲染线程 UAF、重建首 2 帧强制 `reset=1` 与 `preExposure` NaN 保护；
   - 内置 **一键修复游戏根目录旧版 `nvngx_dlss.dll (3.1.11.0)` 遮蔽冲突并重启**（自动 `.bak` 备份、可随时一键还原）。
5. **虚拟纹理（VT）Mip Bias 联动与精细画质控制（`VtMipBiasPatch` / `UpscalerRuntimePatch`）**：联动 `colossal_WorkingSetLodBias` 恢复路面与草地锐度；解锁 `NativeAA (100%)` 与 `50%–100%` 自定义渲染比例、可调 RCAS 锐化与切镜/信息视图/地下模式/FOV 突变自动重置时序历史。

#### 二、引擎级帧生成 / 插帧（可选原生 D3D11-on-D3D12 DXGI 桥接）
1. **AMD FSR FG & NVIDIA DLSS-G 双官方后端统一桥接**：
   - **AMD FidelityFX SDK v2.4.0**：全显卡 `FSR FG 3.1.6` / RDNA 4 `FSR FG 4.0.2`，支持异步计算、4 档帧节奏预设（`CS2 抗卡顿` / `均衡` / `低抖动` / `AMD 原版自旋`）及 `按限帧自动`（`FollowCap`），v2.4.17 起采用 5 输入槽降低桥接显存占用。
   - **NVIDIA Streamline SDK v2.14.16**：RTX 40/50 支持 `2×/3×/4×` 固定倍率、`Auto` 自动暂停与 RTX 50 `Dynamic VRR` 多帧生成；Reflex Sleep 与 PCL 标记前移至主线程 `GameManager.Update` 帧首，配合相机中心双精度重投影矩阵、DRS 配置防抖缓存与 6 槽帧令牌精确配对。
2. **真引擎原生输入与双模式 HUD 分离（含 v2.4.17 失败无感回退）**：
   - 在 HDRP `AfterPostProcess (priority = -100)` 捕获纯 3D 无 2D UI 画面（保留 CS2 道路辅助线与选框）、Reverse-Z 深度与逐像素运动矢量；
   - 支持 **无损 HUD 差分**（默认，精确 IEC 61966-2-1 分段 sRGB 转换）与 **独立 UI 贴图叠加**（等比例缩放 + `USE_PREMUL_ALPHA` 预乘 Alpha；配套 v2.4.17 桥接通过 `UT_FG_CAP_UI_FALLBACK` 在 UI 合成前保存纯场景并保留 Unity 合成帧，SDK 异常时无缝回退不闪黑不丢 UI）。
3. **仅使用超分模式（零开销）与游戏内一键部署**：
   - 设置首页顶部可一键开启「仅使用超分模式」，立刻卸载捕获 Pass、回收桥接显存并将 `ProxyEnabled=0` 写入 INI；
   - 原生运行时以 `.payload` 扩展名随包分发，游戏内支持 SHA-256 校验安装/热更新/卸载并自动重启，内置第三方 `dxgi.dll` 冲突保护。
4. **原生中英文界面与维护工具**：内置简体中文 / 繁体中文 / 英文词条（零外部本地化 Mod 依赖），集成虚拟纹理/着色器预热进度条（`WarmupProgressMonitor`）、本地与 Paradox Mods 重复副本清理器（`LocalLegacyCleaner` / `CleanupLocal.ps1`）及 PresentMon 帧节奏采集分析脚本（`Tools/Measure-FgSession.ps1`）。

### 从源码编译与验证

```powershell
# 1. 编译托管 C# Mod（如游戏不在默认目录请传 -p:CS2Path="..."）
dotnet build UpscalerTuner.csproj -c Release -p:DeployToGame=false

# 2. 编译原生 C++17 桥接层与原生测试（需 MSVC 2022 x64；官方 SDK 运行时 DLL 放置说明见 native/sdk/README.md）
native\build_native.cmd

# 3. 运行 C# 离线测试套件（全部 7 组补丁、ABI 对齐、矩阵精度、安装器/清理器、中英词条）
powershell -ExecutionPolicy Bypass -File tests\RunTests.ps1

# 4. 一键编译 + 硬件 GPU 冒烟 + WARP DLSS-G 单元测试 + PatchTest + 打包
powershell -ExecutionPolicy Bypass -File Package.ps1 -SkipLocalInstall
```

### 开源协议
本项目源代码遵循 **GNU Affero General Public License v3.0**（[LICENSE](LICENSE)）。第三方开源头文件与库的版权声明及闭源/官方签名 SDK 运行时 DLL 的分发边界请参阅 [NOTICE.md](NOTICE.md)。
