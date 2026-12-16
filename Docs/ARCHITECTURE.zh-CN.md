# Upscaler Tuner — 架构与底层设计文档

[English Architecture Guide](ARCHITECTURE.md)

本文档系统介绍 **Upscaler Tuner（`v2.4.17`）** 在《都市：天际线 2》（*Cities: Skylines II* `1.7.x`，Unity `2022.3.71f1` HDRP Direct3D 11）中的完整架构设计、线程与跨 API 同步协议、双官方插帧后端契约及安全验证体系。文内所有机制均直接对应当前代码树实现。

---

## 1. 背景痛点与整体双层架构

《都市：天际线 2》官方通过 Unity Asset Store 的 **The Naked Dev (TND) Upscaling Framework** 在 **D3D11 + HDRP** 上接入 DLSS 4.5 与 FSR 4，存在两类底层结构性短板：

1. **托管层 HDRP / TND 集成缺陷**：HDRP 抖动固定 8 相位且幅度腰斩至半像素、虚拟纹理（VT）缺少负向 Mip Bias 补偿、FSR 4 每帧重复拷贝 `BiasColorMask(7)`、关闭 Auto-Reactive 后旧帧纹理泄露、DLSS 4.5 档位错配与 `DestroyFeature` 跨线程 UAF、以及游戏根目录旧版 `nvngx_dlss.dll (3.1.11.0)` 遮蔽新版 DLSS 4.5。
2. **D3D11 下缺失原生帧生成**：官方 **AMD FidelityFX Frame Generation（SDK v2.4.0）** 与 **NVIDIA DLSS-G + Reflex（Streamline SDK v2.14.16）** 均依赖 **Direct3D 12** 交换链与命令队列，而 CS2 在 Unity 2022.3 下使用 `-force-d3d12` 存在严重黑屏与崩溃问题。

为此，Upscaler Tuner 采用严格解耦的 **托管 + 原生双层架构**：

- **第一层：托管 C# Mod（`UpscalerTuner.dll`）**：7 组 Harmony 运行时补丁 + HDRP `CustomPass` 捕获 + 设置 UI 与生命周期维护。不安装原生代理或开启「仅使用超分模式」时完全零原生挂钩、零额外显存开销独立运行。
- **第二层：原生 C++17 DXGI 代理与 D3D11-on-D3D12 桥接（`dxgi.dll` + `UpscalerTunerFG.dll`）**：在首帧前接管 Unity 的 D3D11 交换链，向 Unity 提供虚拟 D3D11 后备缓冲，通过 NT-Handle 跨 API 共享纹理与双向 GPU 栅栏（零 CPU 阻塞）将归一化后的引擎输入送入 D3D12 官方插帧后端。

```mermaid
flowchart TB
    subgraph Managed["第一层：托管 C# Mod（.NET Framework 4.8）"]
        GM["GameManager.Update Prefix<br/>（主线程帧首 Reflex / PCL 起点）"]
        SR["超分 Harmony 补丁组<br/>HDRPJitter · FSR4DupCopy · AutoReactiveLeak<br/>DLSS4Preset · VtMipBias · UpscalerRuntime"]
        CAP["FrameGenCapturePass<br/>（HDRP AfterPostProcess, priority = -100）"]
        UIP["FrameGenUiBlitPatch<br/>（Colossal.UI.UISystem.OnEndFrame）"]
        OPT["UpscalerSettings + WarmupProgressMonitor<br/>+ BridgeInstaller / DlssShadowFixer / LegacyCleaner"]
    end

    subgraph ABI["C ABI v2 + 能力位协商（FgBridgeApi.h）"]
        EVT["IssuePluginEventAndData<br/>0x46470001 / 0x46470002（16 槽 ACK 环）"]
        CFG["UtFg_SetConfig / GetStatus / GetMetrics"]
    end

    subgraph Native["第二层：原生 C++17 桥接层（dxgi.dll + UpscalerTunerFG.dll）"]
        PROXY["dxgi.dll 代理（20 个序号导出）<br/>+ IDXGIFactory VTable / COM 拦截"]
        VBB["FgProxySwapChain（IDXGISwapChain4）<br/>Typeless 虚拟背缓冲 + CreateSRV/RTV 垫片"]
        NORM["D3D11Normalizer（14 个 HLSL CS 5.0 着色器）<br/>FlipY · IEC sRGB · 深度+MV 融合 · 8 槽 SRV 缓存"]
        RING["多槽环形池与跨 API 同步<br/>4 槽命令/背缓冲 · 5 槽 FSR / 6 槽 DLSS-G 输入<br/>SharedFencePair（11->12 & 12->11 双向 GPU 栅栏）"]
        FSR["FgBackendFsr<br/>AMD FidelityFX SDK v2.4.0<br/>（FSR FG 3.1.6 / 4.0.2 + 帧节奏调优）"]
        DLSS["FgBackendDlss<br/>NVIDIA Streamline SDK v2.14.16<br/>（DLSS-G 2x-4x/Dynamic + Reflex/PCL）"]
    end

    GM -->|"UtFg_NotifyMainThreadFrameStart"| DLSS
    OPT --> CFG
    CAP -->|"HUDLess、Reverse-Z 深度、MV、相机/矩阵"| EVT
    UIP -->|"Coherent UIView.ViewTexture + UT_FG_PKT_FLAG_UNITY_UI_FALLBACK"| EVT
    EVT -->|"Unity 渲染线程"| NORM
    PROXY --> VBB
    VBB -->|"虚拟背缓冲拷贝"| RING
    NORM -->|"NT-Handle SharedTexture"| RING
    RING -->|"BarrierBatch + SharedFence"| FSR
    RING -->|"BarrierBatch + SharedFence"| DLSS
    FSR --> DISP["D3D12 真实交换链 Present -> 显示输出"]
    DLSS --> DISP
```

---

## 2. 第一层：托管超分 Harmony 补丁（`Patches/`）

`Mod.OnLoad` 统一加载 **7 组 Harmony 补丁**，不依赖 ECS `GameSystemBase`，在主菜单、城市实景、编辑器及拍照模式下均可无缝生效，并在 `Mod.OnDispose` 中完整恢复现场与卸载。

| 模块 | 挂钩目标 | 修复的底层问题 | 关键实现与优化 |
|---|---|---|---|
| `HDRPJitterPatch` | `HDCamera.GetJitteredProjectionMatrix` (Prefix) | 原版硬编码 8 相位且将 `Halton - 0.5` 再乘 `0.5f`（仅 `[-0.25, +0.25]` 像素），导致细线条闪烁、欠采样模糊。 | 仅在 `HDCamera.IsDLSSEnabled()` 时介入，保留 XR 与 `FrameDebugger` 零抖动保护；256 相位 Halton(2,3) 预计算查表；按 `clamp(ceil(8 * (dispW/renW)^2), 8, 256)` 动态扩相；透视矩阵走 `m02`/`m12` 解析直改快路径，免去 `decomposeProjection` 逆分解开销。 |
| `FSR4DuplicateCopyPatch` | `FSR4UnityPlugin.ExecuteFeature` (IL Transpiler) | 同时把 `inputReactiveMask` 传给 `ReactiveMask(6)` 和 `BiasColorMask(7)`，导致 DX11-on-12 额外分配共享纹理并每帧多一次全屏 `CopyResource`。 | 精确匹配 slot 7 的 5 条 IL 指令，插入 `FilterBiasColorMask` 动态过滤，开启时返回 `null`（支持游戏内实时 A/B 切换）。 |
| `AutoReactiveLeakPatch` | `UpscalerController_HDRP.AutoReactiveMask` (Postfix) | 关闭 `autoGenerateReactiveMask` 后未释放 `_reactiveMask` RTHandle，持续把旧帧残留送入 `MergeReactive` 引发车流/云层拖影。 | 当 `autoGenerateReactiveMask == false` 时强制返回 `null`。 |
| `DLSS4PresetPatch` | `DLSS4UnityPlugin.CreateFeature` / `ExecuteFeature` / `DestroyFeature` (Prefix) | ① HDRP 首帧按全屏 `maxRenderSize` 建上下文导致误判 `NativeAA`；② `DestroyFeature` 主线程立刻 `FreeHGlobal` 造成渲染线程 UAF；③ 切预设残余 NaN 导致 Bloom 爆炸。 | 依据玩家真实 `UpscalerQuality` 映射 NGX `PerfQuality`；提供 `Smart45Balanced`（高比例 K / 平衡与性能 M / 3× 超性能 L）、`Smart45Quality` 与固定预设；延迟 8 帧释放 `DLSS4Context`；重建后首 2 帧强制 `reset=1` + `preExposure` 限幅；运行时子矩形守卫防 `NativeAA` 错配。 |
| `UpscalerRuntimePatch` | `UpscalerManager.Apply`、`UpscalerController_HDRP.Update/OnDisable`、`GameManager.Update`、`beginCameraRendering`、`focusChanged` | 无 NativeAA/自定义比例、锐化硬编码、缺切镜/信息视图/地下模式/FOV 历史重置、缺 FSR 4 DX11 帧队列保护及输入前 Reflex。 | 零 GC 缓存控制器/相机/Transform 引用；基于 `ConfigVersion` 脏检查同步；FSR 4 + DX11 下自动收紧 `maxQueuedFrames = 1`；插帧时按需抑制动态模糊；经 `OnRenderSubmitPhase(100/101)` 把 `Application.focusChanged` 隧道送入渲染线程。 |
| `VtMipBiasPatch` | `TextureStreamingSystem.UpdateWorkingSetMipBias` (Postfix) | HDRP 仅对普通材质施加 `_GlobalMipBias`，导致走虚拟纹理的道路、标线与草坪在超分下明显偏糊。 | 在 `colossal_WorkingSetLodBias` 上追加 `clamp(0.5 * log2(renderW/displayW) + extraOffset, -1.25, +0.50)`；即使关闭抖动修复也能回退读取 `DynamicResolutionHandler`。 |
| `FrameGenUiBlitPatch` | `Colossal.UI.UISystem.OnEndFrame` (IL Transpiler) | 需在 Coherent UI 合成时刻精确捕获最新 `UIView.ViewTexture`，同时满足 NVIDIA 必须保留完整合成背缓冲的规范与 FSR 失败回退安全。 | 替换 `CommandBuffer.Blit` 为 `ConditionalUiBlit`；非显式 UI 路径零 P/Invoke 快路径跳过；通过 16 槽 ACK 环提交 UI 纹理；仅在旧版无回退 FSR 桥且确认已提交有效 UI 时才跳过原版 Blit。 |

---

## 3. 托管捕获层与 C ABI v2 协议（`FrameGen/` + `FgBridgeApi.h`）

### 3.1 HDRP 捕获点与坐标契约
`FrameGenCaptureHost` 创建持久化全局 `CustomPassVolume`，注入点为 **`CustomPassInjectionPoint.AfterPostProcess`**，优先级 **`priority = -100`**：
- HDRP 按 `priority` 降序执行，CS2 原生 `OutlinesWorldUIPass`（`priority = 0`）先将 3D 道路引导线、选框描边和区域网格绘制到 `cameraColorBuffer`；
- 紧接着 `FrameGenCapturePass`（`priority = -100`）提取纯 3D 无 2D HUD 画面、Reverse-Z 深度和逐像素运动矢量，时间点严格早于 `endContextRendering` 阶段的 `Colossal.UI.UISystem.OnEndFrame`；
- 自动过滤第三方 Mod 创建的非全屏辅助/图标相机，防止覆盖主相机槽位触发视口不匹配。

### 3.2 动态绑定与混合版本能力位协商
`FrameGenNative.TryBind()` 通过 `GetModuleHandleW("UpscalerTunerFG.dll")` + `GetProcAddress` 动态绑定（不静态 P/Invoke），未安装原生代理时绝不抛出 `DllNotFoundException`。

- **ABI v2 稳定结构**：`FgRuntimeConfig`（52 字节）、`FgStatus`（400 字节）保持向后兼容；可选导出 `UtFg_GetMetrics(FgMetrics*)`（56 字节）单独承载 1 秒滑动窗口的 `baseHz / generatedHz / P95 / P99 / channelSkips / backendSkips / historyResets / textureBytes`。
- **能力位掩码（`UtFg_GetCapabilities()`）**：
  - `UT_FG_CAP_TRACKED_CAPTURE_ACK (1 << 0)`：启用带渲染线程消费确认的事件 `0x46470002`（`FgTrackedFramePacket.state`：`0=空闲 / 1=已入队 / 2=渲染线程已消费`），杜绝 16 槽环形复用耗尽或卸载 UAF；混装旧版原生桥（v2.4.0–v2.4.8）时自动回落至 `0x46470001`。
  - `UT_FG_CAP_UI_FALLBACK (1 << 1)`：协商 AMD FSR 显式 UI 的「Blit 前场景保存 + Unity 合成回退」协议。
- **包级标志位（`FgTrackedFramePacket.reserved`）**：
  - `UT_FG_PKT_FLAG_DRS_ACTIVE (1 << 0)`：仅在同输出分辨率、同画质档位下渲染矩形实际波动时置位，告知后端真正处于动态分辨率（DRS）状态。
  - `UT_FG_PKT_FLAG_UNITY_UI_FALLBACK (1 << 1)`：指示原生渲染线程回调在 Unity 执行 UI Blit 前保存当前纯 3D `m_VirtualBackBuffer`。

### 3.3 Streamline 双精度相机中心重投影矩阵
仅在激活后端为 `FG_BACKEND_DLSS_G` 时执行（AMD FSR 下完全跳过）：
- 将 Unity 右手 `-Z` 投影矩阵转换为 Streamline 左手 `+Z` 行主序矩阵（`FillStreamlineViewToClipRowMajor`）；
- 在栈上（`stackalloc double[16]`，零 GC）以当前相机为原点用 `double` 计算相对平移差与 `viewToClip / clipToView / clipToPrevClip / prevClipToClip`，消除 CS2 大城市远距世界坐标下的 FP32 精度抵消（50 km 坐标下往返误差 `<= 0.000062` 输出像素）。

---

## 4. 第二层：原生 DXGI 代理与 D3D11-on-D3D12 桥接（`native/`）

### 4.1 零冲突代理拦截（`dxgi_proxy.cpp` & `FgExports.cpp`）
- `dxgi.dll` 使用 `/MT` 静态链接（零外部 VCRUNTIME 依赖），按精确序号（`@1..@20`）完整转发 `System32\dxgi.dll` 全部 20 个导出函数，与 `winhttp.dll` / BepInEx Doorstop 完全正交。
- 首次创建 `IDXGIFactory` 时，通过 `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR` 加载 `<GameRoot>\UpscalerTuner_FG\UpscalerTunerFG.dll`（将 AMD/NVIDIA SDK DLL 搜索路径隔离在子目录中），结合 COM 包装（`FgProxyFactory`）与 `IDXGIFactory::CreateSwapChain[10]` / `IDXGIFactory2::CreateSwapChainForHwnd[15]` VTable Hook 拦截主窗口 D3D11 交换链；后端内部创建的 D3D12 交换链经 `thread_local bool t_InInternalCreate` 直接放行。

### 4.2 Typeless 虚拟背缓冲与 sRGB 视图垫片（`FgProxySwapChain`）
Unity HDRP Linear 模式会对翻转模型背缓冲同时创建 `R8G8B8A8_UNORM` 与 `R8G8B8A8_UNORM_SRGB` 两种 RTV，而普通 D3D11 `CreateTexture2D` 必须以 `*_TYPELESS` 创建才允许 sRGB RTV 别名。
- `EnsureVirtualBackBuffer` 创建 `*_TYPELESS` 格式的本地 `m_VirtualBackBuffer`，并在 `ID3D11Device` 的 `CreateShaderResourceView[7]` 与 `CreateRenderTargetView[9]` 上挂载极薄垫片：仅当目标正是 `m_VirtualBackBuffer` 且调用方传入 `pDesc == nullptr` 时补全具体格式。
- `SetMaximumFrameLatency` / `GetFrameLatencyWaitableObject` 与底层 FFX / Streamline 交换链完全隔离（不暴露 waitable semaphore 句柄给 Unity），根治 Unity 2022.3 调整 `maxQueuedFrames` 时双减信号量导致 FFX 死锁的问题。

### 4.3 多槽环形池、跨 API GPU 栅栏与显存治理

```mermaid
sequenceDiagram
    participant U11 as Unity D3D11 渲染线程
    participant NORM as D3D11Normalizer (CS 5.0)
    participant FENCE as SharedFencePair (NT Handle)
    participant D12 as D3D12 直接命令队列
    participant SDK as AMD FFX / NVIDIA Streamline

    U11->>NORM: IssuePluginEventAndData（捕获回调）
    Note over NORM: WaitOn11(输入槽释放栅栏)<br/>BeginBatch() -> 融合深度+MV CS<br/>+ HUDLess/UI CS -> EndBatch()
    U11->>U11: Unity UI Blit（或 Blit 前场景快照）
    U11->>D12: FgProxySwapChain::DoPresent()
    Note over U11: CopyVirtualBuffer -> m_SharedBackBuffer[slot]
    U11->>FENCE: SignalFrom11(ctx11)
    FENCE->>D12: WaitOn12(queue12, fence11)
    Note over D12: WaitForSlotFence(slot)（4 帧前槽位）<br/>CopyResource(sharedBB -> realBB)<br/>Backend->PrepareFrame()
    D12->>FENCE: SignalFrom12(queue12)（ExecuteCommandLists 后立即发信号）
    FENCE->>U11: WaitOn11(ctx11)（Present 前释放，实现跨帧并行）
    D12->>SDK: Backend->Present()（异步插帧与显示呈现）
```

核心工程不变量：
- **四缓冲命令与背缓冲环（`kCmdSlots = 4`）**：4 组 `ID3D12CommandAllocator` 与 4 张 `m_SharedBackBuffer`，彻底规避单 Allocator 重置违约及 D3D11↔D3D12 背缓冲拷贝串行气泡。
- **按后端定容的输入纹理环（FSR `5` 槽 / DLSS-G `6` 槽；4 帧退役期 `kRetireAfter = 4`）**：每槽记录 `m_InputSlotLastUsedFrame` 与 D3D12 退回 `COMMON` 后的 `m_InputSlotReleaseFence`，在 D3D11 覆写前做纯 GPU 端 `WaitOn11`，既防覆写在途资源，又将 4K FSR 桥接逻辑纹理容量较 6 槽减少约 `67.24 MiB`。
- **只增不减 DRS 高水位容量池（`growOnly = true`）**：深度（`R32_FLOAT`）与运动矢量（`R16G16_FLOAT`）按环内高水位尺寸分配，5 档动态分辨率循环下跨 API 纹理创建从 `362` 次降至 `12` 次（每槽仅一次），且保证 DLSS-G `mvecDepthWidth/Height` 恒定不抖动。
- **跨帧 GPU 并行**：`SignalFrom12` / `WaitOn11` 前移至 `ExecuteCommandLists` 之后、`Backend->Present()` 之前，使 Unity 第 `N+1` 帧渲染与第 `N` 帧插帧/呈现并行重叠。
- **空闲零停顿回收显存**：关闭插帧满 `kCmdSlots + 1` 帧且 D3D12 排空后，自动释放所有捕获 `SharedTexture` 与后端插帧上下文。
- **无竞争 COM 生命周期**：全局 `g_ActiveSwapChain` 采用 `TryAddRef()` CAS 获取引用，并在 `Release()` 归零时先注销再 `delete this`，防止状态查询或渲染线程回调复活正在析构的交换链。

### 4.4 `D3D11Normalizer` 计算着色器管线（`FgSharedResources.cpp`）
统一处理 Unity HDRP 的 `Texture2DArray`、超尺寸 RTHandle、Typeless 深度、自底向上 Y 轴翻转以及线性 HDR→sRGB 转换：
- **14 个内嵌 HLSL CS 5.0 着色器**：覆盖 2D / 2DArray 的颜色（直接 / IEC sRGB / 双线性缩放 / 缩放+sRGB）、深度、运动矢量及 **单 Pass 融合深度+MV（`CsDepthMv2D/Array`）**。
- **单线程 4 水平像素**：`[numthreads(8, 8, 1)]` 每 64 线程波前处理 `32×8` 像素（精准契合 AMD RDNA Wave64 与 2× NVIDIA Warp），减少 4 倍线程派发并隐藏显存读取延迟。
- **精确 IEC 61966-2-1 分段 sRGB**：使用原生 `exp2(log2(max(c, 0.0031308)) * 0.41666665673)` 曲线匹配 D3D11 `UNORM_SRGB` 硬件舍入，消除 `HudlessDiff` 暗部 1-LSB 噪点。
- **零稳态内核分配**：8 槽 LRU SRV 缓存、48 字节常量缓冲脏检查、单帧 `BeginBatch/EndBatch` 批量保存恢复 Unity CS 状态，以及 D3D12 侧 `BarrierBatch<N>` 屏障合并。

### 4.5 Blit 前场景保存与显式 UI 失败回退（`v2.4.17`）
为解决缩放分辨率（如 `2560×1440` 渲染进 `3840×2160` 交换链）下的独立 UI 间歇停用与 SDK 拒帧闪屏问题：
- `MatchesViewport` 统一保留 `1.5%` 比例容差与非零同帧约束，拒绝畸变与错帧，同时支持等比例缩放独立 UI；
- 协商 `UT_FG_CAP_UI_FALLBACK` 后，托管层不再提前跳过 Unity UI Blit，而是在 UI 合成前发送带 `UT_FG_PKT_FLAG_UNITY_UI_FALLBACK` 的事件；
- 原生渲染线程先将未含 UI 的 `m_VirtualBackBuffer` 快照到 `m_SharedBackBuffer[nextSlot]`（`preBlitSaved = true`）再捕获缩放后的 UI 贴图；`DoPresent` 阶段若 FSR 提交成功则使用纯场景 + 独立 UI，若 `RegisterUi / Configure / PrepareV2` 任一环节失败则直接回退提交 Unity 已合成完整 UI 的 `m_VirtualBackBuffer`，保证零闪屏不丢 HUD。

---

## 5. 双官方插帧后端实现

### 5.1 AMD FidelityFX 后端（`FgBackendFsr`）
- 加载 `amd_fidelityfx_loader_dx12.dll`（SDK v2.4.0），自动在 RDNA 4 上启用 **FSR FG 4.0.2**，在其余全部 DX12 显卡上启用 **FSR FG 3.1.6**。
- 创建 FFX 交换链时剥离 `FRAME_LATENCY_WAITABLE_OBJECT`，避免 Unity 与 FFX 内部节奏信号量冲突。
- **按帧号追踪的 Reset 表（`m_PendingResets[16]`）**：按 `(frameID, contextGen)` 锁存切镜信号，异步 `FrameGenDispatchCallback` 消费时与 SDK 自身标志取逻辑或，避免切镜事件在多线程回调中丢失。
- **帧节奏预设（`FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING`）**：
  - `Cs2AntiStall`（安全余量 `0.05 ms`、方差系数 `0.30`、混合自旋 + 栅栏等待）：释放被默认自旋锁占满的 CPU 核心；
  - `Balanced`（`0.10 ms` / `0.15` / 混合自旋 + 栅栏等待）；
  - `LowVariance`（`0.10 ms` / `0.10` / 关闭混合自旋 + 栅栏等待）：实测可消除手动限 60 FPS 时的 `31 ms` 双帧长尾；
  - `AmdDefaultSpin`（AMD 默认配置）与 `FollowCap`（限帧/自动 VRR 时选 `LowVariance`，不限帧时选 `Cs2AntiStall`）。
- **Reverse-Z 与运动矢量约定**：`depthInverted != 0` 时交换 `cameraNear`/`cameraFar`；顶到底归一化后的 MV 缩放为 `(-renderW, +renderH)`。
- **独立 UI**：通过 `REGISTERUIRESOURCE_DX12` 启用 `ENABLE_INTERNAL_UI_DOUBLE_BUFFERING` 与 `USE_PREMUL_ALPHA`。

### 5.2 NVIDIA Streamline 后端（`FgBackendDlss`）
- 加载 `sl.interposer.dll`（SDK v2.14.16），启用 `kFeatureDLSS_G`、`kFeatureReflex`、`kFeaturePCL`，并配置 **`eUseManualHooking | eDisableCLStateTracking | eUseFrameBasedResourceTagging`** 避免与 `dxgi.dll` 代理产生递归挂钩。
- 保留原始 `m_NativeDevice` 用于 D3D11↔D3D12 共享资源/栅栏互操作，同时单次升级 `m_Device` 交给 Streamline。
- **6 槽主线程帧令牌配对环（`m_TokenQueue[6]`）**：
  - 主线程 `GameManager.Update` Prefix 在 `InputManager.Update` 采样前调用 `slReflexSleep` + PCL `SimulationStart` + `slGetNewFrameToken`；
  - `PrepareFrame` 按 `frameIndex` 与令牌环严格 1:1 匹配；若遇错帧或 `SetConstants / SetTagForFrame / SetOptions` 失败，当帧显式暂停生成（`eOff`）并在恢复首帧强制 `reset=1`。
- **DRS 防抖配置缓存（`CachedDlssgOpts`）**：稳定物理分配尺寸，仅通过 `slSetTagForFrame` 更新逐帧深度/MV 有效矩形，避免动态分辨率下每帧重配 `slDLSSGSetOptions` 冲毁倍率采样窗口。
- **Reflex 限帧所有权分离**：区分请求值与 SDK 实际接受值并限频重试，仅在 Reflex 确认生效时由 `HandlesBaseFpsCap()` 接管，杜绝双限帧器打架或静默失效。
- **多帧生成与菜单感知看门狗**：支持 `Fixed (2×/3×/4×)`、`Auto`、`RTX 50 Dynamic VRR`（>60 Hz 目标 `刷新率 - 3 Hz`），并结合相机运动与 `eOk` 状态识别合法的全屏菜单 `1×` 暂停，避免误触发硬恢复。

---

## 6. 部署、诊断与安全红线

- **`.payload` 载荷隔离（`FrameGenBridgeInstaller`）**：全部 10 个原生文件以 `.payload` 扩展名存于 `FGPayload\`，避免 CS2 模组加载器将其当作托管程序集加载；安装/更新/卸载全程执行 SHA-256 清单校验，拒绝覆盖非本 Mod 的第三方 `dxgi.dll`（依据清单哈希或二进制指纹 `UtFg_WrapDxgiFactory`），占用文件走同卷 `*.ut-old-*` 改名热替换。
- **`DlssShadowFixer`**：首次修复前自动备份原版 `nvngx_dlss.dll.bak`，支持随时一键无损还原。
- **`LocalLegacyCleaner` / `CleanupLocal.ps1`**：精确识别当前激活播放集下的 Paradox Mods 与本地多副本遮蔽冲突、旧版 `170832_*` 缓存与临时文件；严格红线保护——绝不触碰 `ModsSettings\UpscalerTuner\` 用户配置、第三方 `dxgi.dll`、`.bak` 备份以及包含 `.csproj`/`.git` 的源码仓库。
- **`GameRestarter`**：拉起剥离 `DOORSTOP_*` 环境变量的隐藏 PowerShell 进程，待 `Cities2.exe` 完全退出并执行可选清理后，通过 `steam://rungameid/949230` 或原命令行重启游戏。

---

## 7. 验证体系与已知边界

1. **托管离线回归（`tests/PatchTest/Program.cs`）**：直接针对 `Cities2_Data\Managed` 运行 12 组测试，覆盖全部 7 组 Harmony 补丁、ABI v2 字节对齐（`52 B / 400 B / 56 B`）、Streamline 双精度矩阵、安装器/清理器/DLSS 修复器生命周期及中英词条完整性。
2. **本机硬件 GPU 冒烟（`native/tests/FgSmokeTest.cpp`）**：真实 D3D11 + `dxgi.dll` + `FgProxySwapChain` + FSR FG，覆盖 HUD 差分、显式 UI、缩放视口（`2560×1440 -> 3840×2160`）、UI 失败回退、Resize 与指标统计。
3. **D3D12 WARP + 模拟 Streamline 单元测试（`native/tests/FgDlssUnitTest.cpp`）**：覆盖固定 2×/3×/4×、2 档与 5 档循环 DRS（验证 12 次分配而非 362 次）、`ResizeBuffers`、Reflex 拒帧重试、200 帧合法全屏菜单 1×、帧令牌错配跳过与恢复、SDK 拒帧恢复、显式 UI 消失清除标签共 9 大场景。
4. **显示端节奏采集（`Tools/Measure-FgSession.ps1`）**：基于 PresentMon v2.6.1+，前后校验桥接 DLL 与 INI 哈希防串帧，按交换链输出 `P50/P95/P99`、`>33.3 ms` 停留数与 `FrameType` 分布。

### 诚实边界与待完成项
- 游戏内状态栏的呈现帧率带 `≈` 标注，属于基础提交与 SDK 派发/报告倍率的估算值，不等同于物理显示器扫描间隔；
- **城市实景长时对比、光学端到端延迟以及物理 RTX 40 / RTX 50 真机验收**仍待补全（完整验收口径见 [Docs/Audits/2026-12-14/2.4.17.md](Docs/Audits/2026-12-14/2.4.17.md)）。
