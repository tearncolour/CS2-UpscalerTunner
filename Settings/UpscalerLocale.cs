using System;
using System.Collections.Generic;
using Colossal;

namespace UpscalerTuner.Settings
{
    /// <summary>
    /// 选项页面的中英文词条（v2.0 含帧生成/插帧标签页）。其他语言自动回退到 en-US。
    /// </summary>
    internal sealed class UpscalerLocale : IDictionarySource
    {
        private readonly UpscalerSettings m_Settings;

        private readonly bool m_Chinese;

        public UpscalerLocale(UpscalerSettings settings, bool chinese)
        {
            m_Settings = settings;
            m_Chinese = chinese;
        }

        public IEnumerable<KeyValuePair<string, string>> ReadEntries(IList<IDictionaryEntryError> errors, Dictionary<string, int> indexCounts)
        {
            var s = m_Settings;
            var entries = new Dictionary<string, string>
            {
                { s.GetSettingsLocaleID(), T("超分与插帧调优 UpscalerTuner", "Upscaler & FrameGen Tuner") },
                { s.GetOptionTabLocaleID(UpscalerSettings.kGeneralTab), T("超分调优", "Upscaler Tuning") },
                { s.GetOptionTabLocaleID(UpscalerSettings.kFrameGenTab), T("帧生成 / 插帧", "Frame Generation") },
                { s.GetOptionTabLocaleID(UpscalerSettings.kVendorTab), T("显卡专属与维护", "Vendor & Diagnostics") },

                { s.GetOptionGroupLocaleID(UpscalerSettings.kStatusGroup), T("运行状态", "Live Status") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kScaleGroup), T("渲染比例与抗锯齿", "Resolution & Anti-Aliasing") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kJitterGroup), T("时序采样、抖动与纹理锐度", "Jitter, Temporal Stability & Texture LOD") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kPostGroup), T("锐化与动态遮罩 (Auto-Reactive)", "Sharpening & Auto-Reactive Mask") },

                { s.GetOptionGroupLocaleID(UpscalerSettings.kFgStatusGroup), T("插帧运行状态", "Frame Generation Status") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kFgDeployGroup), T("原生插帧组件安装与重启", "Native FG Bridge Installation & Restart") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kFgControlGroup), T("插帧引擎与 HUD 分离", "Frame Generation Engine & HUD Separation") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kFgAdvancedGroup), T("插帧高级诊断", "Frame Generation Diagnostics") },

                { s.GetOptionGroupLocaleID(UpscalerSettings.kFsr4Group), T("AMD FSR 4 修复与稳定性", "AMD FSR 4 Fixes & Stability") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kDlssGroup), T("NVIDIA DLSS 4.5 调优", "NVIDIA DLSS 4.5 Tuning") },
                { s.GetOptionGroupLocaleID(UpscalerSettings.kMaintenanceGroup), T("维护与诊断", "Maintenance & Diagnostics") },
            };

            // ---- 状态 ----
            Option(entries, nameof(UpscalerSettings.ActiveStatus),
                T("当前超分状态", "Active upscaler"),
                T("显示当前识别到的显卡、图形 API、激活的超分器、实际渲染→输出分辨率、Halton 抖动相位和 Auto-Reactive 状态。",
                    "Shows detected GPU, graphics API, active upscaler, render-to-display resolution, Halton jitter phase count, and Auto-Reactive state."));

            Option(entries, nameof(UpscalerSettings.EnvironmentNotice),
                T("环境提示", "Environment advisory"),
                T("针对当前显卡与游戏安装目录自动检测到的兼容性提醒。",
                    "Hardware and installation advisories detected automatically for your system."));

            Option(entries, nameof(UpscalerSettings.FixDlssShadowingAndRestart),
                T("修复双份 nvngx_dlss.dll 冲突并重启", "Fix nvngx_dlss.dll conflict & restart"),
                T("自动将游戏根目录旧版 nvngx_dlss.dll（如 3.1.11.0）备份为 nvngx_dlss.dll.bak，并热替换为 Cities2_Data\\Plugins\\x86_64 中的新版 DLSS 4.5，随后重启游戏立即生效；随时可在「显卡专属与维护」一键还原。",
                    "Automatically backs up the legacy game-root nvngx_dlss.dll (e.g. 3.1.11.0) to nvngx_dlss.dll.bak, hot-swaps in the newer DLSS 4.5 DLL from Cities2_Data\\Plugins\\x86_64, and restarts the game. Reversible anytime on the Vendor tab."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.FixDlssShadowingAndRestart))] = T(
                "即将备份游戏根目录旧版 nvngx_dlss.dll 为 nvngx_dlss.dll.bak，同步替换为插件目录的 DLSS 4.5 并立即重启游戏（未保存的存档进度不会自动保存）。确定继续吗？",
                "This will back up the legacy game-root nvngx_dlss.dll to nvngx_dlss.dll.bak, replace it with the DLSS 4.5 DLL from Plugins/x86_64, and immediately restart the game. Unsaved city progress will be lost. Continue?");

            Option(entries, nameof(UpscalerSettings.CleanLocalLegacyConflictAndRestart),
                T("一键清理本地旧版并重启", "Clean local old version & restart"),
                T("自动安全删除 Mods\\UpscalerTuner 等本地旧版 Mod 残留、重复旧版 Paradox Mods (170832_*) 缓存及 *.ut-old-* 临时文件（保留 ModsSettings 配置与第三方 dxgi.dll），随后自动重启游戏加载干净最新版。",
                    "Safely removes local legacy UpscalerTuner folders (e.g. Mods\\UpscalerTuner), older duplicate Paradox Mods (170832_*) caches, and *.ut-old-* temp files (preserving ModsSettings & third-party dxgi.dll), then restarts the game."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.CleanLocalLegacyConflictAndRestart))] = T(
                "即将清理检测到的本地旧版 UpscalerTuner 残留与重复缓存（不会删除你的 ModsSettings 配置和第三方 dxgi.dll），并立即重启游戏使其生效。未保存的存档进度不会自动保存，确定继续吗？",
                "This will remove detected local legacy UpscalerTuner remnants and older duplicate caches (preserving ModsSettings and any third-party dxgi.dll), then immediately restart the game. Unsaved progress will be lost. Continue?");

            Option(entries, nameof(UpscalerSettings.UpscalerOnlyMode),
                T("仅使用超分（完全关闭插帧，零额外开销）", "Upscaler-Only mode (disable Frame Gen, zero overhead)"),
                T("开启后立即卸载 HDRP 插帧捕获 Pass、释放插帧共享显存并跳过 UI Blit 挂钩，同时自动把原生代理设为 ProxyEnabled=0（下次启动完全直通原版 DX11，零桥接与显存开销），只保留超分画质/抖动/FSR4/DLSS 修复。",
                    "Immediately unloads the HDRP FrameGen capture pass, frees capture VRAM, bypasses the UI blit hook, and writes ProxyEnabled=0 (next launch runs pure vanilla DX11 with zero bridge overhead) while keeping all Super-Resolution fixes active."));

            // ---- 缩放 ----
            Option(entries, nameof(UpscalerSettings.ScaleMode),
                T("渲染比例覆盖", "Render scale override"),
                T("原版菜单最高只到「极致质量」(83.3%)。这里可解锁 100% 原生分辨率时序抗锯齿（DLAA / FSR NativeAA / XeAA），或任意 50%–100% 自定义渲染比例。",
                    "Vanilla graphics settings stop at Ultra Quality (83.3%). Unlock true 100% NativeAA (DLAA / FSR NativeAA / XeAA) or any custom 50%–100% render scale."));

            EnumOption(entries, ScaleOverrideMode.FollowGame, T("跟随游戏设置", "Follow game quality"));
            EnumOption(entries, ScaleOverrideMode.NativeAA, T("原生分辨率抗锯齿 (NativeAA 100%)", "NativeAA (100% scale)"));
            EnumOption(entries, ScaleOverrideMode.CustomScale, T("自定义渲染比例", "Custom render scale"));

            Option(entries, nameof(UpscalerSettings.CustomScalePercent),
                T("自定义渲染比例", "Custom render scale"),
                T("当「渲染比例覆盖」选择「自定义渲染比例」时生效（50% = 性能，59% = 平衡，67% = 质量，83% = 极致质量，100% = 原生）。",
                    "Used when Render scale override is set to Custom (50% = Performance, 59% = Balanced, 67% = Quality, 83% = Ultra Quality, 100% = Native)."));

            // ---- 抖动与纹理 ----
            Option(entries, nameof(UpscalerSettings.FixHdrpJitter),
                T("修复 HDRP 抖动相位与幅度（强烈推荐）", "Fix HDRP jitter phase & amplitude (recommended)"),
                T("Unity 2022.3 HDRP 原版将超分抖动锁死在 8 相位并把幅度腰斩 0.5x，导致建筑线条闪烁和细节糊化。开启后按 DLSS/FSR 官方公式扩展至 ceil(8 × 缩放比²) 相位并恢复全像素覆盖。",
                    "Unity 2022.3 HDRP locks upscaler jitter to 8 phases and halves amplitude by 0.5x, causing fine-line shimmer and lost detail. Restores official ceil(8 * scale^2) Halton phases and full subpixel coverage."));

            Option(entries, nameof(UpscalerSettings.JitterAmplitude),
                T("抖动幅度系数", "Jitter amplitude"),
                T("1.00 为 DLSS/FSR 官方标准的完整子像素覆盖（[-0.5, +0.5] 渲染像素）；调回 0.50 等同原版半幅抖动，可用于即时对比。",
                    "1.00 is the official DLSS/FSR full subpixel range ([-0.5, +0.5] render pixels); 0.50 reproduces vanilla halved jitter for A/B comparison."));

            Option(entries, nameof(UpscalerSettings.MipBiasOffset),
                T("纹理 Mip Bias 额外偏移", "Extra texture Mip Bias offset"),
                T("在 HDRP 自动计算的 log2(渲染/输出) 基础上追加的纹理 LOD 偏移。负值（如 -0.35 至 -0.50）可让路面标线和建筑立面更锐利且无锐化白边；0.00 为保持原版。",
                    "Additional texture LOD bias added on top of HDRP's log2(render/display). Negative values (e.g. -0.35 to -0.50) sharpen road markings and facades without halos; 0.00 keeps vanilla."));

            Option(entries, nameof(UpscalerSettings.LinkVtMipBias),
                T("联动 CS2 虚拟纹理 (VT) Mip Bias（路面/地形更清晰）", "Link CS2 Virtual Texturing Mip Bias (sharper roads/terrain)"),
                T("CS2 的地形草地与道路贴图走虚拟纹理（colossal_WorkingSetLodBias），原版未随超分缩放比例补偿导致路面发糊。开启后自动施加保守负向补偿并同步叠加额外偏移，显著提升道路标线与地形锐度。",
                    "CS2 terrain and roads use Virtual Texturing (colossal_WorkingSetLodBias) with no upscaler scale compensation. Enabling applies a safe negative LOD bias so roads, crosswalks, and terrain stay crisp under DLSS/FSR."));

            Option(entries, nameof(UpscalerSettings.ResetHistoryOnCameraCut),
                T("镜头瞬移时自动重置时序历史", "Reset temporal history on camera jump"),
                T("点击市民/建筑跳转或大跨度瞬间移动镜头时自动触发一次超分与插帧历史清零，避免旧帧残影持续数帧。",
                    "Automatically resets upscaler and frame-generation temporal history when jumping across the city, preventing multi-frame ghosting."));

            Option(entries, nameof(UpscalerSettings.CameraCutDistance),
                T("镜头瞬移判定距离", "Camera jump distance threshold"),
                T("单帧相机位移超过此距离时触发历史重置。",
                    "Single-frame camera displacement above this distance triggers a temporal history reset."));

            // ---- 锐化与 Auto-Reactive ----
            Option(entries, nameof(UpscalerSettings.OverrideSharpening),
                T("接管超分后处理锐化", "Override upscaler sharpening"),
                T("原版游戏硬编码了 TND 默设的 enableSharpening=true 且 sharpness=0.50，无法在游戏内调节。开启接管后可自由开关和调节强度。",
                    "Vanilla hardcodes TND's default enableSharpening=true and sharpness=0.50 with no slider. Enable this to toggle and tune sharpening freely."));

            Option(entries, nameof(UpscalerSettings.EnableSharpening),
                T("启用超分锐化 (RCAS)", "Enable upscaler sharpening (RCAS)"),
                T("关闭可彻底消除锐化光晕/白边，并省去 DLSS/FSR4/XeSS3 额外的中间输出纹理和全屏锐化 pass。",
                    "Disabling removes sharpening halos and eliminates the extra intermediate output texture and fullscreen RCAS pass on DLSS, FSR 4, and XeSS 3."));

            Option(entries, nameof(UpscalerSettings.Sharpness),
                T("锐化强度", "Sharpness"),
                T("推荐 0.15–0.35；原版固定 0.50 对城市高密度栅栏和电线往往偏硬。",
                    "Recommended 0.15–0.35; vanilla's fixed 0.50 is often harsh on dense fences, wires, and skylines."));

            Option(entries, nameof(UpscalerSettings.AutoReactive),
                T("Auto-Reactive 动态遮罩策略", "Auto-Reactive mask policy"),
                T("TND 默认对所有超分器开启 Auto-Reactive，并在关闭时有旧帧纹理残留 bug（本 Mod 已底层修复）。「按超分器自动」会为 DLSS 4.5 关闭、为 FSR 4 / FSR 3 / XeSS 3 开启。",
                    "TND enables Auto-Reactive for all upscalers and leaks stale masks when disabled (fixed by this mod). 'Auto by upscaler' disables it on DLSS 4.5 and keeps it on for FSR 4 / FSR 3 / XeSS 3."));

            EnumOption(entries, AutoReactiveMode.AutoByUpscaler, T("按超分器自动（推荐）", "Auto by upscaler (recommended)"));
            EnumOption(entries, AutoReactiveMode.FollowGame, T("跟随游戏原版（常开）", "Follow vanilla (always on)"));
            EnumOption(entries, AutoReactiveMode.ForceOn, T("强制开启", "Force ON"));
            EnumOption(entries, AutoReactiveMode.ForceOff, T("强制关闭（最省 GPU）", "Force OFF (lowest GPU cost)"));

            Option(entries, nameof(UpscalerSettings.ReactiveScale),
                T("Reactive 权重系数 (Scale)", "Reactive scale"),
                T("高级参数：不透明/含透明色差转换为动态遮罩的缩放系数（默认 0.90）。",
                    "Advanced: multiplier converting opaque-vs-transparent color delta into reactive mask weight (default 0.90)."));

            Option(entries, nameof(UpscalerSettings.ReactiveCutoff),
                T("Reactive 触发阈值 (Cutoff)", "Reactive cutoff threshold"),
                T("高级参数：忽略低于此色差的微小透明变化（默认 0.05）。",
                    "Advanced: ignores color deltas below this threshold (default 0.05)."));

            Option(entries, nameof(UpscalerSettings.ReactiveBinaryValue),
                T("Reactive 二值输出上限 (BinaryValue)", "Reactive binary value"),
                T("高级参数：超出阈值像素写入动态遮罩的目标权重（默认 0.50）。",
                    "Advanced: target reactive weight written for pixels exceeding the cutoff threshold (default 0.50)."));

            // ---- 帧生成 / 插帧 ----
            Option(entries, nameof(UpscalerSettings.FgActiveStatus),
                T("插帧状态与帧率", "Frame Generation status"),
                T("基础帧率 → 估算输出。FSR 按约一秒内 SDK 成功提交的生成帧数计，DLSS-G 使用 SDK 报告倍率。实际显示节奏需单独测量。",
                    "Base FPS → estimated output. FSR counts successful SDK submissions over about one second. DLSS-G uses the SDK ratio. Monitor cadence requires separate measurement."));

            Option(entries, nameof(UpscalerSettings.FgInstallStatus),
                T("原生组件安装状态", "Native bridge install status"),
                T("检测游戏根目录 dxgi.dll 与 UpscalerTuner_FG 运行时是否与当前 Mod 内置版本一致。",
                    "Checks whether dxgi.dll and UpscalerTuner_FG in the game root match the bundled mod payload."));

            Option(entries, nameof(UpscalerSettings.FgNotice),
                T("插帧提示", "Frame Generation notice"),
                T("提示原生代理安装状态、后端切换重启要求或后端诊断信息。",
                    "Displays native proxy installation status, backend switch restart notices, or diagnostics."));

            Option(entries, nameof(UpscalerSettings.InstallFgBridgeAndRestart),
                T("安装插帧组件并重启", "Install FG bridge & restart"),
                T("把随包内置的 dxgi.dll 与 UpscalerTuner_FG（含 AMD FSR 3.1/4 + NVIDIA DLSS-G 运行时）自动安装到游戏根目录，并保存设置后自动重启游戏。",
                    "Installs bundled dxgi.dll and UpscalerTuner_FG (AMD FSR 3.1/4 + NVIDIA DLSS-G runtimes) into the game root, saves settings, and automatically restarts the game."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.InstallFgBridgeAndRestart))] = T(
                "即将把原生插帧组件（dxgi.dll + UpscalerTuner_FG）安装到游戏根目录，并立即退出且自动重启游戏。未保存的存档进度不会自动保存，确定继续吗？",
                "This will install the native Frame Generation bridge (dxgi.dll + UpscalerTuner_FG) into the game root and immediately quit and relaunch the game. Unsaved city progress will be lost. Continue?");

            Option(entries, nameof(UpscalerSettings.UpdateFgBridgeAndRestart),
                T("更新插帧组件并重启", "Update FG bridge & restart"),
                T("将游戏根目录里的原生插帧组件热更新到当前 Mod 内置最新版本，并自动重启游戏使其生效。",
                    "Updates the native Frame Generation bridge in the game root to the latest bundled version and automatically restarts the game."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.UpdateFgBridgeAndRestart))] = T(
                "即将把游戏根目录的原生插帧组件更新至最新版本，并立即退出且自动重启游戏。确定继续吗？",
                "This will update the native Frame Generation bridge in the game root to the latest bundled version and restart the game. Continue?");

            Option(entries, nameof(UpscalerSettings.UninstallFgBridgeAndRestart),
                T("卸载插帧组件并重启", "Uninstall FG bridge & restart"),
                T("安全移除本 Mod 安装的 dxgi.dll 与 UpscalerTuner_FG（仅删除哈希匹配的自装文件），恢复原版 DX11 并自动重启游戏。",
                    "Safely removes dxgi.dll and UpscalerTuner_FG installed by this mod (hash-verified only), restoring vanilla DX11 and restarting the game."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.UninstallFgBridgeAndRestart))] = T(
                "即将从游戏根目录卸载原生插帧组件，恢复原版 DX11 渲染并自动重启游戏（超分优化仍可照常使用）。确定继续吗？",
                "This will remove the native Frame Generation bridge from the game root, restore vanilla DX11, and restart the game (upscaler tuning remains available). Continue?");

            Option(entries, nameof(UpscalerSettings.RestartGameNow),
                T("立即重启游戏", "Restart game now"),
                T("保存当前设置后正常退出并自动重新启动《都市：天际线 2》，使需要重启的配置变更立刻生效。",
                    "Saves settings, exits cleanly, and automatically relaunches Cities: Skylines II so pending restart changes take effect."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.RestartGameNow))] = T(
                "即将保存当前设置并重启《都市：天际线 2》。未保存的存档进度不会自动保存，确定立即重启吗？",
                "This will save mod settings and restart Cities: Skylines II now. Unsaved city progress will be lost. Continue?");

            Option(entries, nameof(UpscalerSettings.FgEnabled),
                T("启用帧生成（随时开关）", "Enable Frame Generation (live toggle)"),
                T("实时开启或关闭引擎级插帧，无需重启游戏。进入主菜单或加载界面时会自动暂停插帧以保证无伪影。",
                    "Toggles engine-integrated Frame Generation live without restarting. Automatically pauses on menus and loading screens."));

            Option(entries, nameof(UpscalerSettings.ShowWarmupProgress),
                T("进存档自动显示着色器/虚拟纹理预热进度条（推荐）", "Show shader & Virtual Texturing warmup progress bar (recommended)"),
                T("进入存档后如检测到虚拟纹理（VT）或显卡着色器正在后台构建，将在右下角弹出原生进度条，并临时加速 VT 加载与短暂停顿插帧，避免首次黑地皮误判并更快出图；完成后自动启用插帧。",
                    "Displays CS2's native progress notification when entering a city while Virtual Texturing or GPU shaders are warming up, temporarily boosting VT init and pausing Frame Generation so terrain loads faster."));

            Option(entries, nameof(UpscalerSettings.FgBackend),
                T("插帧后端选择（重启生效）", "Frame Generation backend (restart required)"),
                T("「自动」在 RTX 40/50（开启 HAGS）上优先使用 NVIDIA DLSS-G + Reflex，其余显卡（含 AMD RX 7900 XTX / RDNA 2-4 / Intel / RTX 20-30）自动使用 AMD 官方 FidelityFX SDK v2.4.0 FSR 3.1/4 插帧。",
                    "Auto selects NVIDIA DLSS-G + Reflex on RTX 40/50 (with HAGS enabled), and falls back to official AMD FidelityFX SDK v2.4.0 FSR 3.1/4 FG on all other GPUs (including AMD RX 7900 XTX / Intel / RTX 20-30)."));

            EnumOption(entries, FgBackendChoice.Auto, T("自动选择（推荐）", "Auto (recommended)"));
            EnumOption(entries, FgBackendChoice.FsrFrameGen, T("AMD FSR 3.1 / 4 插帧（全显卡通用）", "AMD FSR 3.1 / 4 FG (all GPUs)"));
            EnumOption(entries, FgBackendChoice.DlssFrameGen, T("NVIDIA DLSS-G 插帧（RTX 40/50）", "NVIDIA DLSS-G (RTX 40/50)"));
            EnumOption(entries, FgBackendChoice.Off, T("禁用原生插帧后端", "Disable FG backend"));

            Option(entries, nameof(UpscalerSettings.FgHudMode),
                T("UI / HUD 分离模式", "UI / HUD separation mode"),
                T("「无损 HUD 差分」把纯 3D 画面与最终画面交给插帧引擎自动分离 UI（已升级 IEC 61966-2-1 精确 sRGB 8-bit 量化消除暗部噪点），兼容所有 Mod/IMGUI；「独立 UI 贴图叠加」直接把 Coherent UI 独立纹理以预乘 Alpha 交给插帧引擎叠回，零冗余拷贝且毛玻璃边缘最干净。",
                    "'HUDless diff' passes pure 3D HUDless color + final backbuffer (with exact IEC 61966-2-1 8-bit sRGB quantization) for clean UI extraction across all IMGUI mods; 'Explicit UI texture' feeds Coherent's separate premultiplied UI texture directly into FG composition with zero duplicate copies."));

            EnumOption(entries, FgHudSeparationChoice.HudlessDiff, T("无损 HUD 差分（推荐，全 Mod 兼容）", "HUDless diff (recommended, all mods)"));
            EnumOption(entries, FgHudSeparationChoice.ExplicitUiTexture, T("独立 UI 贴图叠加（零毛玻璃残影）", "Explicit Coherent UI texture"));
            EnumOption(entries, FgHudSeparationChoice.None, T("关闭 HUD 分离（对比测试用）", "None (A/B test only)"));

            Option(entries, nameof(UpscalerSettings.FgPacingMode),
                T("FSR 帧节奏与 CPU 调度策略（AMD）", "FSR frame pacing & CPU scheduling (AMD)"),
                T("按限帧自动在不限帧时使用 CS2 抗卡顿，手动限帧或自动 VRR 时使用低抖动。固定档始终保持你的选择。实际效果受 GPU 负载和显示模式影响。",
                    "Follow cap selects Anti-Stall when uncapped and Low variance with manual or VRR caps. Fixed presets stay selected. Results depend on GPU load and display mode."));

            EnumOption(entries, FgPacingChoice.FollowCap, T("按限帧自动", "Follow cap"));
            EnumOption(entries, FgPacingChoice.Cs2AntiStall, T("CS2 抗卡顿（混合休眠 + 防锁低帧，推荐）", "CS2 Anti-Stall (hybrid sleep + anti-lock, recommended)"));
            EnumOption(entries, FgPacingChoice.Balanced, T("平衡节奏（混合休眠 + 中等方差）", "Balanced (hybrid sleep + moderate variance)"));
            EnumOption(entries, FgPacingChoice.LowVariance, T("低抖动（无混合自旋 + 栅栏等待，推荐对比）", "Low variance (no hybrid spin + fence wait)"));
            EnumOption(entries, FgPacingChoice.AmdDefaultSpin, T("AMD SDK 原版默认（纯自旋锁，占 CPU）", "AMD SDK stock default (busy spinlock)"));

            Option(entries, nameof(UpscalerSettings.FgBaseFpsCapMode),
                T("VRR 护栏 / 基础帧率上限", "VRR guardrail / base FPS cap"),
                T("插帧开启后若总输出帧率冲破显示器 VRR/FreeSync/G-Sync 刷新率上限，会产生撕裂或 VSync 锁帧卡顿。「自动 VRR 护栏」自动读取当前显示器刷新率并按 (刷新率 - 3) / 倍率 精确限速（例如 144Hz 2x → 稳控基础帧 70 FPS，总输出 140 FPS 始终留在 VRR 区间）。",
                    "Prevents interpolated FPS from exceeding your VRR/FreeSync/G-Sync refresh ceiling (which causes tearing or VSync stutter). 'Auto VRR' reads your monitor refresh rate and paces base FPS to (RefreshHz - 3) / multiplier (e.g. 70 base -> 140 display on 144Hz 2x)."));

            EnumOption(entries, FgBaseFpsCapChoice.Off, T("关闭（不限基础帧率）", "Off (uncapped)"));
            EnumOption(entries, FgBaseFpsCapChoice.AutoVrr, T("自动 VRR 护栏（(刷新率-3)/倍率，推荐 VRR 屏）", "Auto VRR guardrail ((RefreshHz - 3) / mult)"));
            EnumOption(entries, FgBaseFpsCapChoice.Manual, T("手动指定基础帧率上限", "Manual base FPS cap"));

            Option(entries, nameof(UpscalerSettings.FgManualBaseFpsCap),
                T("手动基础帧率上限 (FPS)", "Manual base FPS cap"),
                T("当「基础帧率上限」设为「手动」时生效。实际屏幕显示帧率 = 基础帧率 × 插帧倍率（如设为 60 则 2x 插帧稳定输出 120 FPS）。",
                    "Used when Base FPS cap is set to Manual. Final display FPS = base FPS * multiplier (e.g. 60 base -> 120 display at 2x)."));

            Option(entries, nameof(UpscalerSettings.FgDlssgMode),
                T("DLSS-G 运行模式（NVIDIA）", "DLSS-G operating mode (NVIDIA)"),
                T("「固定倍率」按下方 2x/3x/4x 恒定插帧；「自动」在静止菜单或低动态画面自动暂停插帧减少伪影；「动态 VRR (RTX 50)」自动动态调节多帧倍率贴合显示器刷新率。",
                    "'Fixed' keeps the selected 2x/3x/4x multiplier; 'Auto' pauses FG on static menus/scenes to minimize artifacts; 'Dynamic VRR (RTX 50)' dynamically scales MFG to match monitor refresh rate."));

            EnumOption(entries, FgDlssgModeChoice.Fixed, T("固定倍率（2x / 3x / 4x）", "Fixed multiplier (2x / 3x / 4x)"));
            EnumOption(entries, FgDlssgModeChoice.Auto, T("自动（静止/菜单自动暂停）", "Auto (pauses on static scenes/menus)"));
            EnumOption(entries, FgDlssgModeChoice.DynamicVrr, T("动态 VRR 多帧生成（RTX 50 专属）", "Dynamic VRR MFG (RTX 50)"));

            Option(entries, nameof(UpscalerSettings.FgDlssgMultiplier),
                T("DLSS-G 帧率倍率（NVIDIA）", "DLSS-G frame multiplier (NVIDIA)"),
                T("RTX 40 系最高支持 2x，RTX 50 系支持多帧生成（3x / 4x）；超出显卡上限时会自动钳制到硬件支持的最大倍率。",
                    "RTX 40 supports 2x; RTX 50 supports Multi-Frame Generation (3x / 4x). Automatically clamped to hardware max."));

            EnumOption(entries, FgMultiplierChoice.X2, T("2x（每帧插 1 帧）", "2x (1 generated frame)"));
            EnumOption(entries, FgMultiplierChoice.X3, T("3x（每帧插 2 帧，RTX 50）", "3x (2 generated frames, RTX 50)"));
            EnumOption(entries, FgMultiplierChoice.X4, T("4x（每帧插 3 帧，RTX 50）", "4x (3 generated frames, RTX 50)"));

            Option(entries, nameof(UpscalerSettings.FgReflexMode),
                T("NVIDIA Reflex 低延迟模式", "NVIDIA Reflex low latency"),
                T("DLSS-G 运行期间按规范至少启用 Low Latency；可在「开启」与「开启 + Boost」之间切换。",
                    "DLSS-G requires Reflex at least On while active; choose between On and On + Boost."));

            EnumOption(entries, FgReflexChoice.Off, T("关闭（插帧开启时自动升为开启）", "Off (auto-On while DLSS-G active)"));
            EnumOption(entries, FgReflexChoice.LowLatency, T("开启（Low Latency）", "On (Low Latency)"));
            EnumOption(entries, FgReflexChoice.LowLatencyBoost, T("开启 + Boost", "On + Boost"));

            Option(entries, nameof(UpscalerSettings.FgAllowAsyncCompute),
                T("FSR 插帧启用异步计算 (Async Compute)", "FSR FG Async Compute"),
                T("允许 AMD FSR 3.1/4 插帧在独立异步计算队列上与图形队列并行，通常可降低插帧开销；若个别驱动出现闪屏可关闭。",
                    "Allows AMD FSR 3.1/4 FG to overlap on an async compute queue for lower overhead; disable if a driver exhibits stutter."));

            Option(entries, nameof(UpscalerSettings.FgUiPremulAlpha),
                T("Coherent UI 预乘 Alpha 混合（独立 UI 模式）", "Coherent UI premultiplied alpha (Explicit UI)"),
                T("CS2 的 Coherent UI 使用预乘 Alpha 渲染。开启后向 AMD FFX 传入 USE_PREMUL_ALPHA 标志，彻底消除半透明工具栏、阴影与小字边缘的黑边发暗问题。",
                    "CS2's Coherent UI renders premultiplied alpha. Passing USE_PREMUL_ALPHA to AMD FFX eliminates dark fringes around translucent toolbars, shadows, and crisp text."));

            Option(entries, nameof(UpscalerSettings.FgFlipMvY),
                T("反转插帧运动矢量 Y 轴（诊断用）", "Invert FG motion vector Y axis (diagnostic)"),
                T("默认已按 CS2 HDRP 顶到底翻转精确校准为 +renderHeight；仅在实测垂直拖动镜头发现残影反方向时开启测试。",
                    "Calibrated for CS2 HDRP top-down normalized MVs (+renderHeight); enable only if vertical camera pan shows reversed motion artifacts."));

            Option(entries, nameof(UpscalerSettings.FgDebugOverlay),
                T("FSR 插帧内置调试视图", "FSR FG built-in debug overlay"),
                T("启用 AMD FidelityFX SDK 内置的撕裂线 / 帧节奏线 / 光流与运动矢量调试画面，可直观确认真插帧与 MV 方向是否完全对齐。",
                    "Enables AMD FidelityFX SDK built-in tear lines, pacing lines, reset indicators, or full optical-flow / MV debug view."));

            EnumOption(entries, FgDebugOverlayChoice.Off, T("关闭", "Off"));
            EnumOption(entries, FgDebugOverlayChoice.TearLines, T("撕裂指示线（Tear Lines）", "Tear lines"));
            EnumOption(entries, FgDebugOverlayChoice.PacingLines, T("帧节奏线（Pacing Lines）", "Pacing lines"));
            EnumOption(entries, FgDebugOverlayChoice.ResetIndicators, T("重置指示（Reset Indicators）", "Reset indicators"));
            EnumOption(entries, FgDebugOverlayChoice.FullDebugView, T("完整光流与 MV 调试视图", "Full debug view (OF/MV)"));

            Option(entries, nameof(UpscalerSettings.OpenFgLog),
                T("打开原生插帧日志", "Open native FG log"),
                T("打开游戏根目录 UpscalerTuner_FG\\UpscalerTunerFG.log，查看 DXGI 接管、FSR/Streamline 初始化和运行期诊断。",
                    "Opens <GameRoot>\\UpscalerTuner_FG\\UpscalerTunerFG.log for DXGI proxy, FSR FG, and Streamline diagnostics."));

            // ---- AMD FSR 4 ----
            Option(entries, nameof(UpscalerSettings.FixFsr4DuplicateCopy),
                T("修复 FSR 4 冗余 BiasColorMask 拷贝", "Fix FSR 4 duplicate BiasColorMask copy"),
                T("跳过 TND.Upscaling.FSR4 每帧向未使用槽位 BiasColorMask(7) 重复提交 ReactiveMask 的冗余共享纹理拷贝。",
                    "Skips TND.Upscaling.FSR4's redundant per-frame ReactiveMask copy into the unused BiasColorMask(7) slot."));

            Option(entries, nameof(UpscalerSettings.Fsr4LimitQueuedFrames),
                T("FSR 4 + DX11 帧队列限制为 1（防潜在竞态）", "Clamp maxQueuedFrames=1 on FSR 4 + DX11"),
                T("启用 FSR 4 超分时将帧队列收紧到 1，规避原生 FSR4UnityPlugin.dll 单 CommandAllocator 竞态；切走后自动恢复原值。",
                    "Clamps maxQueuedFrames to 1 while FSR 4 upscaler is active on DX11 to mitigate its single CommandAllocator race."));

            // ---- NVIDIA DLSS 4.5 ----
            Option(entries, nameof(UpscalerSettings.FixDlssQualityMapping),
                T("修复 DLSS UltraQuality / NativeAA 档位映射", "Fix DLSS UltraQuality / NativeAA mapping"),
                T("修复 TND.Upscaling.DLSS4 将所有 ≥66% 比例都映射为 MaximumQuality 的问题，正确传入 NativeAA (≥99%) 与 UltraQuality (≥80%)。",
                    "Fixes TND.Upscaling.DLSS4 mapping all scales >= 66% to MaximumQuality; passes NativeAA (>= 99%) and UltraQuality (>= 80%)."));

            Option(entries, nameof(UpscalerSettings.OptimizeDlss4Pipeline),
                T("DLSS 4.5 零冗余直出优化（跳过多余 40MB HDR 锐化 Pass，推荐）", "DLSS 4.5 zero-overhead direct output (skip redundant RCAS pass, recommended)"),
                T("TND 框架默认对 DLSS 4.5 额外分配一张全分辨率 HDR 中间纹理 _DLSSOutput（约 40MB 显存）并每帧多跑一轮全屏 RCAS 锐化。DLSS 4.5 Transformer 本身已足够锐利，开启此项后直接写入输出缓冲，提升帧率并消除锐化光晕。",
                    "TND normally allocates a second full-res HDR UAV (_DLSSOutput, ~40 MB) and runs an extra fullscreen RCAS sharpen pass every frame on DLSS 4.5. Enabling writes DLSS 4.5 directly to HDRP output for higher FPS and cleaner edges."));

            Option(entries, nameof(UpscalerSettings.DlssPreset),
                T("DLSS 4 / 4.5 渲染预设策略", "DLSS 4 / 4.5 render preset strategy"),
                T("推荐「DLSS 4.5 智能分档」：高比例用高速 K、平衡/性能用 2 代 M、仅 3x 超高性能用重型 L，兼顾帧率与清晰度。注意：强行全档套用 Preset L 会在质量/平衡档造成显著降帧！修改后下一帧自动热重载。",
                    "Recommended: 'Smart 4.5 Balanced' uses fast Preset K for Quality+, 2nd-gen M for Balanced/Performance, and heavy L only for 3x Ultra Performance. Warning: forcing Preset L on Quality/Balanced significantly lowers FPS!"));

            EnumOption(entries, DlssPresetChoice.Default, T("驱动默认 (NVIDIA 官方 4.5 默认曲线)", "Driver default (NVIDIA 4.5 default)"));
            EnumOption(entries, DlssPresetChoice.Smart45Balanced, T("DLSS 4.5 智能分档（质量K / 平衡性能M / 超高性L，推荐高帧）", "Smart 4.5 Balanced (Quality K / Bal-Perf M / UP L, recommended)"));
            EnumOption(entries, DlssPresetChoice.Smart45Quality, T("DLSS 4.5 高画质分档（质量~性能M / 超高性L，RTX 40/50）", "Smart 4.5 Quality (DLAA-Perf M / UP L, RTX 40/50)"));
            EnumOption(entries, DlssPresetChoice.PresetK, T("强制全档 Preset K（1代 Transformer，全系 RTX 最稳）", "Force Preset K (1st-gen Transformer, fastest)"));
            EnumOption(entries, DlssPresetChoice.PresetM, T("强制全档 Preset M（DLSS 4.5 2代，高清晰中等开销）", "Force Preset M (DLSS 4.5 2nd-gen, sharper)"));
            EnumOption(entries, DlssPresetChoice.PresetL, T("强制全档 Preset L（仅 3x 超高性能设计，高画质档大幅降帧）", "Force Preset L (3x Ultra-Perf only; heavy FPS drop on Quality!)"));
            EnumOption(entries, DlssPresetChoice.PresetJ, T("强制全档 Preset J（早期 Transformer）", "Force Preset J (early Transformer)"));
            EnumOption(entries, DlssPresetChoice.PresetF, T("强制全档 Preset F（旧版 CNN）", "Force Preset F (legacy CNN)"));

            Option(entries, nameof(UpscalerSettings.DlssDllStatus),
                T("nvngx_dlss.dll 双份文件检测", "nvngx_dlss.dll version check"),
                T("检查游戏根目录与 Cities2_Data/Plugins/x86_64 中两份 nvngx_dlss.dll 的版本，提示旧版遮蔽风险。",
                    "Compares nvngx_dlss.dll versions in the game root and Cities2_Data/Plugins/x86_64 to detect legacy DLL shadowing."));

            Option(entries, nameof(UpscalerSettings.RestoreDlssBackupAndRestart),
                T("还原原版 nvngx_dlss.dll 并重启", "Restore original nvngx_dlss.dll & restart"),
                T("将此前自动备份的 nvngx_dlss.dll.bak 还原回游戏根目录并重启游戏。",
                    "Restores the previously backed-up nvngx_dlss.dll.bak to the game root and restarts the game."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.RestoreDlssBackupAndRestart))] = T(
                "即将把游戏根目录的 nvngx_dlss.dll.bak 还原为原版 nvngx_dlss.dll 并立即重启游戏。确定继续吗？",
                "This will restore nvngx_dlss.dll.bak back to nvngx_dlss.dll in the game root and restart the game. Continue?");

            // ---- 维护与诊断 ----
            Option(entries, nameof(UpscalerSettings.DiagnosticsStatus),
                T("补丁运行统计", "Patch diagnostics"),
                T("实时汇总挂载补丁数、抖动修复帧数、省去 FSR 4 拷贝数、拦截旧遮罩数与独立 UI 拦截数。",
                    "Live counters for active patches, jitter-fixed frames, skipped FSR 4 copies, blocked stale masks, and intercepted UI blits."));

            Option(entries, nameof(UpscalerSettings.LocalLegacyStatus),
                T("本地旧版残留检测", "Local legacy install check"),
                T("自动排查 Mods\\、.cache\\Mods\\local、BepInEx\\plugins 中的本地旧版 UpscalerTuner 文件夹、重复旧版 PMOD (170832_*) 缓存及 *.ut-old-* 残留。",
                    "Scans Mods\\, .cache\\Mods\\local, BepInEx\\plugins, duplicate older PMOD (170832_*) caches, and *.ut-old-* temp leftovers."));

            Option(entries, nameof(UpscalerSettings.CleanLocalLegacyAndRestart),
                T("一键清理本地旧版并重启", "Clean local old version & restart"),
                T("安全移除本地手动安装的旧版 UpscalerTuner 目录、重复旧版 PMOD 缓存与 *.ut-old-* 临时文件（若当前正从本地加载，将在游戏退出后自动删除再重启，方便彻底切到 Paradox Mods 订阅版）。不删配置与第三方 dxgi.dll。",
                    "Safely removes local manual UpscalerTuner installs, older duplicate PMOD caches, and *.ut-old-* temp files (locked active DLLs are removed automatically right after exit before relaunch). Preserves settings & third-party dxgi.dll."));
            entries[s.GetOptionWarningLocaleID(nameof(UpscalerSettings.CleanLocalLegacyAndRestart))] = T(
                "即将清理本地旧版 UpscalerTuner 安装目录、旧缓存与临时文件（保留 ModsSettings 配置与第三方 dxgi.dll）并自动重启游戏。注意：若当前激活播放集尚未添加并启用 Paradox Mods 版 (170832)，清理唯一本地副本后需在当前播放集启用 170832 才会加载本 Mod。确定继续吗？",
                "This will delete local UpscalerTuner install folders, older duplicate caches, and temp files (preserving ModsSettings & third-party dxgi.dll), then restart the game. Note: if Paradox Mods (170832) is not enabled in your currently active playset, add and enable 170832 in that playset after restart. Continue?");

            Option(entries, nameof(UpscalerSettings.DiagnosticLogging),
                T("详细诊断日志", "Verbose diagnostic logging"),
                T("将状态变化与关键参数写入 UpscalerTuner.log，便于排查问题。",
                    "Writes state transitions and diagnostics to UpscalerTuner.log."));

            Option(entries, nameof(UpscalerSettings.ResetHistoryNow),
                T("立即重置时序历史", "Reset temporal history now"),
                T("手动清零当前超分与插帧的历史缓冲。",
                    "Manually clears the active upscaler and frame-generation temporal history buffers."));

            Option(entries, nameof(UpscalerSettings.ResetDefaults),
                T("恢复推荐默认设置", "Restore recommended defaults"),
                T("将本 Mod 所有选项恢复为推荐默认值并立即生效。",
                    "Resets all UpscalerTuner options to recommended defaults and applies immediately."));

            Option(entries, nameof(UpscalerSettings.OpenLog),
                T("打开托管 Mod 日志", "Open managed mod log"),
                T("打开 Logs\\UpscalerTuner.log。",
                    "Opens Logs\\UpscalerTuner.log."));

            return entries;
        }

        public void Unload()
        {
        }

        private void Option(Dictionary<string, string> entries, string option, string label, string description)
        {
            entries[m_Settings.GetOptionLabelLocaleID(option)] = label;
            entries[m_Settings.GetOptionDescLocaleID(option)] = description;
        }

        private void EnumOption<T>(Dictionary<string, string> entries, T value, string label) where T : Enum
        {
            entries[m_Settings.GetEnumValueLocaleID(value)] = label;
        }

        private string T(string chinese, string english) => m_Chinese ? chinese : english;
    }
}
