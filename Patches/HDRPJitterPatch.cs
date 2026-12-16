using System;
using System.Linq.Expressions;
using System.Reflection;
using HarmonyLib;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.HighDefinition;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 修复 Unity 2022.3 HDRP 在超分（DLSS 4.5 / FSR 4 / FSR 3 / XeSS 3）下的两个核心抖动缺陷：
    /// <list type="number">
    /// <item>相位周期硬编码为 8（<c>++taaFrameIndex >= 8</c>），未按缩放比扩展至官方规范的
    /// <c>ceil(8 * (displayWidth / renderWidth)^2)</c>（例如 Quality=18, Balanced=24, Performance=32）。</item>
    /// <item>将 <c>Halton(2,3) - 0.5</c> 额外乘以 <c>0.5f</c>，使抖动幅度被腰斩到 <c>[-0.25, +0.25]</c> 渲染像素，
    /// 造成像素网格内部欠采样、薄线条闪烁与纹理锐度下降。</item>
    /// </list>
    /// <para>
    /// 仅在 <c>HDCamera.IsDLSSEnabled()</c>（所有 TND 超分器均经此路径）时生效，
    /// 关闭超分使用原生 TAA 时完全走原版路径，不产生副作用。
    /// </para>
    /// </summary>
    internal static class HDRPJitterPatch
    {
        private const int kMaxHaltonPhases = 256;

        // 预计算 Halton(2,3) 查表（索引 1..256），消除每帧循环基数反转开销
        private static readonly float[] s_Halton2 = BuildHaltonTable(2, kMaxHaltonPhases);

        private static readonly float[] s_Halton3 = BuildHaltonTable(3, kMaxHaltonPhases);

        private static AccessTools.FieldRef<HDCamera, uint> s_CameraFrameCount;

        private static AccessTools.FieldRef<HDCamera, Rect> s_FinalViewport;

        private static Func<HDCamera, bool> s_IsDLSSEnabled;

        private static Func<HDCamera, bool> s_IsXrEnabled;

        private static bool s_RuntimeErrorLogged;

        internal static Func<bool> FixEnabled = null;

        internal static Func<float> AmplitudeGetter = null;

        public static bool Applied { get; private set; }

        public static int LastRenderWidth { get; private set; }

        public static int LastRenderHeight { get; private set; }

        public static int LastDisplayWidth { get; private set; }

        public static int LastDisplayHeight { get; private set; }

        public static int LastPhaseCount { get; private set; }

        public static float LastAmplitude { get; private set; }

        public static long FixedFrames { get; private set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            s_RuntimeErrorLogged = false;

            var target = AccessTools.Method(typeof(HDCamera), "GetJitteredProjectionMatrix", new[] { typeof(Matrix4x4) });
            var isDlssMethod = AccessTools.Method(typeof(HDCamera), "IsDLSSEnabled", Type.EmptyTypes);
            var xrGetter = AccessTools.PropertyGetter(typeof(HDCamera), "xr");
            var frameCountField = AccessTools.Field(typeof(HDCamera), "cameraFrameCount");
            var viewportField = AccessTools.Field(typeof(HDCamera), "finalViewport");

            if (target == null || isDlssMethod == null || frameCountField == null || viewportField == null)
            {
                PatchLog.Warn("HDRPJitterPatch: required HDCamera members not found; jitter fix skipped");
                return false;
            }

            s_CameraFrameCount = AccessTools.FieldRefAccess<HDCamera, uint>(frameCountField);
            s_FinalViewport = AccessTools.FieldRefAccess<HDCamera, Rect>(viewportField);
            s_IsDLSSEnabled = (Func<HDCamera, bool>)Delegate.CreateDelegate(typeof(Func<HDCamera, bool>), isDlssMethod);
            s_IsXrEnabled = BuildXrEnabledDelegate(xrGetter);

            harmony.Patch(target, prefix: new HarmonyMethod(typeof(HDRPJitterPatch), nameof(Prefix)));
            Applied = true;
            PatchLog.Info("HDRPJitterPatch: patched HDCamera.GetJitteredProjectionMatrix");
            return true;
        }

        internal static bool Prefix(HDCamera __instance, Matrix4x4 origProj, ref Matrix4x4 __result)
        {
            if (__instance == null)
                return true;

            var options = Mod.Options;
            bool enabled = FixEnabled != null ? FixEnabled() : (options == null || options.FixHdrpJitter);
            if (!enabled)
                return true;

            try
            {
                if (!s_IsDLSSEnabled(__instance))
                    return true;

                // 保留 HDRP 原生的 XR 与 FrameDebugger 零抖动保护
                if (s_IsXrEnabled != null && s_IsXrEnabled(__instance))
                {
                    if (UnityEngine.Rendering.GraphicsSettings.currentRenderPipeline is HDRenderPipelineAsset asset
                        && !asset.currentPlatformRenderPipelineSettings.xrSettings.cameraJitter)
                    {
                        __instance.taaJitter = Vector4.zero;
                        __result = origProj;
                        return false;
                    }
                }

                if (FrameDebugger.enabled)
                {
                    __instance.taaJitter = Vector4.zero;
                    __result = origProj;
                    return false;
                }

                int renderW = Math.Max(__instance.actualWidth, 1);
                int renderH = Math.Max(__instance.actualHeight, 1);

                Rect vp = s_FinalViewport(__instance);
                int displayW = vp.width > 0f ? Mathf.RoundToInt(vp.width) : DynamicResolutionHandler.instance.finalViewport.x;
                int displayH = vp.height > 0f ? Mathf.RoundToInt(vp.height) : DynamicResolutionHandler.instance.finalViewport.y;
                if (displayW <= 0) displayW = renderW;
                if (displayH <= 0) displayH = renderH;

                int phaseCount = ComputePhaseCount(renderW, displayW);
                float rawAmp = AmplitudeGetter != null ? AmplitudeGetter() : (options != null ? options.JitterAmplitude : 1.0f);
                float amplitude = Mathf.Clamp(rawAmp, 0.25f, 1.0f);
                uint frameIndex = s_CameraFrameCount(__instance);

                ComputeHaltonJitter(frameIndex, phaseCount, amplitude, out float jitterX, out float jitterY);
                __instance.taaJitter = new Vector4(jitterX, jitterY, jitterX / renderW, jitterY / renderH);

                var cam = __instance.camera;
                if (cam != null && cam.cameraType == CameraType.Game)
                {
                    LastRenderWidth = renderW;
                    LastRenderHeight = renderH;
                    LastDisplayWidth = displayW;
                    LastDisplayHeight = displayH;
                    LastPhaseCount = phaseCount;
                    LastAmplitude = amplitude;
                    FixedFrames++;
                }

                __result = BuildJitteredProjection(__instance, cam, origProj, jitterX, jitterY, renderW, renderH);
                return false;
            }
            catch (Exception ex)
            {
                if (!s_RuntimeErrorLogged)
                {
                    s_RuntimeErrorLogged = true;
                    PatchLog.Warn(ex, "HDRPJitterPatch failed at runtime, falling back to vanilla jitter");
                }
                return true;
            }
        }

        /// <summary>
        /// 按 NVIDIA DLSS SDK / AMD FidelityFX FSR 3/4 官方公式计算 Halton 相位长度：
        /// <c>ceil(8 * (displayWidth / renderWidth)^2)</c>，下限 8，上限 256。
        /// </summary>
        internal static int ComputePhaseCount(int renderWidth, int displayWidth)
        {
            if (renderWidth <= 0 || displayWidth <= renderWidth)
                return 8;
            float scale = (float)displayWidth / (float)renderWidth;
            return Mathf.Clamp(Mathf.CeilToInt(8f * scale * scale), 8, 256);
        }

        /// <summary>
        /// 计算第 <paramref name="frameIndex"/> 帧对应的 Halton(2,3) 抖动偏移（单位：渲染像素）。
        /// 当 <paramref name="amplitude"/> == 1.0 时输出严格落在 <c>[-0.5, +0.5]</c>；
        /// 当为 0.5 时退化为原版 HDRP 的半幅抖动。
        /// </summary>
        internal static void ComputeHaltonJitter(uint frameIndex, int phaseCount, float amplitude, out float jitterX, out float jitterY)
        {
            int safePhase = Math.Max(1, Math.Min(phaseCount, kMaxHaltonPhases));
            int haltonIndex = (int)(frameIndex % (uint)safePhase) + 1;
            jitterX = s_Halton2[haltonIndex] * amplitude;
            jitterY = s_Halton3[haltonIndex] * amplitude;
        }

        internal static Matrix4x4 ApplyPerspectiveJitterFast(in Matrix4x4 origProj, float jitterX, float jitterY, int renderW, int renderH)
        {
            Matrix4x4 m = origProj;
            m.m02 += (2.0f * jitterX) / renderW;
            m.m12 += (2.0f * jitterY) / renderH;
            return m;
        }

        private static Matrix4x4 BuildJitteredProjection(HDCamera hdCamera, Camera cam, Matrix4x4 origProj, float jitterX, float jitterY, int renderW, int renderH)
        {
            if (cam != null && cam.orthographic)
            {
                float orthoHeight = cam.orthographicSize;
                float orthoWidth = orthoHeight * cam.aspect;
                float shiftX = jitterX * (orthoWidth / (0.5f * renderW));
                float shiftY = jitterY * (orthoHeight / (0.5f * renderH));
                return Matrix4x4.Ortho(
                    shiftX - orthoWidth,
                    shiftX + orthoWidth,
                    shiftY - orthoHeight,
                    shiftY + orthoHeight,
                    cam.nearClipPlane,
                    cam.farClipPlane);
            }

            // 标准透视投影快路径（等价于偏移 Frustum 左右/上下平面后再构造 Matrix4x4.Frustum，省去 decomposeProjection + Frustum 除法开销）
            if (origProj.m33 == 0f && Math.Abs(origProj.m32 + 1f) < 1e-5f && origProj.m01 == 0f && origProj.m10 == 0f)
            {
                return ApplyPerspectiveJitterFast(in origProj, jitterX, jitterY, renderW, renderH);
            }

            FrustumPlanes planes = origProj.decomposeProjection;
            float frustumHeight = Math.Abs(planes.top) + Math.Abs(planes.bottom);
            float frustumWidth = Math.Abs(planes.left) + Math.Abs(planes.right);
            float dx = jitterX * frustumWidth / renderW;
            float dy = jitterY * frustumHeight / renderH;
            planes.left += dx;
            planes.right += dx;
            planes.top += dy;
            planes.bottom += dy;
            if (float.IsInfinity(planes.zFar) && hdCamera.frustum.planes != null && hdCamera.frustum.planes.Length > 5)
            {
                planes.zFar = hdCamera.frustum.planes[5].distance;
            }
            return Matrix4x4.Frustum(planes);
        }

        private static float[] BuildHaltonTable(int radix, int maxPhases)
        {
            var table = new float[maxPhases + 1];
            for (int i = 1; i <= maxPhases; i++)
            {
                float result = 0f;
                float fraction = 1f / radix;
                int n = i;
                while (n > 0)
                {
                    result += (n % radix) * fraction;
                    n /= radix;
                    fraction /= radix;
                }
                table[i] = result - 0.5f;
            }
            return table;
        }

        private static Func<HDCamera, bool> BuildXrEnabledDelegate(MethodInfo xrGetter)
        {
            if (xrGetter == null)
                return null;
            var enabledGetter = AccessTools.PropertyGetter(xrGetter.ReturnType, "enabled");
            if (enabledGetter == null || enabledGetter.ReturnType != typeof(bool))
                return null;

            var param = Expression.Parameter(typeof(HDCamera), "cam");
            var xrExpr = Expression.Call(param, xrGetter);
            var notNull = Expression.NotEqual(xrExpr, Expression.Constant(null, xrGetter.ReturnType));
            var enabledExpr = Expression.Call(xrExpr, enabledGetter);
            var body = Expression.AndAlso(notNull, enabledExpr);
            return Expression.Lambda<Func<HDCamera, bool>>(body, param).Compile();
        }
    }
}
