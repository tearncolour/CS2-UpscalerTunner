using System;
using Colossal.IO.AssetDatabase.VirtualTexturing;
using Colossal.PSI.Common;
using Game;
using Game.PSI;
using Game.SceneFlow;
using Game.UI.Localization;
using Unity.Entities;
using UnityEngine;
using UpscalerTuner.Patches;

namespace UpscalerTuner.FrameGen
{
    /// <summary>
    /// 进入存档后的首次虚拟纹理（Virtual Texturing）与驱动着色器预热监视器：
    /// <list type="bullet">
    /// <item>实时监控 CS2 的 <see cref="TextureStreamingSystem"/> 待烘焙材质数与忙碌流式请求；</item>
    /// <item>在游戏右下角原生通知栏弹出真实进度条（<see cref="NotificationSystem"/>），避免玩家误以为黑地皮卡死；</item>
    /// <item>预热期间临时开启 <c>boostInitRates</c> 并短暂停顿帧生成，让 GPU 全速完成虚拟纹理与着色器编译，完成后自动恢复并重置插帧历史。</item>
    /// </list>
    /// </summary>
    internal static class WarmupProgressMonitor
    {
        private const string kNotificationId = "UpscalerTuner.ShaderVtWarmup";

        // 有明确剩余 VT 材质时允许最长 180 秒（首次换 DLSS/驱动构建大存档着色器与 VT 缓存可能需 1~2 分钟）
        private const float kHardMaxWarmupSeconds = 180f;

        // 无待加载材质但仍有忙流式队列时的最长宽限期
        private const float kBusyOnlyMaxSeconds = 30f;

        // 进图后静默观察窗口：等待 ECS 批次系统把首批地形/路面 VT 材质入队，期间若无积压则不打断插帧
        private const float kInitialGraceSeconds = 2.0f;

        private const float kMinNotifyIntervalSeconds = 0.20f;

        private static GameMode s_PrevGameMode = GameMode.None;

        private static World s_CachedWorld;

        private static TextureStreamingSystem s_CachedTss;

        private static bool s_Active;

        private static bool s_WarmupWorkDetected;

        private static bool s_NotificationShown;

        private static bool s_BoostSaved;

        private static bool s_PrevBoostValue;

        private static float s_StartTime;

        private static float s_LastUpdateTime;

        private static float s_LastPushTime;

        private static int s_PeakPending;

        private static int s_LastDisplayedPct = -1;

        private static int s_QuietFrames;

        public static bool IsWarmingUp => s_Active && s_WarmupWorkDetected;

        public static bool ShouldPauseFrameGen => s_Active && s_WarmupWorkDetected && (Mod.Options?.ShowWarmupProgress ?? true);

        public static int LastProgressPercent => s_LastDisplayedPct < 0 ? 100 : s_LastDisplayedPct;

        public static void Update()
        {
            var options = Mod.Options;
            bool enabled = options == null || options.ShowWarmupProgress;

            GameMode mode = GameManager.instance != null ? GameManager.instance.gameMode : GameMode.None;
            bool inPlayableMode = mode == GameMode.Game || mode == GameMode.Editor;
            bool wasInPlayableMode = s_PrevGameMode == GameMode.Game || s_PrevGameMode == GameMode.Editor;
            s_PrevGameMode = mode;

            if (!enabled || !inPlayableMode)
            {
                if (s_Active || s_NotificationShown)
                {
                    StopAndClear(showCompleteToast: false);
                }
                return;
            }

            // 刚进入存档或编辑器：启动预热监测
            if (!wasInPlayableMode)
            {
                BeginSession();
            }

            if (!s_Active)
                return;

            float now = Time.realtimeSinceStartup;
            float elapsed = now - s_StartTime;
            float frameGap = s_LastUpdateTime > 0f ? (now - s_LastUpdateTime) : 0f;
            s_LastUpdateTime = now;

            var tss = GetTextureStreamingSystem();

            int left = 0;
            int total = 0;
            int busy = 0;
            if (tss != null)
            {
                try
                {
                    left = Math.Max(0, tss.VTMaterialsLeftToLoadCount) + Math.Max(0, tss.VTMaterialsDuplicatesToProcessCount);
                    total = Math.Max(0, tss.VTMaterialsCountAssetsCount) + Math.Max(0, tss.VTMaterialsAssetsDuplicatesCount);
                    busy = Math.Max(0, tss.busyRequestsCount);
                }
                catch
                {
                    left = 0;
                    total = 0;
                    busy = 0;
                }
            }

            if (left > s_PeakPending)
                s_PeakPending = left;

            // 仅在真正检测到未完成的虚拟纹理材质队列（left > 0）或进图首帧出现显著着色器编译卡顿（> 2.5s）时才激活预热暂停，
            // 避免把正常视野移动期间的后台瓦片流式请求（busyRequestsCount > 2）误判为长达数十秒的预热而空停插帧。
            if (left > 0 || (frameGap >= 2.5f && elapsed < 6f))
            {
                s_WarmupWorkDetected = true;
            }

            bool timedOut = elapsed >= kHardMaxWarmupSeconds || (left == 0 && elapsed >= kBusyOnlyMaxSeconds);
            bool inGraceWindow = !s_WarmupWorkDetected && elapsed < kInitialGraceSeconds;
            bool stillWorking = !timedOut && (inGraceWindow || left > 0 || (s_WarmupWorkDetected && busy > 2));

            if (!stillWorking)
            {
                s_QuietFrames++;
                // 连续 8 帧无积压后再宣布完成，防止刚读完前一批材质就闪退进度条
                if (s_QuietFrames >= 8 || timedOut)
                {
                    CompleteWarmup(elapsed);
                }
                return;
            }

            s_QuietFrames = 0;

            // 仅在检测到实际有虚拟纹理/着色器编译负载时弹出原生进度条，热启动秒进时不打扰玩家
            if (s_WarmupWorkDetected)
            {
                if (tss != null && !s_BoostSaved)
                {
                    try
                    {
                        s_PrevBoostValue = tss.boostInitRates;
                        s_BoostSaved = true;
                        tss.boostInitRates = true;
                    }
                    catch
                    {
                    }
                }

                int pct = ComputeWarmupPercent(left, total, s_PeakPending, busy, elapsed);
                if (!s_NotificationShown
                    || pct != s_LastDisplayedPct
                    || (now - s_LastPushTime) >= kMinNotifyIntervalSeconds)
                {
                    PushProgressNotification(pct, left, busy);
                }
            }
        }

        public static void Dispose()
        {
            StopAndClear(showCompleteToast: false);
            s_CachedWorld = null;
            s_CachedTss = null;
            s_PrevGameMode = GameMode.None;
        }

        internal static int ComputeWarmupPercent(int left, int total, int peakPending, int busy, float elapsedSeconds)
        {
            int denom = Math.Max(total, peakPending);
            if (denom > 0)
            {
                float materialRatio = 1f - ((float)Math.Max(0, left) / (float)denom);
                // 材质注册占 85%，剩余忙流式瓦片烘焙占最后 15%
                float busyPenalty = busy > 0 ? Math.Min(0.15f, busy * 0.015f) : 0f;
                float combined = Mathf.Clamp01(materialRatio * 0.85f + (0.15f - busyPenalty));
                return Math.Max(1, Math.Min(99, Mathf.RoundToInt(combined * 100f)));
            }

            // 仅有 busy 请求（如驱动后台着色器 / 瓦片流式烘焙）时平滑推进至 95%
            float timeRatio = Mathf.Clamp01(elapsedSeconds / kBusyOnlyMaxSeconds);
            return Math.Max(5, Math.Min(95, Mathf.RoundToInt(timeRatio * 95f)));
        }

        private static void BeginSession()
        {
            s_Active = true;
            s_WarmupWorkDetected = false;
            s_NotificationShown = false;
            s_BoostSaved = false;
            s_StartTime = Time.realtimeSinceStartup;
            s_LastUpdateTime = s_StartTime;
            s_LastPushTime = 0f;
            s_PeakPending = 0;
            s_LastDisplayedPct = -1;
            s_QuietFrames = 0;
        }

        private static void CompleteWarmup(float elapsedSeconds)
        {
            bool hadShown = s_NotificationShown;
            StopAndClear(showCompleteToast: hadShown);
            if (hadShown)
            {
                UpscalerRuntimePatch.RequestHistoryReset();
                PatchLog.Info($"WarmupProgressMonitor: shader/VT warmup finished in {elapsedSeconds:0.1}s; Frame Generation resumed with fresh history");
            }
        }

        private static void StopAndClear(bool showCompleteToast)
        {
            s_Active = false;
            s_WarmupWorkDetected = false;

            if (s_BoostSaved)
            {
                try
                {
                    var tss = GetTextureStreamingSystem();
                    if (tss != null)
                        tss.boostInitRates = s_PrevBoostValue;
                }
                catch
                {
                }
                s_BoostSaved = false;
            }

            if (s_NotificationShown)
            {
                s_NotificationShown = false;
                try
                {
                    bool zh = IsChineseLocale();
                    if (showCompleteToast)
                    {
                        string title = zh ? "UpscalerTuner 预热完成" : "UpscalerTuner Ready";
                        string text = zh
                            ? "虚拟纹理与着色器编译完成，DLSS / 插帧已自动启用"
                            : "Virtual texturing & shader warmup finished; upscaling & FrameGen active";
                        NotificationSystem.Pop(
                            kNotificationId,
                            delay: 3.0f,
                            title: new LocalizedString(null, title, null),
                            text: new LocalizedString(null, text, null),
                            progressState: ProgressState.Complete,
                            progress: 100);
                    }
                    else
                    {
                        NotificationSystem.Pop(kNotificationId, delay: 0f);
                    }
                }
                catch
                {
                }
            }

            s_LastDisplayedPct = showCompleteToast ? 100 : -1;
        }

        private static void PushProgressNotification(int pct, int left, int busy)
        {
            try
            {
                bool zh = IsChineseLocale();
                string title = zh ? "UpscalerTuner 着色器与虚拟纹理预热中" : "UpscalerTuner Shader & VT Warmup";
                string text;
                if (zh)
                {
                    text = left > 0
                        ? $"正在构建地形/路面虚拟纹理与着色器（剩余 {left} 项，进度 {pct}%），完成后自动启用插帧…"
                        : $"正在完成 GPU 虚拟纹理烘焙与着色器缓存（队列 {busy}，进度 {pct}%），请稍候…";
                }
                else
                {
                    text = left > 0
                        ? $"Warming up virtual textures & shaders ({left} remaining, {pct}%) — FrameGen auto-resumes when done..."
                        : $"Finishing GPU tile baking & shader cache ({busy} active, {pct}%)...";
                }

                NotificationSystem.Push(
                    kNotificationId,
                    title: new LocalizedString(null, title, null),
                    text: new LocalizedString(null, text, null),
                    progressState: ProgressState.Progressing,
                    progress: pct);

                s_NotificationShown = true;
                s_LastDisplayedPct = pct;
                s_LastPushTime = Time.realtimeSinceStartup;
            }
            catch
            {
            }
        }

        private static TextureStreamingSystem GetTextureStreamingSystem()
        {
            try
            {
                var world = World.DefaultGameObjectInjectionWorld;
                if (world == null || !world.IsCreated)
                {
                    s_CachedWorld = null;
                    s_CachedTss = null;
                    return null;
                }
                if (!ReferenceEquals(world, s_CachedWorld) || s_CachedTss == null)
                {
                    s_CachedWorld = world;
                    s_CachedTss = world.GetExistingSystemManaged<TextureStreamingSystem>();
                }
                return s_CachedTss;
            }
            catch
            {
                return null;
            }
        }

        private static bool IsChineseLocale()
        {
            try
            {
                string locale = GameManager.instance?.localizationManager?.activeLocaleId;
                return !string.IsNullOrEmpty(locale) && locale.StartsWith("zh", StringComparison.OrdinalIgnoreCase);
            }
            catch
            {
                return false;
            }
        }
    }
}
