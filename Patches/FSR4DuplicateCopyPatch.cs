using System;
using System.Collections.Generic;
using System.Reflection;
using System.Reflection.Emit;
using HarmonyLib;
using TND.Upscaling.FSR4;
using UnityEngine;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 修复 TND.Upscaling.FSR4.FSR4UnityPlugin.ExecuteFeature 的冗余贴图拷贝 bug：
    /// 原代码把同一个 textures.inputReactiveMask 先传给 TextureSlot.ReactiveMask(6)，
    /// 又重复传给 TextureSlot.BiasColorMask(7)。
    /// 在 DX11 下，原生 FSR4UnityPlugin.dll 会为每个非空槽位分配独立共享纹理并每帧执行一次
    /// ID3D11DeviceContext::CopyResource，但 EvaluateFeature 在 ReactiveMask 非空时完全跳过 BiasColorMask。
    /// <para>
    /// 本 Transpiler 在 slot 7 的 ldfld TextureTable::inputReactiveMask 后插入一层动态过滤调用，
    /// 开启修复时返回 null，使 SetTexture 提前返回、省去每帧一次共享纹理分配与全屏 CopyResource，
    /// 且可在游戏内随时切换以做 A/B 对比。
    /// </para>
    /// </summary>
    internal static class FSR4DuplicateCopyPatch
    {
        private static readonly FieldInfo s_InputReactiveMaskField =
            AccessTools.Field(typeof(FSR4UnityPlugin.TextureTable), nameof(FSR4UnityPlugin.TextureTable.inputReactiveMask));

        private static readonly MethodInfo s_SetTextureMethod =
            AccessTools.Method(typeof(FSR4UnityPlugin), "SetTexture");

        private static readonly MethodInfo s_FilterMethod =
            AccessTools.Method(typeof(FSR4DuplicateCopyPatch), nameof(FilterBiasColorMask));

        internal static Func<bool> FixEnabled = () => Mod.Options?.FixFsr4DuplicateCopy ?? true;

        public static bool Applied { get; private set; }

        public static bool PatchTargetAlreadyClean { get; private set; }

        public static long SkippedBiasCopies { get; private set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            PatchTargetAlreadyClean = false;

            var target = AccessTools.Method(typeof(FSR4UnityPlugin), nameof(FSR4UnityPlugin.ExecuteFeature));
            if (target == null || s_InputReactiveMaskField == null || s_SetTextureMethod == null || s_FilterMethod == null)
            {
                PatchLog.Warn("FSR4UnityPlugin.ExecuteFeature or its members were not found; FSR4 duplicate copy fix skipped");
                return false;
            }

            harmony.Patch(target, transpiler: new HarmonyMethod(typeof(FSR4DuplicateCopyPatch), nameof(Transpiler)));
            return Applied || PatchTargetAlreadyClean;
        }

        internal static IEnumerable<CodeInstruction> Transpiler(IEnumerable<CodeInstruction> instructions)
        {
            var codes = new List<CodeInstruction>(instructions);
            int injected = 0;

            // 匹配精确指令序列：
            //   ldc.i4.7                            (TextureSlot.BiasColorMask == 7)
            //   ldarg.3                             (in TextureTable textures)
            //   ldfld Texture::inputReactiveMask    (误传了同一个 reactive mask)
            //   ldc.i4.0                            (clearTextureTable: false)
            //   call FSR4UnityPlugin::SetTexture(...)
            for (int i = 0; i + 4 < codes.Count; i++)
            {
                if (!IsIntConstant(codes[i], 7))
                    continue;
                if (!IsArg3(codes[i + 1]))
                    continue;
                if (codes[i + 2].opcode != OpCodes.Ldfld || !Equals(codes[i + 2].operand, s_InputReactiveMaskField))
                    continue;
                if (!IsIntConstant(codes[i + 3], 0))
                    continue;
                if (codes[i + 4].opcode != OpCodes.Call || !Equals(codes[i + 4].operand, s_SetTextureMethod))
                    continue;

                codes.Insert(i + 3, new CodeInstruction(OpCodes.Call, s_FilterMethod));
                injected++;
                i += 5;
            }

            if (injected == 1)
            {
                Applied = true;
                PatchLog.Info("FSR4DuplicateCopyPatch: hooked TextureSlot.BiasColorMask duplicate copy in FSR4UnityPlugin.ExecuteFeature");
            }
            else if (injected == 0)
            {
                PatchTargetAlreadyClean = true;
                PatchLog.Info("FSR4DuplicateCopyPatch: duplicate BiasColorMask(7) call not found (game may have already fixed it)");
            }
            else
            {
                Applied = true;
                PatchLog.Warn($"FSR4DuplicateCopyPatch: unexpected match count ({injected}) in FSR4UnityPlugin.ExecuteFeature");
            }

            return codes;
        }

        internal static Texture FilterBiasColorMask(Texture reactiveMask)
        {
            if (ReferenceEquals(reactiveMask, null))
                return null;
            if (FixEnabled())
            {
                SkippedBiasCopies++;
                return null;
            }
            return reactiveMask;
        }

        private static bool IsIntConstant(CodeInstruction ci, int value)
        {
            if (value == 0 && ci.opcode == OpCodes.Ldc_I4_0) return true;
            if (value == 7 && ci.opcode == OpCodes.Ldc_I4_7) return true;
            if (ci.opcode == OpCodes.Ldc_I4_S && ci.operand is sbyte sb && sb == value) return true;
            if (ci.opcode == OpCodes.Ldc_I4 && ci.operand is int iv && iv == value) return true;
            return false;
        }

        private static bool IsArg3(CodeInstruction ci)
        {
            if (ci.opcode == OpCodes.Ldarg_3) return true;
            if (ci.opcode == OpCodes.Ldarg_S && ci.operand is byte b && b == 3) return true;
            if (ci.opcode == OpCodes.Ldarg && ci.operand is int iv && iv == 3) return true;
            return false;
        }
    }
}
