using System;
using Colossal.IO.AssetDatabase.VirtualTexturing;
using HarmonyLib;
using TND.Upscaling.Framework;
using UnityEngine;
using UnityEngine.Rendering;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 联动 CS2 虚拟纹理（Virtual Texturing）的 <c>colossal_WorkingSetLodBias</c> 与当前超分渲染比例：
    /// 原版 HDRP 仅给普通材质施加了负向 <c>_GlobalMipBias</c>，但 CS2 的地面草坪、道路标线与建筑立面
    /// 全部走 VT，导致开启 DLSS / FSR 后路面和地形比普通模型更软更糊。
    /// 本补丁在 <see cref="TextureStreamingSystem.UpdateWorkingSetMipBias"/> 后置追加安全限幅的负向 LOD 偏移，
    /// 显著提升路面与地形纹理清晰度。
    /// </summary>
    internal static class VtMipBiasPatch
    {
        public static bool Applied { get; private set; }

        public static long AdjustedUpdates { get; private set; }

        public static float LastAppliedOffset { get; private set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            var target = AccessTools.Method(typeof(TextureStreamingSystem), nameof(TextureStreamingSystem.UpdateWorkingSetMipBias), Type.EmptyTypes);
            if (target == null)
            {
                PatchLog.Warn("VtMipBiasPatch: TextureStreamingSystem.UpdateWorkingSetMipBias not found; VT MipBias linkage skipped");
                return false;
            }

            harmony.Patch(target, postfix: new HarmonyMethod(typeof(VtMipBiasPatch), nameof(Postfix)));
            Applied = true;
            PatchLog.Info("VtMipBiasPatch: patched TextureStreamingSystem.UpdateWorkingSetMipBias");
            return true;
        }

        internal static void Postfix(TextureStreamingSystem __instance)
        {
            if (__instance == null)
                return;

            var options = Mod.Options;
            if (options != null && !options.LinkVtMipBias)
            {
                LastAppliedOffset = 0f;
                return;
            }

            if (UpscalerRuntimePatch.ActiveUpscaler == UpscalerName.None
                && UpscalerRuntimePatch.SelectedUpscaler == UpscalerName.None)
            {
                LastAppliedOffset = 0f;
                return;
            }

            int renderW = HDRPJitterPatch.LastRenderWidth;
            int displayW = HDRPJitterPatch.LastDisplayWidth;
            if (renderW <= 0 || displayW <= 0)
            {
                // 若玩家关闭了「修复 HDRP 抖动」，直接回退读取 DynamicResolutionHandler，确保 VT MipBias 独立生效
                var drh = DynamicResolutionHandler.instance;
                if (drh != null && drh.finalViewport.x > 0)
                {
                    displayW = drh.finalViewport.x;
                    renderW = drh.GetScaledSize(drh.finalViewport).x;
                }
            }

            float extra = options != null ? options.MipBiasOffset : 0f;
            float offset = ComputeVtBiasOffset(renderW, displayW, extra);
            if (Mathf.Abs(offset) < 0.001f)
            {
                LastAppliedOffset = 0f;
                return;
            }

            float workingSet = __instance.workingSetLodBias;
            if (workingSet <= 0.0001f || float.IsNaN(workingSet) || float.IsInfinity(workingSet))
                return;

            float baseLog2 = Mathf.Log(workingSet, 2f);
            Shader.SetGlobalFloat(TextureStreamingSystem.ShaderID.colossal_WorkingSetLodBias, baseLog2 + offset);
            LastAppliedOffset = offset;
            AdjustedUpdates++;
        }

        /// <summary>
        /// 按渲染比例计算保守且高效的 VT LOD 补偿（<c>0.5 * log2(renderW / displayW) + extraUserOffset</c>），
        /// 安全钳制在 <c>[-1.25, +0.50]</c>，避免虚拟纹理缓存抖动的同时让道路与草地恢复锐利。
        /// </summary>
        internal static float ComputeVtBiasOffset(int renderWidth, int displayWidth, float extraUserOffset)
        {
            float scaleBias = 0f;
            if (renderWidth > 0 && displayWidth > renderWidth)
            {
                float ratio = (float)renderWidth / (float)displayWidth;
                scaleBias = 0.5f * Mathf.Log(ratio, 2f);
            }
            return Mathf.Clamp(scaleBias + Mathf.Clamp(extraUserOffset, -1.0f, 0.5f), -1.25f, 0.50f);
        }
    }
}
