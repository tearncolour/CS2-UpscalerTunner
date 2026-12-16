using System;
using System.Collections.Generic;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.InteropServices;
using Colossal.UI;
using HarmonyLib;
using UnityEngine;
using UnityEngine.Rendering;
using UpscalerTuner.FrameGen;

namespace UpscalerTuner.Patches
{
    /// <summary>
    /// 在 Coherent 合成前提交最新 UI。配套 FSR 桥接先保存场景，保留 Unity 合成供失败时回退。
    /// 只有旧桥接要求跳过 Unity 的原始 Blit。
    /// </summary>
    internal static class FrameGenUiBlitPatch
    {
        private const int kUiSlots = 16;

        private static readonly MethodInfo s_BlitMethod = AccessTools.Method(
            typeof(CommandBuffer),
            nameof(CommandBuffer.Blit),
            new[] { typeof(Texture), typeof(RenderTargetIdentifier), typeof(Material) });

        private static readonly MethodInfo s_ReplacementMethod =
            AccessTools.Method(typeof(FrameGenUiBlitPatch), nameof(ConditionalUiBlit));

        private static readonly IntPtr[] s_UiNativeSlots = new IntPtr[kUiSlots];

        private static int s_UiSlotCursor;

        // 快路径开关：在「仅使用超分」、关闭插帧或默认 HudlessDiff 模式下直接跳过全部 P/Invoke
        private static volatile bool s_ExplicitUiMayBeActive;

        private static volatile bool s_Disposed;

        internal static Func<bool> SuppressUiBlitCheck = null;

        internal static void SetExplicitUiMayBeActive(bool active)
        {
            s_ExplicitUiMayBeActive = active;
        }

        public static bool Applied { get; private set; }

        public static long SuppressedUiBlits { get; private set; }

        public static bool Apply(Harmony harmony)
        {
            Applied = false;
            s_Disposed = false;
            var target = AccessTools.Method(typeof(UISystem), "OnEndFrame");
            if (target == null || s_BlitMethod == null || s_ReplacementMethod == null)
            {
                PatchLog.Warn("FrameGenUiBlitPatch: Colossal.UI.UISystem.OnEndFrame or CommandBuffer.Blit not found; skipped");
                return false;
            }

            harmony.Patch(target, transpiler: new HarmonyMethod(typeof(FrameGenUiBlitPatch), nameof(Transpiler)));
            return Applied;
        }

        public static void Cleanup()
        {
            s_Disposed = true;
            s_ExplicitUiMayBeActive = false;
            FrameGenNative.DeferFreeTrackedPackets(s_UiNativeSlots);
        }

        internal static IEnumerable<CodeInstruction> Transpiler(IEnumerable<CodeInstruction> instructions)
        {
            var codes = new List<CodeInstruction>(instructions);
            int replaced = 0;

            for (int i = 0; i < codes.Count; i++)
            {
                if ((codes[i].opcode == OpCodes.Callvirt || codes[i].opcode == OpCodes.Call)
                    && Equals(codes[i].operand, s_BlitMethod))
                {
                    codes[i].opcode = OpCodes.Call;
                    codes[i].operand = s_ReplacementMethod;
                    replaced++;
                }
            }

            if (replaced >= 1)
            {
                Applied = true;
                PatchLog.Info($"FrameGenUiBlitPatch: hooked {replaced} UI Blit call(s) in Colossal.UI.UISystem.OnEndFrame");
            }
            else
            {
                PatchLog.Warn("FrameGenUiBlitPatch: expected CommandBuffer.Blit call not found in UISystem.OnEndFrame");
            }

            return codes;
        }

        internal static unsafe void ConditionalUiBlit(CommandBuffer cmd, Texture source, RenderTargetIdentifier dest, Material mat)
        {
            if (cmd == null)
                return;

            // NVIDIA DLSS-G 依 Streamline §5.1 规范始终返回 false（必须保留最终含 UI 后备缓冲），同时仍在这里向原生端提交最新 UI 纹理。
            bool testOverride = SuppressUiBlitCheck != null;
            bool suppress = testOverride
                ? SuppressUiBlitCheck()
                : (!s_Disposed && s_ExplicitUiMayBeActive && FrameGenCapturePass.CaptureActive && !FrameGenNative.PreserveUnityUi && FrameGenNative.ShouldSuppressUnityUiBlit());

            ulong capFrame = FrameGenCapturePass.LastCapturedFrameIndex;
            bool wantSubmitUi = !s_Disposed
                && FrameGenNative.IsLoaded
                && FrameGenNative.RenderEventCallback != IntPtr.Zero
                && FrameGenCapturePass.CaptureActive
                && capFrame != 0
                && (suppress || s_ExplicitUiMayBeActive);

            bool submittedFreshUi = false;
            if (wantSubmitUi && source != null)
            {
                IntPtr texPtr = source.GetNativeTexturePtr();
                if (texPtr != IntPtr.Zero)
                {
                    bool useAck = FrameGenNative.SupportsTrackedCaptureAck;
                    IntPtr slot = GetOrAllocFreeUiSlot(useAck);
                    if (slot != IntPtr.Zero)
                    {
                        var pkt = (FgTrackedFramePacket*)slot.ToPointer();
                        pkt->Input = default;
                        pkt->Reserved = FrameGenNative.PreserveUnityUi ? FrameGenNative.PacketFlagUiFallback : 0u;
                        pkt->Input.StructSize   = FrameGenNative.SizeOfFrameInput;
                        pkt->Input.FrameIndex   = capFrame;
                        pkt->Input.UiOverlayTex = texPtr;
                        pkt->Input.UiFlipY      = 0;
                        if (useAck)
                        {
                            System.Threading.Volatile.Write(ref pkt->State, 1);
                            cmd.IssuePluginEventAndData(FrameGenNative.RenderEventCallback, FrameGenNative.EventCaptureFrameAck, slot);
                        }
                        else
                        {
                            System.Threading.Volatile.Write(ref pkt->State, 0);
                            cmd.IssuePluginEventAndData(FrameGenNative.RenderEventCallback, FrameGenNative.EventCaptureFrame, slot);
                        }
                        submittedFreshUi = true;
                    }
                }
            }

            // 安全保障：运行时仅在确实成功提交了当帧有效 UI 纹理后才跳过原版 Blit，避免丢 UI 或菜单切换闪屏
            if (suppress && (testOverride || submittedFreshUi))
            {
                SuppressedUiBlits++;
                return;
            }

            cmd.Blit(source, dest, mat);
        }

        private static unsafe IntPtr GetOrAllocFreeUiSlot(bool requireAckFree)
        {
            int sz = (int)FrameGenNative.SizeOfTrackedFramePacket;
            int tries = requireAckFree ? kUiSlots : 1;
            for (int attempt = 0; attempt < tries; attempt++)
            {
                int idx = (s_UiSlotCursor + attempt) % kUiSlots;
                if (s_UiNativeSlots[idx] == IntPtr.Zero)
                {
                    IntPtr p = Marshal.AllocHGlobal(sz);
                    *(FgTrackedFramePacket*)p.ToPointer() = default;
                    s_UiNativeSlots[idx] = p;
                    s_UiSlotCursor = (idx + 1) % kUiSlots;
                    return p;
                }
                if (!requireAckFree)
                {
                    s_UiSlotCursor = (idx + 1) % kUiSlots;
                    return s_UiNativeSlots[idx];
                }
                var pkt = (FgTrackedFramePacket*)s_UiNativeSlots[idx].ToPointer();
                if (System.Threading.Volatile.Read(ref pkt->State) != 1)
                {
                    s_UiSlotCursor = (idx + 1) % kUiSlots;
                    return s_UiNativeSlots[idx];
                }
            }
            return IntPtr.Zero;
        }
    }
}
