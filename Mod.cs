using System;
using Colossal.IO.AssetDatabase;
using Colossal.Logging;
using Game;
using Game.Modding;
using Game.SceneFlow;
using HarmonyLib;
using UpscalerTuner.Diagnostics;
using UpscalerTuner.FrameGen;
using UpscalerTuner.Patches;
using UpscalerTuner.Settings;

namespace UpscalerTuner
{
    /// <summary>
    /// Cities: Skylines II 超分调优与帧生成 Mod（v2.0）：
    /// <list type="bullet">
    /// <item>HDRP Halton 抖动相位与幅度修复（DLSS 4.5 / FSR 4 / FSR 3 / XeSS 3 全覆盖）</item>
    /// <item>FSR 4 冗余 BiasColorMask 拷贝修复 + DX11 帧队列保护</item>
    /// <item>TND Auto-Reactive 旧帧纹理泄露修复 + 按超分器自动策略</item>
    /// <item>DLSS 4.5 NativeAA/UltraQuality 档位映射修复 + 预设热重载 + 双 DLL 冲突检测</item>
    /// <item>引擎级插帧（AMD 官方 FidelityFX SDK v2.4.0 FSR 3.1/4 FG + NVIDIA 官方 Streamline DLSS-G 2x/3x/4x + Reflex）</item>
    /// </list>
    /// </summary>
    public sealed class Mod : IMod
    {
        public const string Name = "UpscalerTuner";

        public const string HarmonyId = "UpscalerTuner.Harmony";

        private static ILog s_Log;

        public static ILog Log => s_Log ?? (s_Log = LogManager.GetLogger(Name).SetShowsErrorsInUI(false));

        internal static UpscalerSettings Options { get; private set; }

        internal static int AppliedPatchCount { get; private set; }

        internal static int TotalPatchCount => 7;

        private Harmony m_Harmony;

        public void OnLoad(UpdateSystem updateSystem)
        {
            Log.Info("Loading UpscalerTuner v2.4.17...");
            try
            {
                EnvironmentProbe.ProbeOnce();
                LogEnvironmentSummary();
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "EnvironmentProbe failed during OnLoad");
            }

            try
            {
                FrameGenBridgeInstaller.Initialize(this);
                FrameGenBridgeInstaller.CleanupOldFiles();
                FrameGenNative.TryBind();
                var bridgeState = FrameGenBridgeInstaller.RefreshState();
                Log.Info(
                    $"FrameGenBridgeInstaller: state={bridgeState}, modDir=\"{FrameGenBridgeInstaller.ModDirectory}\", " +
                    $"payloadDir=\"{FrameGenBridgeInstaller.PayloadDirectory}\", gameDir=\"{FrameGenBridgeInstaller.GameDirectory}\"" +
                    (string.IsNullOrEmpty(FrameGenBridgeInstaller.UnavailableReason) ? string.Empty : $", reason=\"{FrameGenBridgeInstaller.UnavailableReason}\""));
                LocalLegacyCleaner.Refresh();
                if (LocalLegacyCleaner.HasAnyCleanableTarget)
                {
                    Log.Info(
                        $"LocalLegacyCleaner: conflict={LocalLegacyCleaner.HasShadowingConflict}, local={LocalLegacyCleaner.LocalCopyCount}, " +
                        $"stalePmod={LocalLegacyCleaner.StalePmodCacheCount}, staleTemp={LocalLegacyCleaner.StaleTempFileCount}, " +
                        $"activePmod={LocalLegacyCleaner.HasActiveParadoxModsCopy}, diskPmod={LocalLegacyCleaner.HasParadoxModsCopy}, " +
                        $"playset=\"{LocalLegacyCleaner.ActivePlaysetName}\", runningLocal={LocalLegacyCleaner.IsRunningFromLocalCopy}, ver=\"{LocalLegacyCleaner.DetectedLocalVersion}\"");
                }
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "FrameGen bridge probe failed during OnLoad; continuing with upscaler tuning");
            }

            LoadOptions();
            ApplyPatches();

            try
            {
                Options?.PushFrameGenConfig(saveToIni: false);
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "Initial PushFrameGenConfig failed during OnLoad");
            }
        }

        public void OnDispose()
        {
            try
            {
                FrameGenCaptureHost.Destroy();
                FrameGenUiBlitPatch.Cleanup();
                FrameGenNative.PumpDeferredPacketFrees(waitBriefly: true);
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "Error cleaning up FrameGen capture resources");
            }

            try
            {
                UpscalerRuntimePatch.RestoreAllOnDispose();
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "Error while restoring runtime state on dispose");
            }

            try
            {
                Options?.UnregisterInOptionsUI();
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "Error while unregistering options UI");
            }

            try
            {
                m_Harmony?.UnpatchAll(HarmonyId);
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "Error while unpatching Harmony");
            }

            m_Harmony = null;
            AppliedPatchCount = 0;
            Log.Info("UpscalerTuner disposed");
        }

        private void LoadOptions()
        {
            try
            {
                var defaults = new UpscalerSettings(this);
                Options = new UpscalerSettings(this);
                AssetDatabase.global.LoadSettings(Name, Options, defaults);

                var localization = GameManager.instance?.localizationManager;
                if (localization != null)
                {
                    var enSource = new UpscalerLocale(Options, chinese: false);
                    var zhSource = new UpscalerLocale(Options, chinese: true);
                    var registered = new System.Collections.Generic.HashSet<string>(StringComparer.OrdinalIgnoreCase);

                    // 原生内置中英文词条（不依赖 I18n Everywhere）：中文语言注册中文源，英文及其他全部支持语言自动注册英文源
                    string[] supportedLocales = localization.GetSupportedLocales();
                    if (supportedLocales != null)
                    {
                        foreach (string localeId in supportedLocales)
                        {
                            if (string.IsNullOrEmpty(localeId) || !registered.Add(localeId))
                                continue;
                            bool isZh = localeId.StartsWith("zh", StringComparison.OrdinalIgnoreCase);
                            localization.AddSource(localeId, isZh ? zhSource : enSource);
                        }
                    }

                    if (registered.Add("en-US")) localization.AddSource("en-US", enSource);
                    if (registered.Add("zh-HANS")) localization.AddSource("zh-HANS", zhSource);
                    if (registered.Add("zh-HANT")) localization.AddSource("zh-HANT", zhSource);
                }

                Options.RegisterInOptionsUI();
                Log.Info(
                    $"Options loaded: UpscalerOnly={Options.UpscalerOnlyMode}, Scale={Options.ScaleMode}({Options.CustomScalePercent:0}%), " +
                    $"JitterFix={Options.FixHdrpJitter}(amp={Options.JitterAmplitude:0.00}), " +
                    $"FG={Options.FgEnabled}/{Options.FgBackend}/HUD={Options.FgHudMode}/Pacing={Options.FgPacingMode}/Cap={Options.FgBaseFpsCapMode}, " +
                    $"DLSSG={Options.FgDlssgMode}/{Options.FgDlssgMultiplier}/Reflex={Options.FgReflexMode}");
            }
            catch (Exception ex)
            {
                Log.Warn(ex, "Failed to load UpscalerTuner options; continuing with built-in defaults");
            }
        }

        private void ApplyPatches()
        {
            m_Harmony = new Harmony(HarmonyId);
            int applied = 0;

            applied += TryPatch("HDRPJitterPatch", () => HDRPJitterPatch.Apply(m_Harmony));
            applied += TryPatch("FSR4DuplicateCopyPatch", () => FSR4DuplicateCopyPatch.Apply(m_Harmony));
            applied += TryPatch("AutoReactiveLeakPatch", () => AutoReactiveLeakPatch.Apply(m_Harmony));
            applied += TryPatch("DLSS4PresetPatch", () => DLSS4PresetPatch.Apply(m_Harmony));
            applied += TryPatch("UpscalerRuntimePatch", () => UpscalerRuntimePatch.Apply(m_Harmony));
            applied += TryPatch("FrameGenUiBlitPatch", () => FrameGenUiBlitPatch.Apply(m_Harmony));
            applied += TryPatch("VtMipBiasPatch", () => VtMipBiasPatch.Apply(m_Harmony));

            AppliedPatchCount = applied;
            Log.Info($"UpscalerTuner initialized: {applied}/{TotalPatchCount} patch groups active");
        }

        private static int TryPatch(string name, Func<bool> apply)
        {
            try
            {
                return apply() ? 1 : 0;
            }
            catch (Exception ex)
            {
                Log.Warn(ex, $"{name} failed to apply");
                return 0;
            }
        }

        private static void LogEnvironmentSummary()
        {
            Log.Info($"Environment: GPU=\"{EnvironmentProbe.GpuName}\" (vendor=0x{EnvironmentProbe.GpuVendorId:X4}), API={EnvironmentProbe.FormatApiShort()}");

            if (!string.IsNullOrEmpty(EnvironmentProbe.RootDlssVersion) || !string.IsNullOrEmpty(EnvironmentProbe.PluginDlssVersion))
            {
                Log.Info($"nvngx_dlss.dll: root={EnvironmentProbe.RootDlssVersion ?? "absent"}, plugin={EnvironmentProbe.PluginDlssVersion ?? "absent"}");
                if (EnvironmentProbe.HasDlssDualDllConflict)
                {
                    Log.Warn(
                        $"DLSS dual-DLL shadowing detected! Game root nvngx_dlss.dll ({EnvironmentProbe.RootDlssVersion}) " +
                        $"is older than Cities2_Data/Plugins/x86_64/nvngx_dlss.dll ({EnvironmentProbe.PluginDlssVersion}).");
                }
            }
        }
    }
}
