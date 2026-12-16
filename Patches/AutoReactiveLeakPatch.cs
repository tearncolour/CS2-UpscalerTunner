using System;
using HarmonyLib;
using TND.Upscaling.Framework;
using TND.Upscaling.Framework.HDRP;
using UnityEngine;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 修复 TND 框架关闭 Auto-Reactive Mask 后的隐性泄露 bug：
    /// <c>AutoReactiveMaskPass.Setup()</c> 在启用时会预先分配 <c>_reactiveMask</c> RTHandle；
    /// 即使后续通过 <c>SetAutoReactive(false)</c> 关闭了该 Pass，<c>_reactiveMask</c> 也不会被释放，
    /// 导致 <c>UpscalerController_HDRP.AutoReactiveMask</c> 仍持续返回非空纹理（内含旧帧残留数据），
    /// 使 <c>DLSSContext.Execute()</c> 每帧仍执行 <c>RenderTexture.GetTemporary</c> 和 <c>MergeReactive</c> blit。
    /// <para>
    /// 修复：当控制器关闭 <c>autoGenerateReactiveMask</c> 时，让 <c>AutoReactiveMask</c> 属性返回 null。
    /// </para>
    /// </summary>
    internal static class AutoReactiveLeakPatch
    {
        private static readonly AccessTools.FieldRef<UpscalerController, bool> s_AutoGenerateReactiveMask =
            AccessTools.FieldRefAccess<UpscalerController, bool>("autoGenerateReactiveMask");

        public static bool Applied { get; private set; }

        public static long SuppressedLeaks { get; private set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            var getter = AccessTools.PropertyGetter(typeof(UpscalerController_HDRP), "AutoReactiveMask");
            if (getter == null)
            {
                PatchLog.Warn("UpscalerController_HDRP.get_AutoReactiveMask not found; auto-reactive leak fix skipped");
                return false;
            }

            harmony.Patch(getter, postfix: new HarmonyMethod(typeof(AutoReactiveLeakPatch), nameof(Postfix)));
            Applied = true;
            PatchLog.Info("AutoReactiveLeakPatch: patched UpscalerController_HDRP.get_AutoReactiveMask");
            return true;
        }

        internal static void Postfix(UpscalerController_HDRP __instance, ref Texture __result)
        {
            if (ReferenceEquals(__result, null) || ReferenceEquals(__instance, null))
                return;

            if (!s_AutoGenerateReactiveMask(__instance))
            {
                __result = null;
                SuppressedLeaks++;
            }
        }
    }
}
