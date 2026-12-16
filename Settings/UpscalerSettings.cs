using System;
using System.IO;
using Colossal.IO.AssetDatabase;
using Colossal.Json;
using Colossal.PSI.Environment;
using Game.Modding;
using Game.SceneFlow;
using Game.Settings;
using Game.UI;
using Game.UI.Localization;
using TND.Upscaling.DLSS4;
using TND.Upscaling.Framework;
using UnityEngine;
using UpscalerTuner.Diagnostics;
using UpscalerTuner.FrameGen;
using UpscalerTuner.Patches;

namespace UpscalerTuner.Settings
{
    public enum ScaleOverrideMode
    {
        FollowGame = 0,
        NativeAA = 1,
        CustomScale = 2,
    }

    public enum AutoReactiveMode
    {
        AutoByUpscaler = 0,
        FollowGame = 1,
        ForceOn = 2,
        ForceOff = 3,
    }

    public enum DlssPresetChoice
    {
        Default = 0,
        PresetK = 1,
        PresetM = 2,
        PresetL = 3,
        PresetJ = 4,
        PresetF = 5,
        Smart45Balanced = 6,
        Smart45Quality = 7,
    }

    public enum FgBackendChoice
    {
        Auto = 0,
        FsrFrameGen = 1,
        DlssFrameGen = 2,
        Off = 3,
    }

    public enum FgHudSeparationChoice
    {
        HudlessDiff = 0,
        ExplicitUiTexture = 1,
        None = 2,
    }

    public enum FgMultiplierChoice
    {
        X2 = 0,
        X3 = 1,
        X4 = 2,
    }

    public enum FgReflexChoice
    {
        Off = 0,
        LowLatency = 1,
        LowLatencyBoost = 2,
    }

    public enum FgDebugOverlayChoice
    {
        Off = 0,
        TearLines = 1,
        PacingLines = 2,
        ResetIndicators = 3,
        FullDebugView = 4,
    }

    public enum FgPacingChoice
    {
        Cs2AntiStall = 0,
        Balanced = 1,
        LowVariance = 2,
        AmdDefaultSpin = 3,
        FollowCap = 4,
    }

    public enum FgBaseFpsCapChoice
    {
        Off = 0,
        AutoVrr = 1,
        Manual = 2,
    }

    public enum FgDlssgModeChoice
    {
        Fixed = 0,
        Auto = 1,
        DynamicVrr = 2,
    }

    /// <summary>
    /// 游戏「选项 → 超分调优」设置页面（v2.0 含帧生成/插帧标签页）。
    /// </summary>
    [FileLocation("ModsSettings/" + Mod.Name + "/" + Mod.Name)]
    [SettingsUITabOrder(kGeneralTab, kFrameGenTab, kVendorTab)]
    [SettingsUIGroupOrder(
        kStatusGroup, kScaleGroup, kJitterGroup, kPostGroup,
        kFgStatusGroup, kFgDeployGroup, kFgControlGroup, kFgAdvancedGroup,
        kFsr4Group, kDlssGroup, kMaintenanceGroup)]
    [SettingsUIShowGroupName(
        kStatusGroup, kScaleGroup, kJitterGroup, kPostGroup,
        kFgStatusGroup, kFgDeployGroup, kFgControlGroup, kFgAdvancedGroup,
        kFsr4Group, kDlssGroup, kMaintenanceGroup)]
    public class UpscalerSettings : ModSetting
    {
        public const string kGeneralTab = "General";

        public const string kFrameGenTab = "FrameGen";

        public const string kVendorTab = "Vendor";

        public const string kStatusGroup = "Status";

        public const string kScaleGroup = "Scale";

        public const string kJitterGroup = "Jitter";

        public const string kPostGroup = "Post";

        public const string kFgStatusGroup = "FgStatus";

        public const string kFgDeployGroup = "FgDeploy";

        public const string kFgControlGroup = "FgControl";

        public const string kFgAdvancedGroup = "FgAdvanced";

        public const string kFsr4Group = "FSR4";

        public const string kDlssGroup = "DLSS";

        public const string kMaintenanceGroup = "Maintenance";

        internal int ConfigVersion { get; private set; }

        public UpscalerSettings(IMod mod) : base(mod)
        {
            SetDefaults();
        }

        // ==================== 标签 1：通用调优 ====================

        [Exclude]
        [SettingsUISection(kGeneralTab, kStatusGroup)]
        public string ActiveStatus => BuildActiveStatusText();

        [Exclude]
        [SettingsUIMultilineText]
        [SettingsUIDisplayName(typeof(UpscalerSettings), nameof(GetEnvironmentNoticeDisplayName))]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideEnvironmentNotice))]
        [SettingsUISection(kGeneralTab, kStatusGroup)]
        public string EnvironmentNotice => BuildEnvironmentNoticeText();

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideFixDlssShadowing))]
        [SettingsUISection(kGeneralTab, kStatusGroup)]
        public bool FixDlssShadowingAndRestart
        {
            set => ExecuteFixDlssAndRestart();
        }

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideCleanLocalLegacyConflict))]
        [SettingsUISection(kGeneralTab, kStatusGroup)]
        public bool CleanLocalLegacyConflictAndRestart
        {
            set => ExecuteCleanLocalLegacyAndRestart(includeSoleLocalCopy: false);
        }

        [SettingsUISection(kGeneralTab, kStatusGroup)]
        public bool UpscalerOnlyMode { get; set; }

        [SettingsUISection(kGeneralTab, kScaleGroup)]
        public ScaleOverrideMode ScaleMode { get; set; }

        [SettingsUISlider(min = 50f, max = 100f, step = 1f, unit = Unit.kPercentage)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsNotCustomScale))]
        [SettingsUISection(kGeneralTab, kScaleGroup)]
        public float CustomScalePercent { get; set; }

        [SettingsUISection(kGeneralTab, kJitterGroup)]
        public bool FixHdrpJitter { get; set; }

        [SettingsUISlider(min = 0.5f, max = 1.0f, step = 0.05f, unit = Unit.kFloatTwoFractions)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsJitterFixOff))]
        [SettingsUISection(kGeneralTab, kJitterGroup)]
        public float JitterAmplitude { get; set; }

        [SettingsUISlider(min = -1.0f, max = 0.5f, step = 0.05f, unit = Unit.kFloatTwoFractions)]
        [SettingsUISection(kGeneralTab, kJitterGroup)]
        public float MipBiasOffset { get; set; }

        [SettingsUISection(kGeneralTab, kJitterGroup)]
        public bool LinkVtMipBias { get; set; }

        [SettingsUISection(kGeneralTab, kJitterGroup)]
        public bool ResetHistoryOnCameraCut { get; set; }

        [SettingsUISlider(min = 20f, max = 300f, step = 10f, unit = Unit.kLength)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsCameraCutOff))]
        [SettingsUISection(kGeneralTab, kJitterGroup)]
        public float CameraCutDistance { get; set; }

        [SettingsUISection(kGeneralTab, kPostGroup)]
        public bool OverrideSharpening { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsSharpenOverrideOff))]
        [SettingsUISection(kGeneralTab, kPostGroup)]
        public bool EnableSharpening { get; set; }

        [SettingsUISlider(min = 0.0f, max = 1.0f, step = 0.05f, unit = Unit.kFloatTwoFractions)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsSharpnessDisabled))]
        [SettingsUISection(kGeneralTab, kPostGroup)]
        public float Sharpness { get; set; }

        [SettingsUISection(kGeneralTab, kPostGroup)]
        public AutoReactiveMode AutoReactive { get; set; }

        [SettingsUIAdvanced]
        [SettingsUISlider(min = 0.0f, max = 1.0f, step = 0.05f, unit = Unit.kFloatTwoFractions)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsReactiveParamsDisabled))]
        [SettingsUISection(kGeneralTab, kPostGroup)]
        public float ReactiveScale { get; set; }

        [SettingsUIAdvanced]
        [SettingsUISlider(min = 0.0f, max = 0.5f, step = 0.01f, unit = Unit.kFloatTwoFractions)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsReactiveParamsDisabled))]
        [SettingsUISection(kGeneralTab, kPostGroup)]
        public float ReactiveCutoff { get; set; }

        [SettingsUIAdvanced]
        [SettingsUISlider(min = 0.0f, max = 1.0f, step = 0.05f, unit = Unit.kFloatTwoFractions)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsReactiveParamsDisabled))]
        [SettingsUISection(kGeneralTab, kPostGroup)]
        public float ReactiveBinaryValue { get; set; }

        // ==================== 标签 2：帧生成 / 插帧 ====================

        [Exclude]
        [SettingsUISection(kFrameGenTab, kFgStatusGroup)]
        public string FgActiveStatus => BuildFgStatusText();

        [Exclude]
        [SettingsUISection(kFrameGenTab, kFgStatusGroup)]
        public string FgInstallStatus => BuildFgInstallStatusText();

        [Exclude]
        [SettingsUIMultilineText]
        [SettingsUIDisplayName(typeof(UpscalerSettings), nameof(GetFgNoticeDisplayName))]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideFgNotice))]
        [SettingsUISection(kFrameGenTab, kFgStatusGroup)]
        public string FgNotice => BuildFgNoticeText();

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideInstallFgBridge))]
        [SettingsUISection(kFrameGenTab, kFgDeployGroup)]
        public bool InstallFgBridgeAndRestart
        {
            set => ExecuteInstallOrUpdateAndRestart();
        }

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideUpdateFgBridge))]
        [SettingsUISection(kFrameGenTab, kFgDeployGroup)]
        public bool UpdateFgBridgeAndRestart
        {
            set => ExecuteInstallOrUpdateAndRestart();
        }

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideUninstallFgBridge))]
        [SettingsUISection(kFrameGenTab, kFgDeployGroup)]
        public bool UninstallFgBridgeAndRestart
        {
            set => ExecuteUninstallAndRestart();
        }

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideRestartGameNow))]
        [SettingsUISection(kFrameGenTab, kFgDeployGroup)]
        public bool RestartGameNow
        {
            set
            {
                ApplyAndSave();
                GameRestarter.Restart();
            }
        }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFgUnavailable))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public bool FgEnabled { get; set; }

        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public bool ShowWarmupProgress { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFgBackendDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgBackendChoice FgBackend { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFgControlsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgHudSeparationChoice FgHudMode { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFsrFgOptionsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgPacingChoice FgPacingMode { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFgControlsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgBaseFpsCapChoice FgBaseFpsCapMode { get; set; }

        [SettingsUISlider(min = 30f, max = 180f, step = 1f, unit = Unit.kInteger)]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsManualBaseFpsCapDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public int FgManualBaseFpsCap { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsDlssgOptionsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgDlssgModeChoice FgDlssgMode { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsDlssgOptionsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgMultiplierChoice FgDlssgMultiplier { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsDlssgOptionsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public FgReflexChoice FgReflexMode { get; set; }

        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFsrFgOptionsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgControlGroup)]
        public bool FgAllowAsyncCompute { get; set; }

        [SettingsUIAdvanced]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsExplicitUiDisabled))]
        [SettingsUISection(kFrameGenTab, kFgAdvancedGroup)]
        public bool FgUiPremulAlpha { get; set; }

        [SettingsUIAdvanced]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFgControlsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgAdvancedGroup)]
        public bool FgFlipMvY { get; set; }

        [SettingsUIAdvanced]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(IsFsrFgOptionsDisabled))]
        [SettingsUISection(kFrameGenTab, kFgAdvancedGroup)]
        public FgDebugOverlayChoice FgDebugOverlay { get; set; }

        [SettingsUIButton]
        [SettingsUISection(kFrameGenTab, kFgAdvancedGroup)]
        public bool OpenFgLog
        {
            set => OpenFgNativeLog();
        }

        // ==================== 标签 3：显卡专属与维护 ====================

        [SettingsUISection(kVendorTab, kFsr4Group)]
        public bool FixFsr4DuplicateCopy { get; set; }

        [SettingsUISection(kVendorTab, kFsr4Group)]
        public bool Fsr4LimitQueuedFrames { get; set; }

        [SettingsUISection(kVendorTab, kDlssGroup)]
        public bool FixDlssQualityMapping { get; set; }

        [SettingsUISection(kVendorTab, kDlssGroup)]
        public bool OptimizeDlss4Pipeline { get; set; }

        [SettingsUISection(kVendorTab, kDlssGroup)]
        public DlssPresetChoice DlssPreset { get; set; }

        [Exclude]
        [SettingsUISection(kVendorTab, kDlssGroup)]
        public string DlssDllStatus => BuildDlssDllStatusText();

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIHideByCondition(typeof(UpscalerSettings), nameof(HideRestoreDlssBackup))]
        [SettingsUISection(kVendorTab, kDlssGroup)]
        public bool RestoreDlssBackupAndRestart
        {
            set => ExecuteRestoreDlssAndRestart();
        }

        [Exclude]
        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public string DiagnosticsStatus => BuildDiagnosticsStatusText();

        [Exclude]
        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public string LocalLegacyStatus => BuildLocalLegacyStatusText();

        [SettingsUIButton]
        [SettingsUIConfirmation]
        [SettingsUIDisableByCondition(typeof(UpscalerSettings), nameof(DisableCleanLocalLegacy))]
        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public bool CleanLocalLegacyAndRestart
        {
            set => ExecuteCleanLocalLegacyAndRestart(includeSoleLocalCopy: true);
        }

        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public bool DiagnosticLogging { get; set; }

        [SettingsUIButton]
        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public bool ResetHistoryNow
        {
            set => UpscalerRuntimePatch.RequestHistoryReset();
        }

        [SettingsUIButton]
        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public bool ResetDefaults
        {
            set
            {
                SetDefaults();
                ApplyAndSave();
            }
        }

        [SettingsUIButton]
        [SettingsUISection(kVendorTab, kMaintenanceGroup)]
        public bool OpenLog
        {
            set => OpenPath(Path.Combine(EnvPath.kUserDataPath, "Logs", Mod.Name + ".log"));
        }

        // ==================== 生命周期与默认值 ====================

        public override void SetDefaults()
        {
            UpscalerOnlyMode = false;

            ScaleMode = ScaleOverrideMode.FollowGame;
            CustomScalePercent = 75f;

            FixHdrpJitter = true;
            JitterAmplitude = 1.0f;
            MipBiasOffset = 0.0f;
            LinkVtMipBias = true;
            ResetHistoryOnCameraCut = true;
            CameraCutDistance = 60f;

            OverrideSharpening = true;
            EnableSharpening = true;
            Sharpness = 0.25f;

            AutoReactive = AutoReactiveMode.AutoByUpscaler;
            ReactiveScale = 0.90f;
            ReactiveCutoff = 0.05f;
            ReactiveBinaryValue = 0.50f;

            FgEnabled = true;
            ShowWarmupProgress = true;
            FgBackend = FgBackendChoice.Auto;
            FgHudMode = FgHudSeparationChoice.HudlessDiff;
            FgPacingMode = FgPacingChoice.Cs2AntiStall;
            FgBaseFpsCapMode = FgBaseFpsCapChoice.Off;
            FgManualBaseFpsCap = 60;
            FgDlssgMode = FgDlssgModeChoice.Fixed;
            FgDlssgMultiplier = FgMultiplierChoice.X2;
            FgReflexMode = FgReflexChoice.LowLatency;
            FgAllowAsyncCompute = true;
            FgUiPremulAlpha = true;
            FgFlipMvY = false;
            FgDebugOverlay = FgDebugOverlayChoice.Off;

            FixFsr4DuplicateCopy = true;
            Fsr4LimitQueuedFrames = true;

            FixDlssQualityMapping = true;
            OptimizeDlss4Pipeline = true;
            DlssPreset = DlssPresetChoice.Smart45Balanced;

            DiagnosticLogging = false;
            ConfigVersion++;
        }

        public override void Apply()
        {
            base.Apply();
            ConfigVersion++;
            PushFrameGenConfig(saveToIni: true);
            UpscalerRuntimePatch.ApplyCurrentOptionsImmediately();
        }

        public void PushFrameGenConfig(bool saveToIni)
        {
            bool fgEffectivelyEnabled = FrameGenNative.IsLoaded
                && !UpscalerOnlyMode
                && FgEnabled
                && FgBackend != FgBackendChoice.Off;

            // 立即同步 C# 捕获 Pass 生命周期与 UI Blit 拦截快路径（仅使用超分/关闭插帧时零 RenderGraph 与零 P/Invoke 开销）
            FrameGenCaptureHost.SyncLifecycle(fgEffectivelyEnabled);
            FrameGenUiBlitPatch.SetExplicitUiMayBeActive(
                fgEffectivelyEnabled && FgHudMode == FgHudSeparationChoice.ExplicitUiTexture);

            if (!FrameGenNative.IsLoaded)
                return;

            int nativeBaseCap = FgBaseFpsCapMode == FgBaseFpsCapChoice.AutoVrr
                ? -1
                : (FgBaseFpsCapMode == FgBaseFpsCapChoice.Manual ? Mathf.Clamp(FgManualBaseFpsCap, 30, 180) : 0);

            var cfg = new FgRuntimeConfig
            {
                Enabled           = fgEffectivelyEnabled ? 1 : 0,
                PreferredBackend  = (int)(UpscalerOnlyMode ? FgBackendType.None : ToNativeBackend(FgBackend)),
                HudMode           = (int)ToNativeHudMode(FgHudMode),
                DlssgMultiplier   = FgDlssgMultiplier == FgMultiplierChoice.X4 ? 4 : (FgDlssgMultiplier == FgMultiplierChoice.X3 ? 3 : 2),
                ReflexMode        = FgReflexMode == FgReflexChoice.LowLatencyBoost ? (int)FrameGen.FgReflexMode.OnBoost
                                  : (FgReflexMode == FgReflexChoice.LowLatency ? (int)FrameGen.FgReflexMode.On : (int)FrameGen.FgReflexMode.Off),
                AllowAsyncCompute = FgAllowAsyncCompute ? 1 : 0,
                FlipMotionVectorY = FgFlipMvY ? 1 : 0,
                DebugFlags        = (uint)ToNativeDebugFlags(FgDebugOverlay),
                PacingMode        = (int)ToNativePacingMode(FgPacingMode, nativeBaseCap),
                BaseFpsCap        = nativeBaseCap,
                UiPremulAlpha     = FgUiPremulAlpha ? 1 : 0,
                DlssgDynamicMode  = (int)ToNativeDlssgMode(FgDlssgMode),
            };
            FrameGenNative.SetConfig(in cfg, saveToIni);
        }

        public DLSS4UnityPlugin.RenderPreset ToDlssRenderPreset()
        {
            switch (DlssPreset)
            {
                case DlssPresetChoice.PresetK: return DLSS4UnityPlugin.RenderPreset.PresetK;
                case DlssPresetChoice.PresetM: return DLSS4UnityPlugin.RenderPreset.PresetM;
                case DlssPresetChoice.PresetL: return DLSS4UnityPlugin.RenderPreset.PresetL;
                case DlssPresetChoice.PresetJ: return DLSS4UnityPlugin.RenderPreset.PresetJ;
                case DlssPresetChoice.PresetF: return DLSS4UnityPlugin.RenderPreset.PresetF;
                default: return DLSS4UnityPlugin.RenderPreset.Default;
            }
        }

        private static FgBackendType ToNativeBackend(FgBackendChoice choice)
        {
            switch (choice)
            {
                case FgBackendChoice.FsrFrameGen:  return FgBackendType.Fsr;
                case FgBackendChoice.DlssFrameGen: return FgBackendType.DlssG;
                case FgBackendChoice.Off:          return FgBackendType.None;
                default:                           return FgBackendType.Auto;
            }
        }

        private static FgHudMode ToNativeHudMode(FgHudSeparationChoice choice)
        {
            switch (choice)
            {
                case FgHudSeparationChoice.ExplicitUiTexture: return FrameGen.FgHudMode.ExplicitUi;
                case FgHudSeparationChoice.None:              return FrameGen.FgHudMode.None;
                default:                                      return FrameGen.FgHudMode.HudlessDiff;
            }
        }

        private static FgDebugOverlayFlags ToNativeDebugFlags(FgDebugOverlayChoice choice)
        {
            switch (choice)
            {
                case FgDebugOverlayChoice.TearLines:       return FgDebugOverlayFlags.TearLines;
                case FgDebugOverlayChoice.PacingLines:     return FgDebugOverlayFlags.PacingLines;
                case FgDebugOverlayChoice.ResetIndicators: return FgDebugOverlayFlags.ResetInd;
                case FgDebugOverlayChoice.FullDebugView:   return FgDebugOverlayFlags.DebugView;
                default:                                   return FgDebugOverlayFlags.None;
            }
        }

        private static FgPacingMode ToNativePacingMode(FgPacingChoice choice, int cap)
        {
            switch (choice)
            {
                case FgPacingChoice.FollowCap:
                    return cap == 0 ? FrameGen.FgPacingMode.Cs2AntiStall : FrameGen.FgPacingMode.LowVariance;
                case FgPacingChoice.Balanced:       return FrameGen.FgPacingMode.Balanced;
                case FgPacingChoice.LowVariance:    return FrameGen.FgPacingMode.LowVariance;
                case FgPacingChoice.AmdDefaultSpin: return FrameGen.FgPacingMode.AmdDefaultSpin;
                default:                            return FrameGen.FgPacingMode.Cs2AntiStall;
            }
        }

        private static FgDlssgDynamicMode ToNativeDlssgMode(FgDlssgModeChoice choice)
        {
            switch (choice)
            {
                case FgDlssgModeChoice.Auto:       return FgDlssgDynamicMode.Auto;
                case FgDlssgModeChoice.DynamicVrr: return FgDlssgDynamicMode.Dynamic;
                default:                           return FgDlssgDynamicMode.Fixed;
            }
        }

        // ==================== UI 条件回调 ====================

        public bool IsNotCustomScale() => ScaleMode != ScaleOverrideMode.CustomScale;

        public bool IsJitterFixOff() => !FixHdrpJitter;

        public bool IsCameraCutOff() => !ResetHistoryOnCameraCut;

        public bool IsSharpenOverrideOff() => !OverrideSharpening;

        public bool IsSharpnessDisabled() => !OverrideSharpening || !EnableSharpening;

        public bool IsReactiveParamsDisabled() => AutoReactive == AutoReactiveMode.FollowGame || AutoReactive == AutoReactiveMode.ForceOff;

        public bool HideEnvironmentNotice() => string.IsNullOrEmpty(BuildEnvironmentNoticeText());

        public LocalizedString GetEnvironmentNoticeDisplayName() => LocalizedString.Value(BuildEnvironmentNoticeText());

        public bool HideFixDlssShadowing() => !(EnvironmentProbe.IsNvidia && EnvironmentProbe.HasDlssDualDllConflict);

        public bool HideCleanLocalLegacyConflict() => !LocalLegacyCleaner.HasShadowingConflict;

        public bool DisableCleanLocalLegacy() => !LocalLegacyCleaner.HasAnyCleanableTarget;

        public bool HideRestoreDlssBackup() => !DlssShadowFixer.HasBackup;

        public bool IsFgUnavailable() => UpscalerOnlyMode || !FrameGenNative.IsLoaded;

        public bool IsFgBackendDisabled() => UpscalerOnlyMode;

        public bool IsFgControlsDisabled() => UpscalerOnlyMode || !FrameGenNative.IsLoaded || !FgEnabled || FgBackend == FgBackendChoice.Off;

        public bool IsDlssgOptionsDisabled()
        {
            if (IsFgControlsDisabled())
                return true;
            return FrameGenNative.ActiveBackendCached != FgBackendType.DlssG;
        }

        public bool IsFsrFgOptionsDisabled()
        {
            if (IsFgControlsDisabled())
                return true;
            return FrameGenNative.ActiveBackendCached != FgBackendType.Fsr;
        }

        public bool IsManualBaseFpsCapDisabled() => IsFgControlsDisabled() || FgBaseFpsCapMode != FgBaseFpsCapChoice.Manual;

        public bool IsExplicitUiDisabled() => IsFgControlsDisabled() || FgHudMode != FgHudSeparationChoice.ExplicitUiTexture;

        public bool HideFgNotice() => string.IsNullOrEmpty(BuildFgNoticeText());

        public LocalizedString GetFgNoticeDisplayName() => LocalizedString.Value(BuildFgNoticeText());

        public bool HideInstallFgBridge() => FrameGenBridgeInstaller.CurrentState != FrameGenBridgeInstaller.InstallState.NotInstalled;

        public bool HideUpdateFgBridge() => FrameGenBridgeInstaller.CurrentState != FrameGenBridgeInstaller.InstallState.NeedsUpdate;

        public bool HideUninstallFgBridge()
        {
            var st = FrameGenBridgeInstaller.CurrentState;
            return st != FrameGenBridgeInstaller.InstallState.Installed && st != FrameGenBridgeInstaller.InstallState.NeedsUpdate;
        }

        public bool HideRestartGameNow() => !NeedsRestartForFgChange();

        private bool NeedsRestartForFgChange()
        {
            if (FrameGenBridgeInstaller.RestartPending)
                return true;

            if (!FrameGenNative.IsLoaded)
                return FrameGenBridgeInstaller.CurrentState == FrameGenBridgeInstaller.InstallState.Installed;

            if (UpscalerOnlyMode && FrameGenNative.ProxyActiveCached)
                return true;

            if (!UpscalerOnlyMode && !FrameGenNative.ProxyActiveCached && FgBackend != FgBackendChoice.Off)
                return true;

            var desired = ToNativeBackend(FgBackend);
            var active = FrameGenNative.ActiveBackendCached;
            if ((desired == FgBackendType.Fsr && active == FgBackendType.DlssG)
                || (desired == FgBackendType.DlssG && active == FgBackendType.Fsr)
                || (desired == FgBackendType.None && FrameGenNative.ProxyActiveCached))
            {
                return true;
            }

            return false;
        }

        private void ExecuteInstallOrUpdateAndRestart()
        {
            if (!FrameGenBridgeInstaller.InstallOrUpdate(out _))
                return;

            UpscalerOnlyMode = false;
            FgEnabled = true;
            if (FgBackend == FgBackendChoice.Off)
                FgBackend = FgBackendChoice.Auto;
            ApplyAndSave();
            GameRestarter.Restart();
        }

        private void ExecuteUninstallAndRestart()
        {
            if (!FrameGenBridgeInstaller.Uninstall(out _))
                return;

            ApplyAndSave();
            GameRestarter.Restart();
        }

        private void ExecuteFixDlssAndRestart()
        {
            if (!DlssShadowFixer.FixShadowing(out _))
                return;

            ApplyAndSave();
            GameRestarter.Restart();
        }

        private void ExecuteRestoreDlssAndRestart()
        {
            if (!DlssShadowFixer.RestoreBackup(out _))
                return;

            ApplyAndSave();
            GameRestarter.Restart();
        }

        private void ExecuteCleanLocalLegacyAndRestart(bool includeSoleLocalCopy)
        {
            if (!LocalLegacyCleaner.Clean(includeSoleLocalCopy, out var deferredPaths, out int deletedNow, out _))
                return;

            if (deletedNow == 0 && (deferredPaths == null || deferredPaths.Count == 0))
                return;

            ApplyAndSave();
            GameRestarter.Restart(deferredPaths);
        }

        // ==================== 实时状态文案 ====================

        private static bool Chinese
        {
            get
            {
                var locale = GameManager.instance?.localizationManager?.activeLocaleId;
                return locale != null && locale.StartsWith("zh", StringComparison.OrdinalIgnoreCase);
            }
        }

        private string BuildActiveStatusText()
        {
            var active = UpscalerRuntimePatch.ActiveUpscaler;
            var selected = UpscalerRuntimePatch.SelectedUpscaler;
            var shown = active != UpscalerName.None ? active : selected;

            if (shown == UpscalerName.None)
            {
                return Chinese
                    ? "未启用超分（请在画面设置开启）"
                    : "Inactive (enable in Graphics)";
            }

            string resPart = HDRPJitterPatch.LastRenderWidth > 0 && HDRPJitterPatch.LastDisplayWidth > 0
                ? $"{HDRPJitterPatch.LastRenderWidth}×{HDRPJitterPatch.LastRenderHeight}→{HDRPJitterPatch.LastDisplayWidth}×{HDRPJitterPatch.LastDisplayHeight}"
                : UpscalerRuntimePatch.ActiveQuality.ToString();

            string jitterPart = FixHdrpJitter && HDRPJitterPatch.LastPhaseCount > 0
                ? (Chinese ? $"Halton {HDRPJitterPatch.LastPhaseCount}相" : $"H{HDRPJitterPatch.LastPhaseCount}")
                : (Chinese ? "原版8相" : "8p");

            string modeTag = UpscalerOnlyMode
                ? (Chinese ? " · 仅超分" : " · SR-Only")
                : string.Empty;
            return $"{shown} · {resPart} · {jitterPart}{modeTag}";
        }

        private string BuildFgStatusText()
        {
            if (UpscalerOnlyMode)
            {
                return Chinese
                    ? "仅超分模式（插帧已卸载）"
                    : "Upscaler-Only (FG unloaded)";
            }

            if (!FrameGenNative.IsLoaded)
            {
                return Chinese
                    ? "未安装原生插帧组件"
                    : "Native FG not installed";
            }

            var st = FrameGenNative.GetStatus();
            if (st.ProxyActive == 0)
            {
                return Chinese
                    ? "已加载 · 直通模式（重启启用）"
                    : "Loaded · Passthrough (restart)";
            }

            string backend = string.IsNullOrEmpty(st.BackendVersion) ? ((FgBackendType)st.ActiveBackend).ToString() : st.BackendVersion;
            string state = st.FgCurrentlyGenerating != 0
                ? (Chinese ? "运行中" : "Active")
                : (FgEnabled
                    ? (Chinese ? "待机" : "Standby")
                    : (Chinese ? "直通" : "Off"));

            string fps;
            if (st.FgCurrentlyGenerating != 0)
            {
                if (st.BaseFps > 1f && st.PresentedFps > 1f)
                    fps = $"{Mathf.RoundToInt(st.BaseFps)}→≈{Mathf.RoundToInt(st.PresentedFps)} FPS";
                else if (st.BaseFps > 1f)
                    fps = Chinese ? $"{Mathf.RoundToInt(st.BaseFps)} FPS(采样)" : $"{Mathf.RoundToInt(st.BaseFps)} FPS(sampling)";
                else
                    fps = "-- FPS";
            }
            else
            {
                fps = st.BaseFps > 1f ? $"{Mathf.RoundToInt(st.BaseFps)} FPS" : "-- FPS";
            }

            string tail = st.EffectiveBaseFpsCap > 0
                ? (Chinese ? $" (限{st.EffectiveBaseFpsCap})" : $" (Cap {st.EffectiveBaseFpsCap})")
                : (st.MonitorRefreshHz >= 24f ? $" ({Mathf.RoundToInt(st.MonitorRefreshHz)}Hz)" : string.Empty);

            return $"{backend} · {state} · {fps}{tail}";
        }

        private string BuildFgInstallStatusText()
        {
            switch (FrameGenBridgeInstaller.CurrentState)
            {
                case FrameGenBridgeInstaller.InstallState.Installed:
                    if (FrameGenNative.IsLoaded)
                    {
                        return Chinese
                            ? $"已安装 v{FrameGenBridgeInstaller.PayloadVersion}（当前已加载）"
                            : $"Installed v{FrameGenBridgeInstaller.PayloadVersion} (loaded)";
                    }
                    return Chinese
                        ? $"已安装 v{FrameGenBridgeInstaller.PayloadVersion}（重启生效）"
                        : $"Installed v{FrameGenBridgeInstaller.PayloadVersion} (restart)";

                case FrameGenBridgeInstaller.InstallState.NeedsUpdate:
                    string prev = string.IsNullOrEmpty(FrameGenBridgeInstaller.InstalledVersion) ? "?" : FrameGenBridgeInstaller.InstalledVersion;
                    return Chinese
                        ? $"可更新：{prev} → v{FrameGenBridgeInstaller.PayloadVersion}"
                        : $"Update: {prev} -> v{FrameGenBridgeInstaller.PayloadVersion}";

                case FrameGenBridgeInstaller.InstallState.NotInstalled:
                    return Chinese
                        ? $"未安装（内置 v{FrameGenBridgeInstaller.PayloadVersion}）"
                        : $"Not installed (v{FrameGenBridgeInstaller.PayloadVersion} ready)";

                case FrameGenBridgeInstaller.InstallState.Conflict:
                    return Chinese
                        ? "冲突：已有第三方 dxgi.dll"
                        : "Conflict: third-party dxgi.dll";

                default:
                    return Chinese
                        ? "内置组件不可用（仅超分正常）"
                        : "FGPayload unavailable";
            }
        }

        private string BuildFgNoticeText()
        {
            if (!string.IsNullOrEmpty(FrameGenBridgeInstaller.LastOperationError))
            {
                return Chinese
                    ? $"⚠ 安装/卸载操作失败：{FrameGenBridgeInstaller.LastOperationError}"
                    : $"Warning: Bridge install/uninstall failed: {FrameGenBridgeInstaller.LastOperationError}";
            }

            if (FrameGenBridgeInstaller.CurrentState == FrameGenBridgeInstaller.InstallState.Conflict)
            {
                return Chinese
                    ? $"⚠ 检测到游戏根目录已存在其他程序的 dxgi.dll（{FrameGenBridgeInstaller.ConflictInfo}）。请先备份/移除冲突代理，或勾选「仅使用超分模式」单独使用超分优化。"
                    : $"Warning: Another program's dxgi.dll ({FrameGenBridgeInstaller.ConflictInfo}) exists in the game root. Remove or back it up first, or use Upscaler-Only mode.";
            }

            if (UpscalerOnlyMode)
            {
                if (FrameGenNative.IsLoaded && FrameGenNative.ProxyActiveCached)
                {
                    return Chinese
                        ? "当前处于「仅使用超分模式」：帧生成渲染捕获已卸载并释放显存；已自动写入 ProxyEnabled=0 到 UpscalerTunerFG.ini，点「立即重启游戏」即可完全跳过原生 DXGI 桥接层（零额外开销）。"
                        : "Upscaler-Only Mode is ON: FG capture is unloaded and capture VRAM reclaimed; ProxyEnabled=0 saved to UpscalerTunerFG.ini. Click 'Restart game now' to bypass the DXGI bridge completely.";
                }
                return Chinese
                    ? "当前处于「仅使用超分模式」：全部插帧功能与渲染捕获均已关闭，仅运行超分画质/抖动/FSR4/DLSS 优化。"
                    : "Upscaler-Only Mode is ON: all Frame Generation capture and hooks are disabled; only Super-Resolution fixes are running.";
            }

            if (!FrameGenNative.IsLoaded)
            {
                if (FrameGenBridgeInstaller.CurrentState == FrameGenBridgeInstaller.InstallState.NotInstalled)
                {
                    return Chinese
                        ? "提示：本 Mod 已随包自带完整的原生插帧桥接组件（AMD FidelityFX SDK v2.4.0 + NVIDIA Streamline v2.14.16）。点击下方「安装插帧组件并重启」即可自动安装到游戏根目录并重启生效；不安装时全部超分优化照常工作。"
                        : "Note: The complete native FG bridge payload (AMD FidelityFX SDK v2.4.0 + NVIDIA Streamline v2.14.16) is bundled in this mod. Click 'Install FG bridge & restart' below to deploy automatically; all upscaler fixes work without it.";
                }
                if (FrameGenBridgeInstaller.CurrentState == FrameGenBridgeInstaller.InstallState.Installed)
                {
                    return Chinese
                        ? "提示：原生插帧组件已写入游戏根目录，点击下方「立即重启游戏」即可加载生效。"
                        : "Note: Native FG bridge files are installed in the game root. Click 'Restart game now' below to activate.";
                }
                string detail = string.IsNullOrEmpty(FrameGenBridgeInstaller.UnavailableReason)
                    ? string.Empty
                    : $"（{FrameGenBridgeInstaller.UnavailableReason}）";
                return Chinese
                    ? $"提示：未检测到随包原生插帧载荷（FGPayload）{detail}。全部超分画质/抖动/FSR4/DLSS 优化照常生效。"
                    : $"Note: Native FG payload (FGPayload) not detected{detail}. All upscaler/jitter/FSR4/DLSS tuning works without it.";
            }

            if (!FrameGenNative.SupportsTrackedCaptureAck)
            {
                return Chinese
                    ? "提示：当前加载的原生插帧组件版本较旧（v2.4.8 及以下），已自动启用兼容捕获通道以保持插帧运行；建议点击下方「更新插帧组件并重启」升级至最新版。"
                    : "Note: Older native FG bridge loaded (<= v2.4.8); compatibility capture channel is active. Click 'Update FG bridge & restart' below to upgrade.";
            }

            if (FrameGenBridgeInstaller.CurrentState == FrameGenBridgeInstaller.InstallState.NeedsUpdate)
            {
                string prev = string.IsNullOrEmpty(FrameGenBridgeInstaller.InstalledVersion) ? "?" : FrameGenBridgeInstaller.InstalledVersion;
                return Chinese
                    ? $"提示：游戏根目录原生插帧组件（{prev}）落后于当前 Mod 内置版本（v{FrameGenBridgeInstaller.PayloadVersion}），建议点击下方「更新插帧组件并重启」完成更新。"
                    : $"Note: Installed native FG bridge ({prev}) is older than bundled v{FrameGenBridgeInstaller.PayloadVersion}. Click 'Update FG bridge & restart' below to upgrade.";
            }

            var st = FrameGenNative.GetStatus();
            if (!string.IsNullOrEmpty(st.LastErrorText))
            {
                return Chinese
                    ? $"插帧后端诊断：{st.LastErrorText}"
                    : $"FG Backend Diagnostic: {st.LastErrorText}";
            }

            var desired = ToNativeBackend(FgBackend);
            if ((desired == FgBackendType.Fsr && st.ActiveBackend == (int)FgBackendType.DlssG)
                || (desired == FgBackendType.DlssG && st.ActiveBackend == (int)FgBackendType.Fsr)
                || (desired == FgBackendType.None && st.ProxyActive != 0))
            {
                return Chinese
                    ? "提示：切换插帧后端（FSR FG ⇄ DLSS-G ⇄ 禁用代理）已写入 UpscalerTunerFG.ini，重启游戏后生效；「启用帧生成」与 HUD 分离模式支持随时热切换。"
                    : "Note: Switching FG backend (FSR FG <-> DLSS-G <-> Off) is saved to UpscalerTunerFG.ini and applies on next restart. Enable toggle and HUD mode apply live.";
            }

            if (st.ActiveBackend == (int)FgBackendType.DlssG
                && FgDlssgMode == FgDlssgModeChoice.DynamicVrr)
            {
                return Chinese
                    ? "提示：RTX 50「动态 VRR 模式」在基础帧率较低时会自动拉升至 4x–6x 以顶满刷新率；如感觉画面四周偏糊或操作略滞，建议改用「固定倍率 2x」+「基础帧率上限：自动 VRR」，或切换为「独立 UI 贴图叠加」。"
                    : "Tip: RTX 50 'Dynamic VRR' can scale up to 4x-6x when base FPS is low; for crispest edges and lowest input lag, try 'Fixed 2x' + 'Auto VRR' base cap or 'Explicit Coherent UI texture'.";
            }

            if (st.ActiveBackend == (int)FgBackendType.DlssG
                && (FgDlssgMultiplier == FgMultiplierChoice.X3 || FgDlssgMultiplier == FgMultiplierChoice.X4))
            {
                return Chinese
                    ? "提示：在 120Hz 屏幕上开启垂直同步或「自动 VRR」时，3x/4x 会把基础帧率硬限至 40/30 FPS（120÷倍率）；建议 120Hz 屏优先用 2x，或关闭垂直同步/将 Reflex 设为「低延迟 + 加速」以保持更高基础帧率。"
                    : "Tip: On a 120Hz display with VSync or 'Auto VRR' enabled, 3x/4x mathematically caps base FPS to 40/30 FPS (120/mult); prefer 2x on 120Hz panels, or disable VSync and use Reflex 'Low Latency + Boost'.";
            }

            var m = FrameGenNative.GetMetrics();
            if (m.Samples > 0 && FgEnabled)
            {
                string rate = m.GeneratedHz >= 0
                    ? (Chinese ? $"生成 {m.GeneratedHz:0.0} 帧/秒 · " : $"Generated {m.GeneratedHz:0.0}/s · ")
                    : "";
                return Chinese
                    ? $"{rate}基础帧间隔 P95/P99 {m.P95Ms:0.0}/{m.P99Ms:0.0} ms · 累计跳过（输入/后端）{m.ChannelSkips}/{m.BackendSkips} · 重置 {m.HistoryResets}"
                    : $"{rate}Base P95/P99 {m.P95Ms:0.0}/{m.P99Ms:0.0} ms · Skips (input/backend) {m.ChannelSkips}/{m.BackendSkips} · Resets {m.HistoryResets}";
            }
            return string.Empty;
        }

        private string BuildEnvironmentNoticeText()
        {
            if (!string.IsNullOrEmpty(LocalLegacyCleaner.LastOperationError))
            {
                return Chinese
                    ? $"⚠ 清理本地旧版 Mod 失败：{LocalLegacyCleaner.LastOperationError}"
                    : $"Warning: Failed to clean local legacy mod: {LocalLegacyCleaner.LastOperationError}";
            }

            if (LocalLegacyCleaner.HasShadowingConflict)
            {
                string verTag = string.IsNullOrEmpty(LocalLegacyCleaner.DetectedLocalVersion)
                    ? string.Empty
                    : $"（v{LocalLegacyCleaner.DetectedLocalVersion}）";
                int cnt = Math.Max(1, LocalLegacyCleaner.ConflictTargetCount);
                if (LocalLegacyCleaner.HasActiveParadoxModsCopy && LocalLegacyCleaner.LocalCopyCount > 0)
                {
                    return Chinese
                        ? $"⚠ 检测到 {cnt} 处本地旧版 Mod 残留{verTag}或重复缓存与当前播放集的 Paradox Mods 订阅版并存，可能导致游戏继续加载旧版或版本错配。点击下方「清理本地旧版并重启」即可自动安全移除残留并重启生效（保留配置与第三方 dxgi.dll）。"
                        : $"Warning: Found {cnt} local legacy/duplicate UpscalerTuner remnant(s){verTag} alongside the active playset's Paradox Mods copy. Click 'Clean local old version & restart' below to safely remove them and relaunch (preserves settings & third-party dxgi.dll).";
                }
                return Chinese
                    ? $"⚠ 检测到 {cnt} 处多余的旧本地副本或过时 PMOD 缓存残留{verTag}。点击下方「清理本地旧版并重启」将仅清理多余旧副本/旧缓存并保留当前运行中的本地版（保留配置与第三方 dxgi.dll）。"
                    : $"Warning: Found {cnt} redundant local copy/stale PMOD cache remnant(s){verTag}. Click 'Clean local old version & restart' below to remove only redundant remnants while preserving your active local copy.";
            }

            if (!string.IsNullOrEmpty(DlssShadowFixer.LastOperationError))
            {
                return Chinese
                    ? $"⚠ 修复/还原 nvngx_dlss.dll 失败：{DlssShadowFixer.LastOperationError}"
                    : $"Warning: Failed to fix/restore nvngx_dlss.dll: {DlssShadowFixer.LastOperationError}";
            }

            if (EnvironmentProbe.IsNvidia && EnvironmentProbe.HasDlssDualDllConflict)
            {
                return Chinese
                    ? $"⚠ 检测到双份 nvngx_dlss.dll 冲突：游戏根目录旧版 ({EnvironmentProbe.RootDlssVersion}) 正在遮蔽插件目录 DLSS 4.5 ({EnvironmentProbe.PluginDlssVersion})，可能导致 DLSS 退化为 3.1 CNN。点击下方「修复双份 nvngx_dlss.dll 冲突并重启」即可自动备份旧版并替换为 DLSS 4.5 后重启生效。"
                    : $"Warning: Game root nvngx_dlss.dll ({EnvironmentProbe.RootDlssVersion}) is older than Plugins/x86_64/nvngx_dlss.dll ({EnvironmentProbe.PluginDlssVersion}) and may shadow DLSS 4.5. Click 'Fix nvngx_dlss.dll conflict & restart' below to back up the old file, sync DLSS 4.5, and relaunch.";
            }

            if (EnvironmentProbe.IsNvidia && DlssPreset == DlssPresetChoice.PresetL)
            {
                return Chinese
                    ? "提示：Preset L 是 NVIDIA 为「超高性能 3x（33% 渲染）」设计的最重型 2 代 Transformer 网络，强行用于质量/平衡/DLAA 档会令 GPU 负载暴增并导致帧数下降；建议改用「DLSS 4.5 智能分档（推荐）」或「全质量 M + 超高性 L」。"
                    : "Advisory: Preset L is NVIDIA's heaviest 2nd-gen Transformer tuned strictly for 3x Ultra Performance; forcing it on Quality/Balanced/DLAA drops FPS significantly. Use 'Smart 4.5 Balanced' or 'Smart 4.5 Quality (M + L)' instead.";
            }

            if (EnvironmentProbe.IsNvidia && EnvironmentProbe.IsRtx20Or30 && (DlssPreset == DlssPresetChoice.PresetM || DlssPreset == DlssPresetChoice.Smart45Quality))
            {
                return Chinese
                    ? "提示：检测到 RTX 20/30 系显卡。Preset M/L 为第 2 代 FP8 Transformer 模型，在不支持硬件 FP8 的架构上帧耗显著偏高；建议优先使用 Preset K。"
                    : "Note: RTX 20/30 detected. Preset M/L use 2nd-gen FP8 Transformer models with higher GPU cost on non-FP8 hardware; Preset K is recommended.";
            }

            if (EnvironmentProbe.IsRdna3OrOlderAmd && EnvironmentProbe.IsDirect3D11)
            {
                return Chinese
                    ? "提示：检测到 AMD RDNA 3 或更早架构（DX11）。FSR 4 超分在非 RDNA 4 显卡上走 FP16/WMMA 模拟；建议搭配本 Mod「帧生成」页的官方 FSR 3.1.6 插帧 +「FSR 3 原生抗锯齿 (NativeAA) + 抖动修复」对比体验。"
                    : "Advisory: AMD RDNA 3 or older GPU on DX11. Try FSR 3 + NativeAA + Jitter Fix paired with official FSR 3.1.6 Frame Generation on the Frame Generation tab.";
            }

            return string.Empty;
        }

        private string BuildDlssDllStatusText()
        {
            if (string.IsNullOrEmpty(EnvironmentProbe.RootDlssVersion) && string.IsNullOrEmpty(EnvironmentProbe.PluginDlssVersion))
            {
                return Chinese ? "未检测到 nvngx_dlss.dll" : "nvngx_dlss.dll not found";
            }

            string root = EnvironmentProbe.RootDlssVersion ?? (Chinese ? "无" : "none");
            string plugin = EnvironmentProbe.PluginDlssVersion ?? (Chinese ? "无" : "none");
            string verdict = EnvironmentProbe.HasDlssDualDllConflict
                ? (Chinese ? "冲突" : "CONFLICT")
                : (Chinese ? "正常" : "OK");

            return Chinese
                ? $"根 {root} · 插件 {plugin} · {verdict}"
                : $"Root {root} · Plugin {plugin} · {verdict}";
        }

        private string BuildDiagnosticsStatusText()
        {
            long genFrames = FrameGenNative.IsLoaded ? (long)FrameGenNative.GetStatus().GeneratedFrames : 0L;
            return Chinese
                ? $"补丁 {Mod.AppliedPatchCount}/{Mod.TotalPatchCount} · 抖动 {FormatCompactCount(HDRPJitterPatch.FixedFrames)} · 插帧 {FormatCompactCount(genFrames)}/{FormatCompactCount(FrameGenCapturePass.CapturedFrames)}"
                : $"Patches {Mod.AppliedPatchCount}/{Mod.TotalPatchCount} · Jitter {FormatCompactCount(HDRPJitterPatch.FixedFrames)} · FG {FormatCompactCount(genFrames)}/{FormatCompactCount(FrameGenCapturePass.CapturedFrames)}";
        }

        private string BuildLocalLegacyStatusText()
        {
            if (!LocalLegacyCleaner.HasAnyCleanableTarget)
            {
                return LocalLegacyCleaner.HasActiveParadoxModsCopy
                    ? (Chinese ? "干净 · Paradox Mods 订阅版" : "Clean · Paradox Mods")
                    : (Chinese ? "干净（无本地旧版残留）" : "Clean (no local remnants)");
            }

            string ver = string.IsNullOrEmpty(LocalLegacyCleaner.DetectedLocalVersion)
                ? string.Empty
                : $" v{LocalLegacyCleaner.DetectedLocalVersion}";

            if (LocalLegacyCleaner.HasShadowingConflict)
            {
                if (LocalLegacyCleaner.HasActiveParadoxModsCopy && LocalLegacyCleaner.LocalCopyCount > 0)
                {
                    return Chinese
                        ? $"冲突：{LocalLegacyCleaner.LocalCopyCount} 本地 / {LocalLegacyCleaner.StalePmodCacheCount} 旧缓存{ver}"
                        : $"Conflict: {LocalLegacyCleaner.LocalCopyCount} local / {LocalLegacyCleaner.StalePmodCacheCount} cache{ver}";
                }
                return Chinese
                    ? $"可清理：{LocalLegacyCleaner.ConflictTargetCount} 处多余副本/缓存{ver}"
                    : $"Cleanable: {LocalLegacyCleaner.ConflictTargetCount} stale copy/cache{ver}";
            }

            if (LocalLegacyCleaner.LocalCopyCount > 0)
            {
                if (LocalLegacyCleaner.HasParadoxModsCopy && !LocalLegacyCleaner.HasActiveParadoxModsCopy)
                {
                    return Chinese
                        ? $"本地版{ver}（当前播放集未启 PMOD）"
                        : $"Local{ver} (PMOD inactive in playset)";
                }
                return Chinese
                    ? $"本地安装{ver}（可一键清理切 PMOD）"
                    : $"Local install{ver} (removable)";
            }

            return Chinese
                ? $"{LocalLegacyCleaner.StaleTempFileCount} 个旧热替换临时文件"
                : $"{LocalLegacyCleaner.StaleTempFileCount} stale temp file(s)";
        }

        private static string FormatCompactCount(long value)
        {
            if (value >= 1_000_000L)
                return $"{value / 1_000_000.0:0.0}M";
            if (value >= 1_000L)
                return $"{value / 1_000.0:0.0}k";
            return value.ToString();
        }

        private static void OpenFgNativeLog()
        {
            try
            {
                string gameRoot = Path.GetDirectoryName(Application.dataPath);
                if (!string.IsNullOrEmpty(gameRoot))
                    OpenPath(Path.Combine(gameRoot, "UpscalerTuner_FG", "UpscalerTunerFG.log"));
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "Failed to locate UpscalerTunerFG.log");
            }
        }

        private static void OpenPath(string path)
        {
            try
            {
                Application.OpenURL(new Uri(path).AbsoluteUri);
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, $"Failed to open {path}");
            }
        }
    }
}
