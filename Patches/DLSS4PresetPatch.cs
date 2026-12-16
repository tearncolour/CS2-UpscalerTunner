using System;
using System.Collections.Generic;
using System.Reflection;
using HarmonyLib;
using TND.Upscaling.DLSS4;
using TND.Upscaling.Framework;
using UnityEngine;
using UnityEngine.Rendering;
using UpscalerTuner.Settings;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 修复并增强 TND.Upscaling.DLSS4 生命周期与初始化：
    /// <list type="bullet">
    /// <item>按<strong>真实生效的超分档位</strong>（<see cref="UpscalerQuality"/>）精确映射 NGX <c>PerfQuality</c>：
    /// 彻底修复 HDRP 首帧以全分辨率 <c>maxRenderSize == upscaleSize</c>（如 2880x1800）建上下文时，
    /// 误把 Quality/Balanced/Performance 错配成 <c>NativeAA (DLAA)</c> 导致进图黑屏、Preset L 暴降帧与切预设炸红黄白 Bloom 的严重缺陷。</item>
    /// <item>支持按缩放档位智能分配 DLSS 4.5 预设（避免将 3x 专用的重型 Preset L 误套用到质量/平衡档）。</item>
    /// <item>修复 TND <c>DLSS4UnityPlugin.DestroyFeature</c> 在主线程立刻 <c>FreeHGlobal</c> 引发的渲染线程 Use-After-Free 竞争，
    /// 延迟 8 帧安全释放，并在每次重建后强制首 2 帧 <c>reset = 1</c> + <c>preExposure</c> NaN 保护。</item>
    /// </list>
    /// </summary>
    internal static class DLSS4PresetPatch
    {
        private const int kDeferredDisposeFrames = 8;

        private struct DeferredContext
        {
            public DLSS4UnityPlugin.DLSS4Context Context;
            public int ReleaseFrame;
        }

        private static readonly List<DeferredContext> s_DeferredDisposals = new List<DeferredContext>(8);

        private static FieldInfo s_BaseEventIdField;

        private static Func<IntPtr> s_GetRenderEventCallback;

        private static int s_PostCreateResetFrames;

        private static bool s_MismatchWarned;

        internal static Func<bool> FixQualityMappingEnabled = () => Mod.Options?.FixDlssQualityMapping ?? true;

        internal static Func<DLSS4UnityPlugin.RenderPreset> SelectedPreset = null;

        internal static Func<DlssPresetChoice> SelectedPresetChoice = () => Mod.Options?.DlssPreset ?? DlssPresetChoice.Smart45Balanced;

        internal static Func<UpscalerQuality> EffectiveQualityProvider = () => UpscalerRuntimePatch.GetEffectiveTargetQuality();

        internal static Func<float> CustomScaleProvider = () => Mod.Options?.CustomScalePercent ?? 75f;

        internal static Func<bool> DiagnosticsEnabled = () => Mod.Options?.DiagnosticLogging ?? false;

        public static bool Applied { get; private set; }

        public static bool SafeDestroyApplied { get; private set; }

        public static bool SafeExecuteApplied { get; private set; }

        public static DLSS4UnityPlugin.PerfQuality LastAppliedQuality { get; private set; }

        public static DLSS4UnityPlugin.RenderPreset LastAppliedPreset { get; private set; }

        public static DlssPresetChoice LastAppliedChoice { get; private set; }

        public static uint LastOutputWidth { get; private set; }

        public static uint LastOutputHeight { get; private set; }

        public static uint LastExecutedSubRectWidth { get; private set; }

        public static uint LastExecutedSubRectHeight { get; private set; }

        public static int FeatureInitCount { get; private set; }

        public static int DeferredDisposalPendingCount => s_DeferredDisposals.Count;

        internal static bool NeedsQualityRecoveryRestart { get; set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            SafeDestroyApplied = false;
            SafeExecuteApplied = false;
            s_PostCreateResetFrames = 0;
            s_MismatchWarned = false;
            NeedsQualityRecoveryRestart = false;

            var createTarget = AccessTools.Method(typeof(DLSS4UnityPlugin), nameof(DLSS4UnityPlugin.CreateFeature));
            if (createTarget == null)
            {
                PatchLog.Warn("DLSS4UnityPlugin.CreateFeature not found; DLSS 4.5 preset & quality mapping patch skipped");
                return false;
            }

            harmony.Patch(createTarget, prefix: new HarmonyMethod(typeof(DLSS4PresetPatch), nameof(CreateFeaturePrefix)));
            Applied = true;

            // Hook ExecuteFeature：重建后首 2 帧强制 reset=1 + preExposure NaN/极值保护 + NativeAA 子矩形防错配守卫
            var execTarget = AccessTools.Method(typeof(DLSS4UnityPlugin), nameof(DLSS4UnityPlugin.ExecuteFeature));
            if (execTarget != null)
            {
                harmony.Patch(execTarget, prefix: new HarmonyMethod(typeof(DLSS4PresetPatch), nameof(ExecuteFeaturePrefix)));
                SafeExecuteApplied = true;
            }

            // Hook DestroyFeature：推迟 8 帧再调用 dlssContext.Dispose()，彻底消除主线程 FreeHGlobal 与渲染线程的 Use-After-Free 竞争
            var destroyTarget = AccessTools.Method(typeof(DLSS4UnityPlugin), nameof(DLSS4UnityPlugin.DestroyFeature));
            s_BaseEventIdField = AccessTools.Field(typeof(DLSS4UnityPlugin), "s_baseEventId");
            var getCallbackMethod = AccessTools.Method(typeof(DLSS4UnityPlugin), "GetRenderEventCallback", Type.EmptyTypes);
            if (destroyTarget != null && s_BaseEventIdField != null && getCallbackMethod != null)
            {
                try
                {
                    s_GetRenderEventCallback = (Func<IntPtr>)Delegate.CreateDelegate(typeof(Func<IntPtr>), getCallbackMethod);
                    harmony.Patch(destroyTarget, prefix: new HarmonyMethod(typeof(DLSS4PresetPatch), nameof(DestroyFeaturePrefix)));
                    SafeDestroyApplied = true;
                }
                catch (Exception ex)
                {
                    PatchLog.Warn(ex, "DLSS4PresetPatch: failed to bind DestroyFeature deferred-dispose hook");
                }
            }

            PatchLog.Info($"DLSS4PresetPatch: patched CreateFeature (safeExecute={SafeExecuteApplied}, safeDestroy={SafeDestroyApplied})");
            return true;
        }

        internal static void PumpDeferredDisposals(bool forceAll = false)
        {
            if (s_DeferredDisposals.Count == 0)
                return;

            int nowFrame = forceAll ? int.MaxValue : Time.frameCount;
            for (int i = s_DeferredDisposals.Count - 1; i >= 0; i--)
            {
                if (forceAll || nowFrame >= s_DeferredDisposals[i].ReleaseFrame)
                {
                    try
                    {
                        s_DeferredDisposals[i].Context?.Dispose();
                    }
                    catch
                    {
                    }
                    s_DeferredDisposals.RemoveAt(i);
                }
            }
        }

        internal static void QueueDeferredDisposalForTest(DLSS4UnityPlugin.DLSS4Context ctx, int currentFrame)
        {
            if (ctx != null)
            {
                s_DeferredDisposals.Add(new DeferredContext
                {
                    Context = ctx,
                    ReleaseFrame = currentFrame + kDeferredDisposeFrames,
                });
            }
        }

        internal static void CreateFeaturePrefix(
            CommandBuffer cmd,
            ref DLSS4UnityPlugin.InitializationData initData,
            ref DLSS4UnityPlugin.RenderPresets renderPresets)
        {
            try
            {
                var origQuality = initData.quality;
                if (FixQualityMappingEnabled() && initData.outputHeight > 0)
                {
                    var realQuality = EffectiveQualityProvider != null ? EffectiveQualityProvider() : UpscalerQuality.Off;
                    float customPct = CustomScaleProvider != null ? CustomScaleProvider() : 75f;
                    initData.quality = ComputeMappedQuality(
                        realQuality,
                        customPct,
                        initData.inputHeight,
                        initData.outputHeight,
                        initData.quality);
                }

                if (SelectedPreset != null)
                {
                    var preset = SelectedPreset();
                    if (preset != DLSS4UnityPlugin.RenderPreset.Default)
                        ApplyPresetToAll(ref renderPresets, preset);
                    LastAppliedPreset = preset;
                    LastAppliedChoice = DlssPresetChoice.Default;
                }
                else
                {
                    var choice = SelectedPresetChoice();
                    if (choice != DlssPresetChoice.Default)
                        ApplyPresetChoice(ref renderPresets, choice);
                    LastAppliedChoice = choice;
                    LastAppliedPreset = GetEffectivePresetForQuality(in renderPresets, initData.quality);
                }

                LastAppliedQuality = initData.quality;
                LastOutputWidth = initData.outputWidth;
                LastOutputHeight = initData.outputHeight;
                FeatureInitCount++;
                // 每次新建/热重启 DLSS 特征后强制前 2 帧重置时序与自动曝光历史，防止切预设/档位残留 NaN 引发 Bloom 爆炸
                s_PostCreateResetFrames = 2;
                s_MismatchWarned = false;
                NeedsQualityRecoveryRestart = false;

                if (DiagnosticsEnabled() || origQuality != initData.quality || LastAppliedPreset != DLSS4UnityPlugin.RenderPreset.Default)
                {
                    PatchLog.Info(
                        $"DLSS4 CreateFeature: {initData.inputWidth}x{initData.inputHeight} -> {initData.outputWidth}x{initData.outputHeight}, " +
                        $"quality {origQuality} -> {initData.quality}, presetChoice={LastAppliedChoice} (effective={LastAppliedPreset})");
                }
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "DLSS4PresetPatch.CreateFeaturePrefix failed");
            }
        }

        internal static void ExecuteFeaturePrefix(
            CommandBuffer cmd,
            DLSS4UnityPlugin.DLSS4Context dlssContext,
            ref DLSS4UnityPlugin.ExecutionData execData,
            in DLSS4UnityPlugin.TextureTable textures)
        {
            SanitizeExecutionData(ref execData);
        }

        internal static void SanitizeExecutionData(ref DLSS4UnityPlugin.ExecutionData execData)
        {
            if (s_PostCreateResetFrames > 0)
            {
                execData.reset = 1;
                s_PostCreateResetFrames--;
            }

            if (float.IsNaN(execData.preExposure)
                || float.IsInfinity(execData.preExposure)
                || execData.preExposure <= 0.01f
                || execData.preExposure > 100f)
            {
                execData.preExposure = 1.0f;
            }

            LastExecutedSubRectWidth = execData.subRectWidth;
            LastExecutedSubRectHeight = execData.subRectHeight;

            // 运行时最后一道防线：绝不允许 NativeAA (DLAA 1:1) 特征在低分辨率子矩形（如 1920x1200 -> 2880x1800）上持续执行
            if (LastAppliedQuality == DLSS4UnityPlugin.PerfQuality.NativeAA
                && LastOutputWidth > 0
                && LastOutputHeight > 0
                && execData.subRectWidth > 0
                && execData.subRectHeight > 0
                && (execData.subRectWidth + 4 < LastOutputWidth || execData.subRectHeight + 4 < LastOutputHeight))
            {
                NeedsQualityRecoveryRestart = true;
                if (!s_MismatchWarned)
                {
                    s_MismatchWarned = true;
                    PatchLog.Warn(
                        $"DLSS4 safety guard: NativeAA context received sub-native subRect {execData.subRectWidth}x{execData.subRectHeight} " +
                        $"for output {LastOutputWidth}x{LastOutputHeight}; scheduling clean quality rebuild");
                }
            }
        }

        internal static bool DestroyFeaturePrefix(CommandBuffer cmd, DLSS4UnityPlugin.DLSS4Context dlssContext)
        {
            if (cmd == null || dlssContext == null || s_BaseEventIdField == null || s_GetRenderEventCallback == null)
                return true;

            try
            {
                if (!DLSS4UnityPlugin.IsInitialized)
                    return true;

                uint featureSlot = dlssContext.featureSlot;
                if (featureSlot == uint.MaxValue)
                    return true;

                int baseEventId = (int)s_BaseEventIdField.GetValue(null);
                IntPtr cb = s_GetRenderEventCallback();
                if (baseEventId < 0 || cb == IntPtr.Zero)
                    return true;

                // 仅向渲染线程排队 DestroyFeature，不立刻 FreeHGlobal，推迟 8 帧释放以保护在飞的渲染线程 execData 指针
                cmd.IssuePluginEventAndData(cb, baseEventId, (IntPtr)featureSlot);
                s_DeferredDisposals.Add(new DeferredContext
                {
                    Context = dlssContext,
                    ReleaseFrame = Time.frameCount + kDeferredDisposeFrames,
                });
                return false;
            }
            catch
            {
                return true;
            }
        }

        /// <summary>
        /// 兼容旧签名（供测试与无控制器上下文调用）：绝不因为 <c>maxRenderSize == upscaleSize</c> 盲目强升为 <c>NativeAA</c>。
        /// </summary>
        internal static DLSS4UnityPlugin.PerfQuality ComputeMappedQuality(
            uint inputHeight,
            uint outputHeight,
            DLSS4UnityPlugin.PerfQuality fallback)
        {
            return ComputeMappedQuality(UpscalerQuality.Off, 75f, inputHeight, outputHeight, fallback);
        }

        /// <summary>
        /// 依据玩家真实选择的超分档位（<paramref name="realQuality"/>）映射 NGX <see cref="DLSS4UnityPlugin.PerfQuality"/>：
        /// 只有当玩家明确选择了 <c>NativeAA</c>（或自定义比例 &gt;= 99%）时才使用 <c>PerfQuality.NativeAA</c>，
        /// 彻底杜绝 HDRP 首帧以全分辨率 <c>maxRenderSize</c> 建上下文时把 Quality/Balanced 误判为 DLAA。
        /// </summary>
        internal static DLSS4UnityPlugin.PerfQuality ComputeMappedQuality(
            UpscalerQuality realQuality,
            float customScalePercent,
            uint inputHeight,
            uint outputHeight,
            DLSS4UnityPlugin.PerfQuality fallback)
        {
            switch (realQuality)
            {
                case UpscalerQuality.NativeAA:
                    return DLSS4UnityPlugin.PerfQuality.NativeAA;
                case UpscalerQuality.UltraQuality:
                    return DLSS4UnityPlugin.PerfQuality.UltraQuality;
                case UpscalerQuality.Quality:
                    return DLSS4UnityPlugin.PerfQuality.MaximumQuality;
                case UpscalerQuality.Balanced:
                    return DLSS4UnityPlugin.PerfQuality.Balanced;
                case UpscalerQuality.Performance:
                    return DLSS4UnityPlugin.PerfQuality.MaximumPerformance;
                case UpscalerQuality.UltraPerformance:
                    return DLSS4UnityPlugin.PerfQuality.UltraPerformance;
                case UpscalerQuality.Custom:
                    return MapScaleRatioToPerfQuality(customScalePercent * 0.01f, allowNativeAA: true, fallback);
                case UpscalerQuality.Off:
                default:
                    // 未能获取到真实档位时，仅修正 UltraQuality (80%~98%)，绝不把 maxRenderSize==outputSize (1.0) 盲猜为 NativeAA！
                    if (outputHeight == 0)
                        return fallback;
                    float ratio = (float)inputHeight / (float)outputHeight;
                    return MapScaleRatioToPerfQuality(ratio, allowNativeAA: false, fallback);
            }
        }

        private static DLSS4UnityPlugin.PerfQuality MapScaleRatioToPerfQuality(
            float ratio,
            bool allowNativeAA,
            DLSS4UnityPlugin.PerfQuality fallback)
        {
            if (allowNativeAA && ratio >= 0.99f)
                return DLSS4UnityPlugin.PerfQuality.NativeAA;
            if (ratio >= 0.80f && ratio < 0.99f)
                return DLSS4UnityPlugin.PerfQuality.UltraQuality;
            if (ratio >= 0.66f)
                return DLSS4UnityPlugin.PerfQuality.MaximumQuality;
            if (ratio >= 0.58f)
                return DLSS4UnityPlugin.PerfQuality.Balanced;
            if (ratio >= 0.49f)
                return DLSS4UnityPlugin.PerfQuality.MaximumPerformance;
            if (ratio > 0.05f)
                return DLSS4UnityPlugin.PerfQuality.UltraPerformance;
            return fallback;
        }

        internal static void ApplyPresetChoice(ref DLSS4UnityPlugin.RenderPresets presets, DlssPresetChoice choice)
        {
            switch (choice)
            {
                case DlssPresetChoice.Smart45Balanced:
                    // 高渲染比例用高速 1 代 Transformer K，平衡/性能用 2 代 M，仅 3x 超高性能用重型 L（不降帧且画质优）
                    presets.dlaa             = DLSS4UnityPlugin.RenderPreset.PresetK;
                    presets.ultraQuality     = DLSS4UnityPlugin.RenderPreset.PresetK;
                    presets.quality          = DLSS4UnityPlugin.RenderPreset.PresetK;
                    presets.balanced         = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.performance      = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.ultraPerformance = DLSS4UnityPlugin.RenderPreset.PresetL;
                    break;

                case DlssPresetChoice.Smart45Quality:
                    // DLAA~性能全用 2 代 Transformer M，仅 3x 超高性能用 L（绝不把 3x 重型 L 套在高质量档上！）
                    presets.dlaa             = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.ultraQuality     = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.quality          = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.balanced         = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.performance      = DLSS4UnityPlugin.RenderPreset.PresetM;
                    presets.ultraPerformance = DLSS4UnityPlugin.RenderPreset.PresetL;
                    break;

                case DlssPresetChoice.PresetK:
                    ApplyPresetToAll(ref presets, DLSS4UnityPlugin.RenderPreset.PresetK);
                    break;
                case DlssPresetChoice.PresetM:
                    ApplyPresetToAll(ref presets, DLSS4UnityPlugin.RenderPreset.PresetM);
                    break;
                case DlssPresetChoice.PresetL:
                    ApplyPresetToAll(ref presets, DLSS4UnityPlugin.RenderPreset.PresetL);
                    break;
                case DlssPresetChoice.PresetJ:
                    ApplyPresetToAll(ref presets, DLSS4UnityPlugin.RenderPreset.PresetJ);
                    break;
                case DlssPresetChoice.PresetF:
                    ApplyPresetToAll(ref presets, DLSS4UnityPlugin.RenderPreset.PresetF);
                    break;
                case DlssPresetChoice.Default:
                default:
                    presets = default;
                    break;
            }
        }

        internal static void ApplyPresetToAll(ref DLSS4UnityPlugin.RenderPresets presets, DLSS4UnityPlugin.RenderPreset preset)
        {
            presets.dlaa = preset;
            presets.ultraQuality = preset;
            presets.quality = preset;
            presets.balanced = preset;
            presets.performance = preset;
            presets.ultraPerformance = preset;
        }

        private static DLSS4UnityPlugin.RenderPreset GetEffectivePresetForQuality(
            in DLSS4UnityPlugin.RenderPresets p,
            DLSS4UnityPlugin.PerfQuality q)
        {
            switch (q)
            {
                case DLSS4UnityPlugin.PerfQuality.NativeAA:           return p.dlaa;
                case DLSS4UnityPlugin.PerfQuality.UltraQuality:       return p.ultraQuality;
                case DLSS4UnityPlugin.PerfQuality.MaximumQuality:     return p.quality;
                case DLSS4UnityPlugin.PerfQuality.Balanced:           return p.balanced;
                case DLSS4UnityPlugin.PerfQuality.MaximumPerformance: return p.performance;
                case DLSS4UnityPlugin.PerfQuality.UltraPerformance:   return p.ultraPerformance;
                default:                                              return p.quality;
            }
        }
    }
}
