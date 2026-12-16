using System;
using System.Collections;
using System.Reflection;
using System.Runtime.CompilerServices;
using Game.Rendering;
using Game.SceneFlow;
using Game.Settings;
using Game.Tools;
using HarmonyLib;
using TND.Upscaling.DLSS4;
using TND.Upscaling.Framework;
using TND.Upscaling.Framework.HDRP;
using Unity.Entities;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.HighDefinition;
using UpscalerTuner.Diagnostics;
using UpscalerTuner.FrameGen;
using UpscalerTuner.Settings;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 运行时超分协调器：挂载在 <c>UpscalerManager.Apply</c> 与 <c>UpscalerController_HDRP.Update/OnDisable</c> 上，
    /// 实时应用缩放覆盖（含 NativeAA / 自定义比例）、锐化强度、Auto-Reactive 开关与精细参数、
    /// Mip Bias 偏移、镜头瞬移时序历史重置、DLSS 4.5 预设热重载以及 FSR 4 + DX11 帧队列保护。
    /// 不依赖 ECS <c>GameSystemBase</c>，在主菜单、游戏内、编辑器和拍照模式下均可无缝工作。
    /// </summary>
    internal static class UpscalerRuntimePatch
    {
        private static readonly AccessTools.FieldRef<UpscalerController, AutoReactiveSettings> s_AutoReactiveSettings =
            AccessTools.FieldRefAccess<UpscalerController, AutoReactiveSettings>("autoReactiveSettings");

        private static readonly AccessTools.FieldRef<UpscalerController, UpscalerQuality> s_QualityMode =
            AccessTools.FieldRefAccess<UpscalerController, UpscalerQuality>("qualityMode");

        private static readonly FieldInfo s_UpscalerSettingsField =
            AccessTools.Field(typeof(UpscalerController), "upscalerSettings");

        private static readonly Type s_SettingsPairType =
            typeof(UpscalerController).GetNestedType("UpscalerSettingsPair", BindingFlags.NonPublic | BindingFlags.Public);

        private static readonly PropertyInfo s_UpscalerContextProp =
            AccessTools.Property(typeof(UpscalerController), "UpscalerContext");

        private static readonly PropertyInfo s_DlssSettingsProp =
            AccessTools.Property(typeof(UpscalerBase<DLSS4UpscalerSettings>), "Settings");

        private static readonly AccessTools.FieldRef<DLSS4UpscalerSettings, DLSS4UnityPlugin.RenderPresets> s_DlssPrevPresets =
            AccessTools.FieldRefAccess<DLSS4UpscalerSettings, DLSS4UnityPlugin.RenderPresets>("_prevRenderPresets");

        private static readonly FieldInfo s_MotionBlurComponentField =
            AccessTools.Field(typeof(MotionBlurQualitySettings), "m_MotionBlurComponent");

        private static int s_LastDlssQualityRestartFrame = -1000;

        private static readonly ConditionalWeakTable<Camera, CameraMotionState> s_CameraMotion =
            new ConditionalWeakTable<Camera, CameraMotionState>();

        private static readonly ConditionalWeakTable<HDAdditionalCameraData, MipBiasBackup> s_MipBiasBackups =
            new ConditionalWeakTable<HDAdditionalCameraData, MipBiasBackup>();

        private static readonly PerformDynamicRes s_CustomScalerCallback = GetCustomScalePercent;

        // 缓存当前活跃控制器及其常用组件引用，消除每帧 new WeakReference / GetComponent / transform ICall 开销
        private static WeakReference<TNDUpscaler> s_ActiveController;

        private static TNDUpscaler s_CachedController;

        private static Camera s_CachedCamera;

        private static CameraMotionState s_CachedMotionState;

        private static Transform s_CachedTransform;

        private static HDAdditionalCameraData s_CachedHdCamData;

        private static DLSS4UpscalerSettings s_CachedDlssSettings;

        private static World s_CachedWorld;

        private static ToolSystem s_CachedToolSystem;

        private static int s_LastSyncedVersion = -1;

        private static UpscalerName s_LastSyncedUpscaler = UpscalerName.None;

        private static UpscalerQuality s_LastGameQuality = UpscalerQuality.Quality;

        private static bool s_QualityOverridden;

        private static bool s_QueuedFramesClamped;

        private static int s_SavedMaxQueuedFrames = -1;

        private static bool s_GameManagerUpdatePatched;

        private static bool s_RenderCallbacksSubscribed;

        private static int s_LastReflexNotifyFrame = -1;

        private static int s_LastGuardVerifyFrame = -1;

        private static bool s_MotionBlurSuppressed;

        private static bool s_PendingHistoryReset;

        private static bool s_PendingFrameGenReset;

        private static bool s_RuntimeErrorLogged;

        public static bool Applied { get; private set; }

        public static UpscalerName ActiveUpscaler { get; private set; } = UpscalerName.None;

        public static UpscalerName SelectedUpscaler { get; private set; } = UpscalerName.None;

        public static UpscalerQuality ActiveQuality { get; private set; } = UpscalerQuality.Off;

        public static bool ActiveAutoReactive { get; private set; }

        public static bool ActiveSharpening { get; private set; }

        public static float ActiveSharpness { get; private set; }

        public static bool Fsr4QueueGuardActive => s_QueuedFramesClamped;

        public static bool MotionBlurSuppressed => s_MotionBlurSuppressed;

        public static bool PreInputReflexActive => s_GameManagerUpdatePatched;

        public static int CameraCutResets { get; private set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            s_RuntimeErrorLogged = false;

            var applyMethod = AccessTools.Method(
                typeof(UpscalerManager),
                nameof(UpscalerManager.Apply),
                new[]
                {
                    typeof(Camera),
                    typeof(Game.Settings.GraphicsSettings.Upscaler),
                    typeof(Game.Settings.GraphicsSettings.UpscalerQuality),
                });

            var updateMethod = AccessTools.Method(typeof(UpscalerController_HDRP), "Update", Type.EmptyTypes);
            var onDisableMethod = AccessTools.Method(typeof(UpscalerController_HDRP), "OnDisable", Type.EmptyTypes);

            if (updateMethod == null)
            {
                PatchLog.Warn("UpscalerRuntimePatch: UpscalerController_HDRP.Update not found; runtime tuning skipped");
                return false;
            }

            if (applyMethod != null)
            {
                harmony.Patch(applyMethod, postfix: new HarmonyMethod(typeof(UpscalerRuntimePatch), nameof(UpscalerManagerApplyPostfix)));
            }
            else
            {
                PatchLog.Warn("UpscalerRuntimePatch: UpscalerManager.Apply not found; continuing with Update hook only");
            }

            harmony.Patch(
                updateMethod,
                prefix: new HarmonyMethod(typeof(UpscalerRuntimePatch), nameof(ControllerUpdatePrefix)),
                postfix: new HarmonyMethod(typeof(UpscalerRuntimePatch), nameof(ControllerUpdatePostfix)));

            if (onDisableMethod != null)
            {
                harmony.Patch(onDisableMethod, postfix: new HarmonyMethod(typeof(UpscalerRuntimePatch), nameof(ControllerOnDisablePostfix)));
            }

            // 挂钩 GameManager.Update Prefix（严格位于 InputManager.Update 采样鼠标之前），实现真·输入前 Reflex Sleep
            // 与无超分纯插帧场景的队列/动态模糊守护
            s_GameManagerUpdatePatched = false;
            var gmUpdateMethod = AccessTools.Method(typeof(GameManager), "Update", Type.EmptyTypes);
            if (gmUpdateMethod != null)
            {
                harmony.Patch(gmUpdateMethod, prefix: new HarmonyMethod(typeof(UpscalerRuntimePatch), nameof(GameManagerUpdatePrefix)));
                s_GameManagerUpdatePatched = true;
            }

            SubscribeRenderSubmitCallbacks();

            Applied = true;
            PatchLog.Info($"UpscalerRuntimePatch: patched UpscalerManager.Apply, UpscalerController_HDRP.Update/OnDisable, GameManager.Update={s_GameManagerUpdatePatched}");
            return true;
        }

        public static bool ConsumeFrameGenResetFlag()
        {
            if (!s_PendingFrameGenReset)
                return false;
            s_PendingFrameGenReset = false;
            return true;
        }

        public static void RequestHistoryReset()
        {
            s_PendingHistoryReset = true;
            s_PendingFrameGenReset = true;
            if (s_ActiveController != null && s_ActiveController.TryGetTarget(out var controller) && controller != null)
            {
                try
                {
                    controller.ResetCamera();
                    s_PendingHistoryReset = false;
                    CameraCutResets++;
                    PatchLog.Info("Manual upscaler history reset triggered");
                }
                catch (Exception ex)
                {
                    PatchLog.Warn(ex, "Manual upscaler history reset failed");
                }
            }
        }

        public static void ApplyCurrentOptionsImmediately()
        {
            s_LastSyncedVersion = -1;
            if (s_ActiveController != null && s_ActiveController.TryGetTarget(out var controller) && controller != null && controller.isActiveAndEnabled)
            {
                try
                {
                    SyncController(controller, forceSync: true);
                }
                catch (Exception ex)
                {
                    PatchLog.Warn(ex, "Immediate options sync failed");
                }
            }
            else
            {
                var options = Mod.Options;
                SyncFrameQueueGuard(UpscalerName.None, options);
                SyncFrameGenMotionBlurGuard(options);
            }
        }

        public static void RestoreAllOnDispose()
        {
            UnsubscribeRenderSubmitCallbacks();
            WarmupProgressMonitor.Dispose();
            DLSS4PresetPatch.PumpDeferredDisposals(forceAll: true);
            RestoreMotionBlurIfNeeded();
            RestoreQueuedFramesIfNeeded();
            if (s_ActiveController != null && s_ActiveController.TryGetTarget(out var controller) && controller != null)
            {
                try
                {
                    RestoreMipBias(s_CachedHdCamData ?? controller.GetComponent<HDAdditionalCameraData>());
                }
                catch
                {
                }
            }
            s_GameManagerUpdatePatched = false;
            s_LastReflexNotifyFrame = -1;
            s_LastGuardVerifyFrame = -1;
            ClearControllerCache();
        }

        private static void SubscribeRenderSubmitCallbacks()
        {
            if (s_RenderCallbacksSubscribed)
                return;
            try
            {
                RenderPipelineManager.beginCameraRendering += OnBeginCameraRendering;
                Application.focusChanged += OnApplicationFocusChanged;
                s_RenderCallbacksSubscribed = true;
            }
            catch
            {
            }
        }

        private static void UnsubscribeRenderSubmitCallbacks()
        {
            if (!s_RenderCallbacksSubscribed)
                return;
            try
            {
                RenderPipelineManager.beginCameraRendering -= OnBeginCameraRendering;
                Application.focusChanged -= OnApplicationFocusChanged;
            }
            catch
            {
            }
            s_RenderCallbacksSubscribed = false;
        }

        private static void OnApplicationFocusChanged(bool hasFocus)
        {
            try
            {
                s_PendingFrameGenReset = true;
                FrameGenNative.NotifyFocusChanged(hasFocus);
                if (!hasFocus)
                    return;

                // 切回游戏后强制全量重同步（刷新原生代理缓存、重核 HDRP 捕获 Pass、CustomScale 回调、DLSS 4.5 预设与动态模糊抑制）
                s_LastSyncedVersion = -1;
                s_LastGuardVerifyFrame = -1000;
                s_PendingHistoryReset = true;

                if (FrameGenNative.IsLoaded)
                    FrameGenNative.GetStatus();

                var options = Mod.Options;
                if (options != null)
                {
                    options.PushFrameGenConfig(saveToIni: false);
                    SyncFrameQueueGuard(s_LastSyncedUpscaler, options);
                    SyncFrameGenMotionBlurGuard(options);
                }

                if (s_ActiveController != null && s_ActiveController.TryGetTarget(out var controller) && controller != null && controller.isActiveAndEnabled)
                {
                    SyncController(controller, forceSync: true);
                }

                PatchLog.Info("Application focus regained: resynced upscaler & FrameGen state");
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "OnApplicationFocusChanged resync failed");
            }
        }

        private static bool IsFrameGenRunningNow(UpscalerSettings options)
        {
            return FrameGenNative.IsLoaded
                && FrameGenNative.ProxyActiveCached
                && options != null
                && !options.UpscalerOnlyMode
                && options.FgEnabled
                && options.FgBackend != FgBackendChoice.Off
                && !WarmupProgressMonitor.ShouldPauseFrameGen;
        }

        private static void NotifyPreInputFrameStart(UpscalerSettings options)
        {
            if (!IsFrameGenRunningNow(options) || FrameGenNative.ActiveBackendCached != FgBackendType.DlssG)
                return;
            int frame = Time.frameCount;
            if (frame == s_LastReflexNotifyFrame)
                return;
            s_LastReflexNotifyFrame = frame;
            FrameGenNative.NotifyMainThreadFrameStartNext();
        }

        private static void GameManagerUpdatePrefix()
        {
            try
            {
                var options = Mod.Options;
                NotifyPreInputFrameStart(options);

                // 每 60 帧轻量巡检一次队列保护与动态模糊抑制（防止 CS2 图形设置 Apply 重置 maxQueuedFrames，并覆盖原生分辨率纯插帧场景）
                int frame = Time.frameCount;
                if (options != null && (frame - s_LastGuardVerifyFrame) >= 60)
                {
                    s_LastGuardVerifyFrame = frame;
                    SyncFrameQueueGuard(s_LastSyncedUpscaler, options);
                    SyncFrameGenMotionBlurGuard(options);
                    FrameGenNative.PumpDeferredPacketFrees(waitBriefly: false);
                }
            }
            catch
            {
            }
        }

        private static void OnBeginCameraRendering(ScriptableRenderContext context, Camera cam)
        {
            if (cam == null || cam.cameraType != CameraType.Game || cam.targetTexture != null)
                return;
            var options = Mod.Options;
            // 主线程仅发出 eSimulationEnd (phase=0)；eRenderSubmitStart/End 在原生 D3D12 渲染线程围绕 ExecuteCommandLists 发出
            if (IsFrameGenRunningNow(options) && FrameGenNative.ActiveBackendCached == FgBackendType.DlssG)
                FrameGenNative.NotifyRenderSubmitPhase(0);
        }

        private static void ClearControllerCache()
        {
            s_ActiveController = null;
            s_CachedController = null;
            s_CachedCamera = null;
            s_CachedMotionState = null;
            s_CachedTransform = null;
            s_CachedHdCamData = null;
            s_CachedDlssSettings = null;
            s_CachedWorld = null;
            s_CachedToolSystem = null;
            s_LastSyncedVersion = -1;
            s_LastSyncedUpscaler = UpscalerName.None;
        }

        private static ToolSystem GetCachedToolSystem()
        {
            try
            {
                var world = World.DefaultGameObjectInjectionWorld;
                if (world == null || !world.IsCreated)
                {
                    s_CachedWorld = null;
                    s_CachedToolSystem = null;
                    return null;
                }
                if (!ReferenceEquals(world, s_CachedWorld) || s_CachedToolSystem == null)
                {
                    s_CachedWorld = world;
                    s_CachedToolSystem = world.GetExistingSystemManaged<ToolSystem>();
                }
                return s_CachedToolSystem;
            }
            catch
            {
                return null;
            }
        }

        private static void EnsureControllerCached(TNDUpscaler controller)
        {
            if (ReferenceEquals(s_CachedController, controller))
                return;

            s_CachedController = controller;
            s_ActiveController = new WeakReference<TNDUpscaler>(controller);
            s_CachedCamera = controller.GetComponent<Camera>();
            s_CachedMotionState = s_CachedCamera != null ? s_CameraMotion.GetOrCreateValue(s_CachedCamera) : null;
            s_CachedTransform = s_CachedCamera != null ? s_CachedCamera.transform : null;
            s_CachedHdCamData = controller.GetComponent<HDAdditionalCameraData>();
            s_CachedDlssSettings = null;
            s_LastSyncedVersion = -1;
            s_LastSyncedUpscaler = UpscalerName.None;
        }

        private static float GetCustomScalePercent()
        {
            float pct = Mod.Options?.CustomScalePercent ?? 75f;
            return Mathf.Clamp(pct, 50f, 100f);
        }

        private static void UpscalerManagerApplyPostfix(
            Camera camera,
            Game.Settings.GraphicsSettings.Upscaler upscaler,
            Game.Settings.GraphicsSettings.UpscalerQuality quality)
        {
            try
            {
                s_LastGameQuality = ConvertGameQuality(quality);
                if (camera == null)
                    return;

                var controller = camera.GetComponent<TNDUpscaler>();
                if (controller == null || !controller.isActiveAndEnabled)
                {
                    ActiveUpscaler = UpscalerName.None;
                    SelectedUpscaler = UpscalerName.None;
                    ActiveQuality = UpscalerQuality.Off;
                    var options = Mod.Options;
                    SyncFrameQueueGuard(UpscalerName.None, options);
                    SyncFrameGenMotionBlurGuard(options);
                    RestoreMipBias(camera.GetComponent<HDAdditionalCameraData>());
                    return;
                }

                EnsureControllerCached(controller);
                SyncController(controller, forceSync: true);
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "UpscalerManagerApplyPostfix failed");
            }
        }

        private static void ControllerUpdatePrefix(UpscalerController_HDRP __instance)
        {
            if (!(__instance is TNDUpscaler controller) || !controller.isActiveAndEnabled)
                return;

            try
            {
                // 延迟安全释放已排队的旧 DLSS4Context（修复 TND DestroyFeature 主线程立刻 FreeHGlobal 导致的渲染线程 Use-After-Free）
                DLSS4PresetPatch.PumpDeferredDisposals(forceAll: false);

                // 监控进入存档后的虚拟纹理/着色器预热进度，弹出原生进度条并短暂停顿插帧加速预热
                WarmupProgressMonitor.Update();

                // NVIDIA Streamline DLSS-G 优先在 GameManager.Update Prefix（鼠标输入采样前）触发 Reflex Sleep + SimulationStart；
                // 此处保留同帧去重回退调用，确保异常场景下仍能正常推进 Reflex。
                NotifyPreInputFrameStart(Mod.Options);

                EnsureControllerCached(controller);
                SyncController(controller, forceSync: false);
            }
            catch (Exception ex)
            {
                if (!s_RuntimeErrorLogged)
                {
                    s_RuntimeErrorLogged = true;
                    PatchLog.Warn(ex, "UpscalerRuntimePatch.ControllerUpdatePrefix failed");
                }
            }
        }

        private static void ControllerUpdatePostfix(UpscalerController_HDRP __instance)
        {
            var options = Mod.Options;
            if (options == null || options.ScaleMode != ScaleOverrideMode.CustomScale)
                return;
            if (!(__instance is TNDUpscaler controller) || !controller.isActiveAndEnabled)
                return;

            if (s_QualityMode(controller) == UpscalerQuality.Custom)
            {
                DynamicResolutionHandler.SetDynamicResScaler(s_CustomScalerCallback, DynamicResScalePolicyType.ReturnsPercentage);
                DynamicResolutionHandler.SetActiveDynamicScalerSlot(DynamicResScalerSlot.User);
            }
        }

        private static void ControllerOnDisablePostfix(UpscalerController_HDRP __instance)
        {
            if (__instance == null)
                return;
            try
            {
                RestoreMipBias(ReferenceEquals(__instance, s_CachedController) ? s_CachedHdCamData : __instance.GetComponent<HDAdditionalCameraData>());
                var options = Mod.Options;
                SyncFrameQueueGuard(UpscalerName.None, options);
                SyncFrameGenMotionBlurGuard(options);
                if (ReferenceEquals(__instance, s_CachedController))
                    ClearControllerCache();
                ActiveUpscaler = UpscalerName.None;
                ActiveQuality = UpscalerQuality.Off;
            }
            catch
            {
            }
        }

        private static void SyncController(TNDUpscaler controller, bool forceSync)
        {
            var options = Mod.Options;
            if (options == null)
                return;

            var active = controller.GetActiveUpscaler();
            var selected = controller.GetSelectedUpscaler();
            var effective = active != UpscalerName.None ? active : selected;

            // 稳态帧快路径：选项版本号与当前超分器未变化时，跳过所有配置/反射/UI生命周期同步，只做轻量化镜头切镜检测
            bool needFullSync = forceSync
                || options.ConfigVersion != s_LastSyncedVersion
                || effective != s_LastSyncedUpscaler;

            if (needFullSync)
            {
                bool wantFgCapture = FrameGenNative.IsLoaded
                    && !options.UpscalerOnlyMode
                    && options.FgEnabled
                    && options.FgBackend != FgBackendChoice.Off;
                FrameGenCaptureHost.SyncLifecycle(wantFgCapture);

                // 1. 缩放档位覆盖（FollowGame / NativeAA / CustomScale）
                SyncQualityMode(controller, options);

                // 2. 锐化强度覆盖 + DLSS 4.5 零冗余直出优化（自动跳过 _DLSSOutput 40MB HDR UAV 与外部 RCAS Pass）
                if (effective == UpscalerName.DLSS4 && options.OptimizeDlss4Pipeline)
                {
                    controller.SetSharpening(false);
                }
                else if (options.OverrideSharpening)
                {
                    controller.SetSharpening(options.EnableSharpening);
                    controller.SetSharpness(Mathf.Clamp01(options.Sharpness));
                }

                // 3. Auto-Reactive Mask 控制与参数调优
                SyncAutoReactive(controller, effective, options);

                // 4. 材质 Mip Bias 偏移
                SyncMipBias(s_CachedHdCamData, options.MipBiasOffset);

                // 5. DX11 帧队列深度低延迟保护（FSR 4 或任一插帧后端运行时均收紧至 1 帧，消除 1–2 帧渲染线程堆积迟滞）
                SyncFrameQueueGuard(effective, options);

                // 5b. 插帧抗模糊守护（插帧激活期间临时抑制 HDRP 相机动态模糊，防止镜头平移时先糊一遍再进光流导致双重糊屏）
                SyncFrameGenMotionBlurGuard(options);

                // 6. DLSS 4.5 预设热重载同步
                if (effective == UpscalerName.DLSS4)
                {
                    SyncDlss4Presets(controller, options, forceSync);
                }

                // 7. 刷新状态快照
                ActiveUpscaler = active;
                SelectedUpscaler = selected;
                ActiveQuality = controller.GetQuality();
                ActiveAutoReactive = controller.GetAutoReactive();
                ActiveSharpening = controller.GetSharpening();
                ActiveSharpness = controller.GetSharpness();

                s_LastSyncedVersion = options.ConfigVersion;
                s_LastSyncedUpscaler = effective;
            }

            // 每帧仅保留轻量化镜头瞬移检测（使用缓存 Transform + 平方距离，零 Sqrt / 零 GetComponent）
            if (options.ResetHistoryOnCameraCut || s_PendingHistoryReset)
            {
                CheckCameraDiscontinuity(controller, options);
            }

            // DLSS4 档位守卫：若安全网检测到 NativeAA 子矩形错配，立即调度一次干净热重建
            if (effective == UpscalerName.DLSS4 && DLSS4PresetPatch.NeedsQualityRecoveryRestart)
            {
                SyncDlss4Presets(controller, options, forceCheck: true);
            }
        }

        private static void SyncQualityMode(TNDUpscaler controller, UpscalerSettings options)
        {
            switch (options.ScaleMode)
            {
                case ScaleOverrideMode.NativeAA:
                    if (controller.GetQuality() != UpscalerQuality.NativeAA)
                    {
                        controller.SetQuality(UpscalerQuality.NativeAA);
                        s_QualityOverridden = true;
                        if (options.DiagnosticLogging)
                            PatchLog.Info("ScaleMode -> NativeAA (100%)");
                    }
                    break;

                case ScaleOverrideMode.CustomScale:
                    if (controller.GetQuality() != UpscalerQuality.Custom)
                    {
                        controller.SetQuality(UpscalerQuality.Custom);
                        s_QualityOverridden = true;
                        if (options.DiagnosticLogging)
                            PatchLog.Info($"ScaleMode -> Custom ({options.CustomScalePercent:0}%)");
                    }
                    break;

                case ScaleOverrideMode.FollowGame:
                default:
                    if (s_QualityOverridden)
                    {
                        var desired = ReadCurrentGameQuality();
                        controller.SetQuality(desired);
                        s_QualityOverridden = false;
                        if (options.DiagnosticLogging)
                            PatchLog.Info($"ScaleMode -> FollowGame ({desired})");
                    }
                    break;
            }
        }

        private static void SyncAutoReactive(TNDUpscaler controller, UpscalerName effectiveUpscaler, UpscalerSettings options)
        {
            if (options.AutoReactive == AutoReactiveMode.FollowGame)
                return;

            bool enable;
            switch (options.AutoReactive)
            {
                case AutoReactiveMode.ForceOn:
                    enable = true;
                    break;
                case AutoReactiveMode.ForceOff:
                    enable = false;
                    break;
                case AutoReactiveMode.AutoByUpscaler:
                default:
                    // DLSS 4.5 自身具抗闪模型，开通用 Auto-Reactive 易引起玻璃/透明抖动且浪费额外全屏 pass；
                    // FSR 4 / FSR 3 / XeSS 3 需要 Auto-Reactive 压制水面与透明物体拖影。
                    enable = effectiveUpscaler != UpscalerName.DLSS4;
                    break;
            }

            if (controller.GetAutoReactive() != enable)
            {
                controller.SetAutoReactive(enable);
                if (options.DiagnosticLogging)
                    PatchLog.Info($"AutoReactiveMask -> {(enable ? "ON" : "OFF")} (upscaler={effectiveUpscaler}, mode={options.AutoReactive})");
            }

            if (enable)
            {
                var reactive = s_AutoReactiveSettings(controller);
                reactive.scale = Mathf.Clamp01(options.ReactiveScale);
                reactive.cutoffThreshold = Mathf.Clamp(options.ReactiveCutoff, 0f, 0.5f);
                reactive.binaryValue = Mathf.Clamp01(options.ReactiveBinaryValue);
                if (reactive.flags == 0)
                {
                    reactive.flags = AutoReactiveSettings.Default.flags;
                }
                s_AutoReactiveSettings(controller) = reactive;
            }
        }

        private static void SyncMipBias(HDAdditionalCameraData hdCamData, float offset)
        {
            if (hdCamData == null)
                return;

            var backup = s_MipBiasBackups.GetOrCreateValue(hdCamData);
            if (!backup.Initialized)
            {
                backup.OriginalMipBias = hdCamData.materialMipBias;
                backup.Initialized = true;
            }

            float target = backup.OriginalMipBias + Mathf.Clamp(offset, -1.5f, 1.0f);
            if (Mathf.Abs(hdCamData.materialMipBias - target) > 0.001f)
            {
                hdCamData.materialMipBias = target;
            }
        }

        private static void RestoreMipBias(HDAdditionalCameraData hdCamData)
        {
            if (hdCamData == null)
                return;

            if (s_MipBiasBackups.TryGetValue(hdCamData, out var backup) && backup.Initialized)
            {
                hdCamData.materialMipBias = backup.OriginalMipBias;
                backup.Initialized = false;
            }
        }

        private static void CheckCameraDiscontinuity(TNDUpscaler controller, UpscalerSettings options)
        {
            if (s_PendingHistoryReset)
            {
                s_PendingHistoryReset = false;
                s_PendingFrameGenReset = true;
                controller.ResetCamera();
                CameraCutResets++;
                return;
            }

            var cam = s_CachedCamera;
            var tf = s_CachedTransform;
            if (cam == null || tf == null)
                return;

            var state = s_CachedMotionState ?? (s_CachedMotionState = s_CameraMotion.GetOrCreateValue(cam));
            Vector3 pos = tf.position;
            Vector3 fwd = tf.forward;
            float fov = cam.fieldOfView;

            // 检测 InfoView（热力图/交通/地价）、地下管网模式与游戏模式（拍照/编辑器/主菜单）瞬切
            var toolSys = GetCachedToolSystem();
            object infoview = null;
            bool underground = false;
            if (toolSys != null)
            {
                infoview = toolSys.activeInfoview;
                var activeTool = toolSys.activeTool;
                underground = activeTool != null && activeTool.requireUnderground;
            }
            Game.GameMode gameMode = GameManager.instance != null ? GameManager.instance.gameMode : Game.GameMode.None;

            if (!state.HasPrevious)
            {
                state.PrevPos = pos;
                state.PrevForward = fwd;
                state.PrevFov = fov;
                state.PrevInfoview = infoview;
                state.PrevUnderground = underground;
                state.PrevGameMode = gameMode;
                state.HasPrevious = true;
                return;
            }

            Vector3 delta = pos - state.PrevPos;
            float distSq = delta.sqrMagnitude;
            float threshold = Mathf.Max(10f, options.CameraCutDistance);
            bool teleported = distSq >= threshold * threshold;
            // 原地 >60° 单帧瞬转（即使位移 <5m）也视为硬切镜；平滑鼠标拖动一般每帧仅 1~15°
            bool snappedView = !teleported && Vector3.Dot(fwd, state.PrevForward) < 0.5f;
            bool fovJump = Mathf.Abs(fov - state.PrevFov) > 5f;
            bool overlayCut = !ReferenceEquals(infoview, state.PrevInfoview)
                || underground != state.PrevUnderground
                || gameMode != state.PrevGameMode;

            if (teleported || snappedView || fovJump || overlayCut)
            {
                s_PendingFrameGenReset = true;
                controller.ResetCamera();
                CameraCutResets++;
                if (options.DiagnosticLogging)
                {
                    PatchLog.Info($"View-cut history reset: teleport={teleported}, snap={snappedView}, fovJump={fovJump}, overlayCut={overlayCut} (dist={Mathf.Sqrt(distSq):0.1}m, fov={fov:0.0})");
                }
            }

            state.PrevPos = pos;
            state.PrevForward = fwd;
            state.PrevFov = fov;
            state.PrevInfoview = infoview;
            state.PrevUnderground = underground;
            state.PrevGameMode = gameMode;
        }

        private static void SyncFrameQueueGuard(UpscalerName effectiveUpscaler, UpscalerSettings options)
        {
            // 当帧生成（AMD FSR FG 或 NVIDIA DLSS-G）运行时，队列深度与帧节奏完全由原生桥接和 FG SDK 自主管理，
            // 绝不再动态压低 Unity QualitySettings.maxQueuedFrames，避免触发 Unity DXGI WaitableObject 双重扣减死锁或与多帧队列冲突。
            bool fgActive = IsFrameGenRunningNow(options);
            bool wantFsr4Guard = EnvironmentProbe.IsDirect3D11
                && options != null
                && options.Fsr4LimitQueuedFrames
                && effectiveUpscaler == UpscalerName.FSR4
                && !fgActive;

            if (wantFsr4Guard)
            {
                if (!s_QueuedFramesClamped)
                {
                    s_SavedMaxQueuedFrames = QualitySettings.maxQueuedFrames;
                    s_QueuedFramesClamped = true;
                }

                if (QualitySettings.maxQueuedFrames != 1)
                {
                    QualitySettings.maxQueuedFrames = 1;
                    PatchLog.Info($"FSR4 + DX11 queue guard: clamped QualitySettings.maxQueuedFrames from {s_SavedMaxQueuedFrames} to 1");
                }
            }
            else
            {
                RestoreQueuedFramesIfNeeded();
            }
        }

        private static void SyncFrameGenMotionBlurGuard(UpscalerSettings options)
        {
            if (IsFrameGenRunningNow(options))
            {
                try
                {
                    var mb = s_MotionBlurComponentField?.GetValue(null) as MotionBlur;
                    if (mb != null && (!mb.intensity.overrideState || mb.intensity.value > 0.001f))
                    {
                        mb.intensity.value = 0f;
                        mb.intensity.overrideState = true;
                        if (!s_MotionBlurSuppressed)
                        {
                            s_MotionBlurSuppressed = true;
                            PatchLog.Info("FrameGen anti-blur guard: suppressed HDRP camera MotionBlur while Frame Generation is active");
                        }
                    }
                }
                catch
                {
                }
            }
            else
            {
                RestoreMotionBlurIfNeeded();
            }
        }

        private static void RestoreMotionBlurIfNeeded()
        {
            if (!s_MotionBlurSuppressed)
                return;
            s_MotionBlurSuppressed = false;
            try
            {
                var mbSetting = SharedSettings.instance?.graphics?.GetQualitySetting<MotionBlurQualitySettings>();
                if (mbSetting != null)
                {
                    mbSetting.Apply();
                    PatchLog.Info("FrameGen anti-blur guard released: restored CS2 MotionBlur setting");
                    return;
                }
                var mb = s_MotionBlurComponentField?.GetValue(null) as MotionBlur;
                if (mb != null)
                    mb.intensity.overrideState = false;
            }
            catch
            {
            }
        }

        private static void RestoreQueuedFramesIfNeeded()
        {
            if (!s_QueuedFramesClamped)
                return;

            int restore = s_SavedMaxQueuedFrames;
            try
            {
                var graphics = SharedSettings.instance?.graphics;
                if (graphics != null && graphics.maxFrameLatency > 0)
                    restore = graphics.maxFrameLatency;
            }
            catch
            {
            }

            if (restore > 0 && QualitySettings.maxQueuedFrames != restore)
            {
                QualitySettings.maxQueuedFrames = restore;
                PatchLog.Info($"Frame queue guard released: restored QualitySettings.maxQueuedFrames to {restore}");
            }

            s_QueuedFramesClamped = false;
            s_SavedMaxQueuedFrames = -1;
        }

        private static void SyncDlss4Presets(TNDUpscaler controller, UpscalerSettings options, bool forceCheck)
        {
            var settings = EnsureDlss4SettingsRegistered(controller);
            if (settings == null)
                return;

            var targetPresets = default(DLSS4UnityPlugin.RenderPresets);
            DLSS4PresetPatch.ApplyPresetChoice(ref targetPresets, options.DlssPreset);

            bool presetsChanged = !settings.renderPresets.ValueEquals(in targetPresets);
            if (presetsChanged)
            {
                settings.renderPresets = targetPresets;
                if (options.DiagnosticLogging || forceCheck)
                {
                    PatchLog.Info($"Updated DLSS4UpscalerSettings.renderPresets -> {options.DlssPreset} (hot restart scheduled)");
                }
                return;
            }

            // 当玩家切换 CS2 超分档位（如 Quality <-> Performance / NativeAA）或触发安全网恢复时，
            // 由于 HDRP DLSSPass.CanFitInput 会复用旧的 maxRenderSize 上下文不主动重建，这里触发一次干净热重建以同步真实 PerfQuality。
            if (options.FixDlssQualityMapping && DLSS4PresetPatch.FeatureInitCount > 0)
            {
                var desiredQuality = GetEffectiveTargetQuality();
                var expectedPerf = DLSS4PresetPatch.ComputeMappedQuality(
                    desiredQuality,
                    options.CustomScalePercent,
                    0u,
                    0u,
                    DLSS4PresetPatch.LastAppliedQuality);
                bool qualityMismatch = (expectedPerf != DLSS4PresetPatch.LastAppliedQuality)
                    || DLSS4PresetPatch.NeedsQualityRecoveryRestart;
                int nowFrame = Time.frameCount;
                if (qualityMismatch && (nowFrame - s_LastDlssQualityRestartFrame) >= 30)
                {
                    s_LastDlssQualityRestartFrame = nowFrame;
                    DLSS4PresetPatch.NeedsQualityRecoveryRestart = false;
                    var sentinel = settings.renderPresets;
                    sentinel.quality = (sentinel.quality == DLSS4UnityPlugin.RenderPreset.PresetF)
                        ? DLSS4UnityPlugin.RenderPreset.Default
                        : DLSS4UnityPlugin.RenderPreset.PresetF;
                    s_DlssPrevPresets(settings) = sentinel;
                    PatchLog.Info($"DLSS4 quality sync: {DLSS4PresetPatch.LastAppliedQuality} -> {expectedPerf} (realQuality={desiredQuality}; hot restart scheduled)");
                }
            }
        }

        /// <summary>
        /// 返回当前真正生效的 <see cref="UpscalerQuality"/>（综合 Mod 的缩放覆盖模式、活动控制器档位与 CS2 原生图形设置），
        /// 供 <see cref="DLSS4PresetPatch"/> 准确映射 NGX <c>PerfQuality</c>，绝不把首帧全分辨率 <c>maxRenderSize</c> 误判为 NativeAA。
        /// </summary>
        internal static UpscalerQuality GetEffectiveTargetQuality()
        {
            var options = Mod.Options;
            if (options != null)
            {
                if (options.ScaleMode == ScaleOverrideMode.NativeAA)
                    return UpscalerQuality.NativeAA;
                if (options.ScaleMode == ScaleOverrideMode.CustomScale)
                    return UpscalerQuality.Custom;
            }

            if (s_CachedController != null && s_CachedController.isActiveAndEnabled)
            {
                var q = s_CachedController.GetQuality();
                if (q != UpscalerQuality.Off)
                    return q;
            }

            return ReadCurrentGameQuality();
        }

        /// <summary>
        /// 确保 <c>TNDUpscaler.upscalerSettings</c> 中已注册 <c>DLSS4UpscalerSettings</c> 实例。
        /// TND 默认列表为空，导致 <c>UpscalerContext.Initialize</c> 每次创建临时设置且不回存，
        /// 使 <c>CUpdateSettingsCaches()</c> 无法跟踪 <c>_prevRenderPresets</c>。
        /// 注册后修改 <c>renderPresets</c> 即可安全触发且仅触发一次热重启。
        /// </summary>
        private static DLSS4UpscalerSettings EnsureDlss4SettingsRegistered(TNDUpscaler controller)
        {
            if (s_CachedDlssSettings != null)
                return s_CachedDlssSettings;

            var existing = controller.GetUpscalerSettings<DLSS4UpscalerSettings>(UpscalerName.DLSS4);
            if (existing != null)
            {
                s_CachedDlssSettings = existing;
                return existing;
            }

            var plugin = UpscalerPluginRegistry.FindUpscalerPlugin(UpscalerName.DLSS4);
            if (plugin == null || s_UpscalerSettingsField == null || s_SettingsPairType == null)
                return null;

            // 如果 DLSS4Upscaler 已经运行，直接复用它当前持有的 Settings 对象，避免热重启失效
            DLSS4UpscalerSettings liveSettings = null;
            var context = s_UpscalerContextProp?.GetValue(controller) as UpscalerContext;
            if (context?.ActiveUpscaler is DLSS4Upscaler activeDlss && s_DlssSettingsProp != null)
            {
                liveSettings = s_DlssSettingsProp.GetValue(activeDlss) as DLSS4UpscalerSettings;
            }

            if (liveSettings == null)
            {
                liveSettings = plugin.CreateSettings() as DLSS4UpscalerSettings ?? new DLSS4UpscalerSettings();
            }

            liveSettings.UpdateCachedValues();

            if (s_UpscalerSettingsField.GetValue(controller) is IList list)
            {
                var pair = Activator.CreateInstance(s_SettingsPairType);
                s_SettingsPairType.GetField("identifier", BindingFlags.Public | BindingFlags.Instance)?.SetValue(pair, plugin.Identifier);
                s_SettingsPairType.GetField("settings", BindingFlags.Public | BindingFlags.Instance)?.SetValue(pair, liveSettings);
                list.Add(pair);
            }

            s_CachedDlssSettings = liveSettings;
            return liveSettings;
        }

        private static UpscalerQuality ReadCurrentGameQuality()
        {
            try
            {
                var graphics = SharedSettings.instance?.graphics;
                if (graphics != null)
                    return ConvertGameQuality(graphics.upscalerQuality);
            }
            catch
            {
            }
            return s_LastGameQuality != UpscalerQuality.Off ? s_LastGameQuality : UpscalerQuality.Quality;
        }

        internal static UpscalerQuality ConvertGameQuality(Game.Settings.GraphicsSettings.UpscalerQuality quality)
        {
            switch (quality)
            {
                case Game.Settings.GraphicsSettings.UpscalerQuality.UltraQuality:
                    return UpscalerQuality.UltraQuality;
                case Game.Settings.GraphicsSettings.UpscalerQuality.Quality:
                    return UpscalerQuality.Quality;
                case Game.Settings.GraphicsSettings.UpscalerQuality.Balanced:
                    return UpscalerQuality.Balanced;
                case Game.Settings.GraphicsSettings.UpscalerQuality.Performance:
                    return UpscalerQuality.Performance;
                case Game.Settings.GraphicsSettings.UpscalerQuality.UltraPerformance:
                    return UpscalerQuality.UltraPerformance;
                default:
                    return UpscalerQuality.Quality;
            }
        }

        private sealed class CameraMotionState
        {
            public bool HasPrevious;

            public Vector3 PrevPos;

            public Vector3 PrevForward;

            public float PrevFov;

            public object PrevInfoview;

            public bool PrevUnderground;

            public Game.GameMode PrevGameMode;
        }

        private sealed class MipBiasBackup
        {
            public bool Initialized;

            public float OriginalMipBias;
        }
    }
}
