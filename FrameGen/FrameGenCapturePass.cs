using System;
using System.Reflection;
using System.Runtime.InteropServices;
using Colossal.UI;
using HarmonyLib;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.HighDefinition;
using UpscalerTuner.Patches;
using UpscalerTuner.Settings;

namespace UpscalerTuner.FrameGen
{
    /// <summary>
    /// HDRP <c>AfterPostProcess</c> 捕获 Pass（优先级 -100，晚于 CS2 的 <c>OutlinesWorldUIPass</c> [priority=0] 以完整包含
    /// 道路辅助线/建筑描边/区域网格，且严格早于在 <c>endContextRendering</c> 执行的 <c>Colossal.UI.UISystem.OnEndFrame</c>）：
    /// 提取纯 3D 无 2D HUD 画面、原生 Reverse-Z 深度、逐像素 Motion Vectors、相机矩阵与 Coherent UI 纹理，
    /// 并通过 <c>CommandBuffer.IssuePluginEventAndData</c> 交给 Unity 渲染线程上的 <c>UpscalerTunerFG.dll</c>。
    /// </summary>
    public sealed class FrameGenCapturePass : CustomPass
    {
        private const int kRingSlots = 16;

        private static readonly AccessTools.FieldRef<HDCamera, Rect> s_FinalViewport =
            AccessTools.FieldRefAccess<HDCamera, Rect>("finalViewport");

        private static readonly AccessTools.FieldRef<HDCamera, Camera> s_ParentCamera =
            AccessTools.FieldRefAccess<HDCamera, Camera>("m_parentCamera");

        private static readonly AccessTools.FieldRef<HDCamera, bool> s_ResetPostHistory =
            AccessTools.FieldRefAccess<HDCamera, bool>("resetPostProcessingHistory");

        private static readonly AccessTools.FieldRef<HDCamera, bool> s_DidResetPostHistory =
            AccessTools.FieldRefAccess<HDCamera, bool>("didResetPostProcessingHistoryInLastFrame");

        private readonly IntPtr[] m_NativeSlots = new IntPtr[kRingSlots];

        private int m_SlotCursor;

        private ulong m_FrameIndex;

        private bool m_HasPrevCamera;

        private bool m_PendingResetHistory = true;

        private int m_LastRenderW;

        private int m_LastRenderH;

        private int m_LastDisplayW;

        private int m_LastDisplayH;

        private TND.Upscaling.Framework.UpscalerQuality m_LastQuality;

        private bool m_DrsActive;

        private Camera m_PrevCamera;

        private float m_PrevFov;

        private volatile bool m_Disposed;

        private double[] m_PrevViewToClip = new double[16];

        private double m_PrevRightX, m_PrevRightY, m_PrevRightZ;
        private double m_PrevUpX, m_PrevUpY, m_PrevUpZ;
        private double m_PrevFwdX, m_PrevFwdY, m_PrevFwdZ;
        private double m_PrevPosX, m_PrevPosY, m_PrevPosZ;

        private bool m_ErrorLogged;

        internal static bool CaptureActive { get; private set; }

        internal static long CapturedFrames { get; private set; }

        internal static ulong LastCapturedFrameIndex { get; private set; }

        protected override void Setup(ScriptableRenderContext renderContext, CommandBuffer cmd)
        {
            name = "UpscalerTuner FrameGen Capture";
            targetColorBuffer = TargetBuffer.None;
            targetDepthBuffer = TargetBuffer.None;
            m_Disposed = false;

            int sz = (int)FrameGenNative.SizeOfTrackedFramePacket;
            for (int i = 0; i < kRingSlots; i++)
            {
                if (m_NativeSlots[i] == IntPtr.Zero)
                {
                    IntPtr p = Marshal.AllocHGlobal(sz);
                    unsafe { *(FgTrackedFramePacket*)p.ToPointer() = default; }
                    m_NativeSlots[i] = p;
                }
            }
        }

        protected override void Cleanup()
        {
            m_Disposed = true;
            CaptureActive = false;
            LastCapturedFrameIndex = 0;
            FrameGenNative.DeferFreeTrackedPackets(m_NativeSlots);
        }

        protected override unsafe void Execute(CustomPassContext ctx)
        {
            if (m_Disposed || !FrameGenNative.IsLoaded || FrameGenNative.RenderEventCallback == IntPtr.Zero)
            {
                CaptureActive = false;
                return;
            }

            var options = Mod.Options;
            if (options == null || options.UpscalerOnlyMode || !options.FgEnabled || WarmupProgressMonitor.ShouldPauseFrameGen)
            {
                if (UpscalerRuntimePatch.ConsumeFrameGenResetFlag())
                    m_PendingResetHistory = true;
                m_PendingResetHistory = true;
                CaptureActive = false;
                m_HasPrevCamera = false;
                m_DrsActive = false;
                return;
            }

            var hdCam = ctx.hdCamera;
            if (hdCam == null || hdCam.camera == null || hdCam.camera.cameraType != CameraType.Game
                || hdCam.camera.targetTexture != null || s_ParentCamera(hdCam) != null)
                return;

            try
            {
                // 无条件消费上游待重置事件并锁存到 m_PendingResetHistory，直至本帧或后续帧真正成功投递给原生端后再清零！
                if (UpscalerRuntimePatch.ConsumeFrameGenResetFlag())
                    m_PendingResetHistory = true;

                var cam = hdCam.camera;
                var depthRt = ctx.cameraDepthBuffer?.rt;
                var mvRt = ctx.cameraMotionVectorsBuffer?.rt;
                if (depthRt == null || mvRt == null)
                    return;

                IntPtr depthPtr = depthRt.GetNativeTexturePtr();
                IntPtr mvPtr = mvRt.GetNativeTexturePtr();
                if (depthPtr == IntPtr.Zero || mvPtr == IntPtr.Zero)
                    return;

                bool isDlssg = FrameGenNative.ActiveBackendCached == FgBackendType.DlssG;
                FgHudSeparationChoice hudMode = options.FgHudMode;
                bool needHudless = hudMode == FgHudSeparationChoice.HudlessDiff
                    || (hudMode == FgHudSeparationChoice.ExplicitUiTexture && isDlssg);
                // 配套原生桥在 UI Blit 前保存场景，原版合成帧留作失败回退。
                bool needUi = hudMode == FgHudSeparationChoice.ExplicitUiTexture
                    && !FrameGenNative.PreserveUnityUi
                    && (!FrameGenUiBlitPatch.Applied || (!isDlssg && !FrameGenNative.ShouldSuppressUnityUiBlit()));

                IntPtr colorPtr = IntPtr.Zero;
                if (needHudless)
                {
                    var colorRt = ctx.cameraColorBuffer?.rt;
                    if (colorRt != null)
                        colorPtr = colorRt.GetNativeTexturePtr();
                }

                IntPtr uiPtr = IntPtr.Zero;
                if (needUi)
                {
                    try
                    {
                        if (UIManager.instance != null && UIManager.instance.TryGetViewForCamera(hdCam, out var uiView) && uiView?.ViewTexture != null)
                            uiPtr = uiView.ViewTexture.GetNativeTexturePtr();
                    }
                    catch
                    {
                    }
                }

                int renderW = Math.Max(1, Math.Min(hdCam.actualWidth, depthRt.width));
                int renderH = Math.Max(1, Math.Min(hdCam.actualHeight, depthRt.height));
                Rect vp = s_FinalViewport(hdCam);
                int displayW = vp.width > 0f ? Mathf.RoundToInt(vp.width) : DynamicResolutionHandler.instance.finalViewport.x;
                int displayH = vp.height > 0f ? Mathf.RoundToInt(vp.height) : DynamicResolutionHandler.instance.finalViewport.y;
                if (displayW <= 0) displayW = renderW;
                if (displayH <= 0) displayH = renderH;

                // 忽略第三方 Mod 创建的非全屏辅助/图标/预览相机，防止其覆盖主相机捕获槽并触发视口不匹配待机
                if (Screen.width >= 320 && Screen.height >= 240
                    && Camera.main != null && !ReferenceEquals(cam, Camera.main)
                    && (displayW < Screen.width - 16 || displayH < Screen.height - 16))
                {
                    return;
                }

                Transform tf = cam.transform;
                Vector3 pos = tf.position;
                Vector3 up = tf.up;
                Vector3 right = tf.right;
                Vector3 fwd = tf.forward;
                float camFov = cam.fieldOfView;

                // 直接在最终输出相机上检测硬切镜、原地大角度瞬转（>60°，无需位移 >=5m）与 FOV 突变，覆盖无超分纯插帧路径
                bool cameraCut = false;
                if (m_HasPrevCamera && ReferenceEquals(cam, m_PrevCamera) && options.ResetHistoryOnCameraCut)
                {
                    double ddx = pos.x - m_PrevPosX;
                    double ddy = pos.y - m_PrevPosY;
                    double ddz = pos.z - m_PrevPosZ;
                    double distSq = ddx * ddx + ddy * ddy + ddz * ddz;
                    double cutThr = Math.Max(10.0, options.CameraCutDistance);
                    double fwdDot = fwd.x * m_PrevFwdX + fwd.y * m_PrevFwdY + fwd.z * m_PrevFwdZ;
                    cameraCut = (distSq >= cutThr * cutThr)
                        || (fwdDot < 0.5)
                        || (Math.Abs(camFov - m_PrevFov) > 5.0f);
                }

                // 锁存 reset 直至本帧成功拿到空闲槽并投递，防止槽位瞬时耗尽时丢失切镜/载入重置或提前覆盖上一帧相机状态！
                if (cameraCut
                    || !m_HasPrevCamera
                    || !ReferenceEquals(cam, m_PrevCamera)
                    || s_ResetPostHistory(hdCam)
                    || s_DidResetPostHistory(hdCam))
                {
                    m_PendingResetHistory = true;
                }
                bool reset = m_PendingResetHistory;

                // 检测真实动态分辨率（DRS）：固定比例覆盖或输出/质量档切换时保持 DRS=false，仅在同输出同档下渲染矩形实际变动时置位
                var curQuality = UpscalerRuntimePatch.ActiveQuality;
                if (options.ScaleMode != ScaleOverrideMode.FollowGame
                    || displayW != m_LastDisplayW || displayH != m_LastDisplayH
                    || curQuality != m_LastQuality)
                {
                    m_DrsActive = false;
                }
                else if (m_LastRenderW > 0 && (renderW != m_LastRenderW || renderH != m_LastRenderH))
                {
                    m_DrsActive = true;
                }

                // 寻找渲染线程已消费（State != 1）的安全槽位；若当前加载的是尚未更新的旧原生 DLL，
                // 自动回落到 16 槽环形旧事件 0x46470001（不置 State=1），绝不出现混装 16 槽耗尽丢捕获。
                bool useAck = FrameGenNative.SupportsTrackedCaptureAck;
                IntPtr slotPtr = IntPtr.Zero;
                if (useAck)
                {
                    for (int attempt = 0; attempt < kRingSlots; attempt++)
                    {
                        int idx = (m_SlotCursor + attempt) % kRingSlots;
                        IntPtr cand = m_NativeSlots[idx];
                        if (cand == IntPtr.Zero)
                            continue;
                        var candPkt = (FgTrackedFramePacket*)cand.ToPointer();
                        if (System.Threading.Volatile.Read(ref candPkt->State) != 1)
                        {
                            m_SlotCursor = (idx + 1) % kRingSlots;
                            slotPtr = cand;
                            break;
                        }
                    }
                }
                else
                {
                    slotPtr = m_NativeSlots[m_SlotCursor];
                    m_SlotCursor = (m_SlotCursor + 1) % kRingSlots;
                }
                if (slotPtr == IntPtr.Zero)
                    return;

                m_FrameIndex++;
                ulong pairedFrameIndex = (isDlssg && FrameGenNative.LastMainThreadFrameIndex != 0)
                    ? FrameGenNative.LastMainThreadFrameIndex
                    : m_FrameIndex;
                // NVIDIA Reflex/PCL 帧起始通知已前移至主线程帧首（GameManager.Update Prefix），
                // 此处把同帧主线程令牌 ID 写入 FrameIndex，供原生端按编号精确 1:1 配对防漂移。

                var pkt = (FgTrackedFramePacket*)slotPtr.ToPointer();
                var dst = &pkt->Input;
                *dst = default;
                pkt->Reserved         = m_DrsActive ? FrameGenNative.PacketFlagDrsActive : 0u;
                dst->StructSize       = FrameGenNative.SizeOfFrameInput;
                dst->FrameIndex       = pairedFrameIndex;
                dst->HudlessColorTex  = colorPtr;
                dst->DepthTex         = depthPtr;
                dst->MotionVectorsTex = mvPtr;
                dst->UiOverlayTex     = uiPtr;
                dst->RenderWidth      = (uint)renderW;
                dst->RenderHeight     = (uint)renderH;
                dst->DisplayWidth     = (uint)displayW;
                dst->DisplayHeight    = (uint)displayH;
                dst->JitterX          = hdCam.taaJitter.x;
                dst->JitterY          = hdCam.taaJitter.y;
                dst->CameraNear       = cam.nearClipPlane;
                dst->CameraFar        = cam.farClipPlane;
                dst->CameraFovYRad    = camFov * Mathf.Deg2Rad;
                dst->CameraAspect     = cam.aspect > 0.01f ? cam.aspect : ((float)displayW / displayH);
                dst->FrameTimeDeltaMs = Mathf.Clamp(Time.unscaledDeltaTime * 1000f, 0.5f, 250f);
                dst->DepthInverted    = SystemInfo.usesReversedZBuffer ? 1 : 0;
                dst->ResetHistory     = reset ? 1 : 0;
                dst->HudlessFlipY     = 1;
                dst->UiFlipY          = 0;

                dst->CameraPos[0] = pos.x;     dst->CameraPos[1] = pos.y;     dst->CameraPos[2] = pos.z;
                dst->CameraUp[0] = up.x;       dst->CameraUp[1] = up.y;       dst->CameraUp[2] = up.z;
                dst->CameraRight[0] = right.x; dst->CameraRight[1] = right.y; dst->CameraRight[2] = right.z;
                dst->CameraForward[0] = fwd.x; dst->CameraForward[1] = fwd.y; dst->CameraForward[2] = fwd.z;

                double rx = right.x, ry = right.y, rz = right.z;
                double ux = up.x,    uy = up.y,    uz = up.z;
                double fx = fwd.x,   fy = fwd.y,   fz = fwd.z;
                double px = pos.x,   py = pos.y,   pz = pos.z;

                // 仅 NVIDIA Streamline DLSS-G 使用相机裁剪空间矩阵，AMD FSR FG 完全不需要（省去每帧 4x4 逆矩阵计算）
                double* currViewToClip = stackalloc double[16];
                if (isDlssg)
                {
                    // Streamline 规范（sl_matrix_helpers.h）：
                    // 1) 相机观察空间采用左手 +Z 朝前（与 cameraRight/cameraUp/cameraFwd 一致），需将 Unity 右手 -Z 投影第 2 列取反；
                    // 2) 使用以当前相机为原点的 double 双精度相对变换（calcCameraToPrevCamera），零 GC 栈上计算，彻底消除大地图远距坐标下的 FP32 精度抖动与边缘模糊！
                    Matrix4x4 unityGpuProj = GL.GetGPUProjectionMatrix(cam.projectionMatrix, false);
                    FillStreamlineViewToClipRowMajor(in unityGpuProj, currViewToClip);

                    fixed (double* prevV2CPtr = m_PrevViewToClip)
                    {
                        ComputeStreamlineClipMatrices(
                            currViewToClip,
                            rx, ry, rz, ux, uy, uz, fx, fy, fz, px, py, pz,
                            m_HasPrevCamera && !reset,
                            prevV2CPtr,
                            m_PrevRightX, m_PrevRightY, m_PrevRightZ,
                            m_PrevUpX, m_PrevUpY, m_PrevUpZ,
                            m_PrevFwdX, m_PrevFwdY, m_PrevFwdZ,
                            m_PrevPosX, m_PrevPosY, m_PrevPosZ,
                            dst->ViewToClip,
                            dst->ClipToView,
                            dst->ClipToPrevClip,
                            dst->PrevClipToClip);
                    }
                }

                if (useAck)
                {
                    System.Threading.Volatile.Write(ref pkt->State, 1);
                    ctx.cmd.IssuePluginEventAndData(FrameGenNative.RenderEventCallback, FrameGenNative.EventCaptureFrameAck, slotPtr);
                }
                else
                {
                    System.Threading.Volatile.Write(ref pkt->State, 0);
                    ctx.cmd.IssuePluginEventAndData(FrameGenNative.RenderEventCallback, FrameGenNative.EventCaptureFrame, slotPtr);
                }

                // 仅在事件真正入队后才原子提交上一帧相机矩阵/姿态并清除待重置锁存！
                if (isDlssg)
                {
                    fixed (double* prevV2CPtr = m_PrevViewToClip)
                    {
                        for (int i = 0; i < 16; i++)
                            prevV2CPtr[i] = currViewToClip[i];
                    }
                }
                m_PrevCamera = cam;
                m_PrevRightX = rx; m_PrevRightY = ry; m_PrevRightZ = rz;
                m_PrevUpX    = ux; m_PrevUpY    = uy; m_PrevUpZ    = uz;
                m_PrevFwdX   = fx; m_PrevFwdY   = fy; m_PrevFwdZ   = fz;
                m_PrevPosX   = px; m_PrevPosY   = py; m_PrevPosZ   = pz;
                m_PrevFov    = camFov;
                m_HasPrevCamera = true;
                m_PendingResetHistory = false;
                m_LastRenderW  = renderW;
                m_LastRenderH  = renderH;
                m_LastDisplayW = displayW;
                m_LastDisplayH = displayH;
                m_LastQuality  = curQuality;
                CaptureActive = true;
                LastCapturedFrameIndex = pairedFrameIndex;
                CapturedFrames++;
            }
            catch (Exception ex)
            {
                if (!m_ErrorLogged)
                {
                    m_ErrorLogged = true;
                    PatchLog.Warn(ex, "FrameGenCapturePass.Execute failed");
                }
            }
        }

        /// <summary>
        /// 将 Unity D3D 列向量投影矩阵（右手 -Z 朝前）转换为 Streamline 行主序行向量 <c>cameraViewToClip</c>（左手 +Z 朝前），零 GC 栈上写入。
        /// </summary>
        internal static unsafe void FillStreamlineViewToClipRowMajor(in Matrix4x4 unityGpuProj, double* dst)
        {
            // 先把第 2 列（z_unity = -z_sl）取反，再转置为行向量矩阵 v_sl * M
            dst[0]  =  unityGpuProj.m00; dst[1]  =  unityGpuProj.m10; dst[2]  =  unityGpuProj.m20; dst[3]  =  unityGpuProj.m30;
            dst[4]  =  unityGpuProj.m01; dst[5]  =  unityGpuProj.m11; dst[6]  =  unityGpuProj.m21; dst[7]  =  unityGpuProj.m31;
            dst[8]  = -unityGpuProj.m02; dst[9]  = -unityGpuProj.m12; dst[10] = -unityGpuProj.m22; dst[11] = -unityGpuProj.m32;
            dst[12] =  unityGpuProj.m03; dst[13] =  unityGpuProj.m13; dst[14] =  unityGpuProj.m23; dst[15] =  unityGpuProj.m33;
        }

        /// <summary>
        /// 按 NVIDIA Streamline <c>sl_matrix_helpers.h</c> 的相机中心双精度算法计算 4 个裁剪矩阵（零堆分配），
        /// 消除大城市远离世界原点时的 FP32 精度丢失（导致 3x/4x 高倍插帧边缘重投影模糊）。
        /// </summary>
        internal static unsafe void ComputeStreamlineClipMatrices(
            double* currViewToClip,
            double rx, double ry, double rz,
            double ux, double uy, double uz,
            double fx, double fy, double fz,
            double px, double py, double pz,
            bool hasPrev,
            double* prevViewToClip,
            double prx, double pry, double prz,
            double pux, double puy, double puz,
            double pfx, double pfy, double pfz,
            double ppx, double ppy, double ppz,
            float* outViewToClip,
            float* outClipToView,
            float* outClipToPrevClip,
            float* outPrevClipToClip)
        {
            Normalize3(ref rx, ref ry, ref rz);
            Normalize3(ref fx, ref fy, ref fz);
            // 左手系正交化：up = fwd x right（匹配 sl_matrix_helpers.h 第 183 行）
            ux = fy * rz - fz * ry;
            uy = fz * rx - fx * rz;
            uz = fx * ry - fy * rx;
            Normalize3(ref ux, ref uy, ref uz);

            double* clipToView     = stackalloc double[16];
            double* clipToPrevClip = stackalloc double[16];
            double* prevClipToClip = stackalloc double[16];

            Invert4x4Double(currViewToClip, clipToView);

            if (!hasPrev || prevViewToClip == null)
            {
                SetIdentity4x4Double(clipToPrevClip);
                SetIdentity4x4Double(prevClipToClip);
            }
            else
            {
                Normalize3(ref prx, ref pry, ref prz);
                Normalize3(ref pfx, ref pfy, ref pfz);
                pux = pfy * prz - pfz * pry;
                puy = pfz * prx - pfx * prz;
                puz = pfx * pry - pfy * prx;
                Normalize3(ref pux, ref puy, ref puz);

                // 相机中心平移差（先在 double 下相减，规避大坐标抵消误差）
                double dx = ppx - px;
                double dy = ppy - py;
                double dz = ppz - pz;

                double* currToCc = stackalloc double[16];
                currToCc[0] = rx;  currToCc[1] = ry;  currToCc[2] = rz;  currToCc[3] = 0.0;
                currToCc[4] = ux;  currToCc[5] = uy;  currToCc[6] = uz;  currToCc[7] = 0.0;
                currToCc[8] = fx;  currToCc[9] = fy;  currToCc[10] = fz; currToCc[11] = 0.0;
                currToCc[12] = 0.0; currToCc[13] = 0.0; currToCc[14] = 0.0; currToCc[15] = 1.0;

                // ccWorldToPrev = orthoInvert(prevToCcWorld)
                double tx = -(dx * prx + dy * pry + dz * prz);
                double ty = -(dx * pux + dy * puy + dz * puz);
                double tz = -(dx * pfx + dy * pfy + dz * pfz);
                double* ccToPrev = stackalloc double[16];
                ccToPrev[0]  = prx; ccToPrev[1]  = pux; ccToPrev[2]  = pfx; ccToPrev[3]  = 0.0;
                ccToPrev[4]  = pry; ccToPrev[5]  = puy; ccToPrev[6]  = pfy; ccToPrev[7]  = 0.0;
                ccToPrev[8]  = prz; ccToPrev[9]  = puz; ccToPrev[10] = pfz; ccToPrev[11] = 0.0;
                ccToPrev[12] = tx;  ccToPrev[13] = ty;  ccToPrev[14] = tz;  ccToPrev[15] = 1.0;

                double* viewToPrevView = stackalloc double[16];
                double* clipToPrevView = stackalloc double[16];
                Mul4x4Double(currToCc, ccToPrev, viewToPrevView);
                Mul4x4Double(clipToView, viewToPrevView, clipToPrevView);
                Mul4x4Double(clipToPrevView, prevViewToClip, clipToPrevClip);
                Invert4x4Double(clipToPrevClip, prevClipToClip);
            }

            WriteDoubleAsFloat16(currViewToClip, outViewToClip);
            WriteDoubleAsFloat16(clipToView,     outClipToView);
            WriteDoubleAsFloat16(clipToPrevClip, outClipToPrevClip);
            WriteDoubleAsFloat16(prevClipToClip, outPrevClipToClip);
        }

        /// <summary>
        /// 离线数学自检入口：验证 Streamline 左手 +Z Reverse-Z 投影与远距大坐标相机中心双精度重投影精度。
        /// </summary>
        internal static unsafe bool SelfTestStreamlineMatrices(out double maxRoundTripErr, out double nearNdcZ, out double farNdcZ)
        {
            // 构造 Unity D3D Reverse-Z 投影矩阵（右手 -Z 朝前，near=0.5, far=10000, fov=60°, aspect=1.6）
            float near = 0.5f;
            float far = 10000f;
            float aspect = 1.6f;
            float f = 1f / Mathf.Tan(60f * Mathf.Deg2Rad * 0.5f);
            Matrix4x4 unityReverseZ = default;
            unityReverseZ.m00 = f / aspect;
            unityReverseZ.m11 = f;
            unityReverseZ.m22 = near / (far - near);
            unityReverseZ.m23 = (far * near) / (far - near);
            unityReverseZ.m32 = -1f;

            double* v2c = stackalloc double[16];
            FillStreamlineViewToClipRowMajor(in unityReverseZ, v2c);

            // 检查左手 +Z 朝前：near=(0,0,+near,1) -> z/w == 1.0, far=(0,0,+far,1) -> z/w == 0.0
            double nearZ = near * v2c[10] + v2c[14];
            double nearW = near * v2c[11] + v2c[15];
            double farZ  = far  * v2c[10] + v2c[14];
            double farW  = far  * v2c[11] + v2c[15];
            nearNdcZ = nearZ / nearW;
            farNdcZ  = farZ / farW;

            float* outV2C = stackalloc float[16];
            float* outC2V = stackalloc float[16];
            float* outC2P = stackalloc float[16];
            float* outP2C = stackalloc float[16];

            // 模拟 CS2 大地图远距坐标 (8000, 250, -6500) 处单帧微小位移 (+0.05, 0, +0.02)
            ComputeStreamlineClipMatrices(
                v2c,
                1, 0, 0, 0, 1, 0, 0, 0, 1, 8000.05, 250.0, -6499.98,
                true,
                v2c,
                1, 0, 0, 0, 1, 0, 0, 0, 1, 8000.00, 250.0, -6500.00,
                outV2C, outC2V, outC2P, outP2C);

            // 验证 outC2P * outP2C == I 且 outV2C * outC2V == I
            double* dC2P = stackalloc double[16];
            double* dP2C = stackalloc double[16];
            double* prod = stackalloc double[16];
            for (int i = 0; i < 16; i++) { dC2P[i] = outC2P[i]; dP2C[i] = outP2C[i]; }
            Mul4x4Double(dC2P, dP2C, prod);

            maxRoundTripErr = 0.0;
            for (int r = 0; r < 4; r++)
            {
                for (int c = 0; c < 4; c++)
                {
                    double expect = (r == c) ? 1.0 : 0.0;
                    double err = Math.Abs(prod[r * 4 + c] - expect);
                    if (err > maxRoundTripErr) maxRoundTripErr = err;
                }
            }

            return nearW > 0.0
                && Math.Abs(nearNdcZ - 1.0) < 1e-6
                && Math.Abs(farNdcZ - 0.0) < 1e-6
                && maxRoundTripErr < 1e-5;
        }

        private static void Normalize3(ref double x, ref double y, ref double z)
        {
            double len = Math.Sqrt(x * x + y * y + z * z);
            if (len > 1e-12)
            {
                double inv = 1.0 / len;
                x *= inv;
                y *= inv;
                z *= inv;
            }
        }

        private static unsafe void SetIdentity4x4Double(double* m)
        {
            for (int i = 0; i < 16; i++) m[i] = 0.0;
            m[0] = m[5] = m[10] = m[15] = 1.0;
        }

        private static unsafe void Mul4x4Double(double* a, double* b, double* r)
        {
            for (int row = 0; row < 4; row++)
            {
                int ro = row * 4;
                double a0 = a[ro + 0], a1 = a[ro + 1], a2 = a[ro + 2], a3 = a[ro + 3];
                r[ro + 0] = a0 * b[0] + a1 * b[4] + a2 * b[8]  + a3 * b[12];
                r[ro + 1] = a0 * b[1] + a1 * b[5] + a2 * b[9]  + a3 * b[13];
                r[ro + 2] = a0 * b[2] + a1 * b[6] + a2 * b[10] + a3 * b[14];
                r[ro + 3] = a0 * b[3] + a1 * b[7] + a2 * b[11] + a3 * b[15];
            }
        }

        private static unsafe void Invert4x4Double(double* m, double* inv)
        {
            inv[0]  =  m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
            inv[4]  = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
            inv[8]  =  m[4] * m[9]  * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
            inv[12] = -m[4] * m[9]  * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];

            inv[1]  = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
            inv[5]  =  m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
            inv[9]  = -m[0] * m[9]  * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
            inv[13] =  m[0] * m[9]  * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];

            inv[2]  =  m[1] * m[6]  * m[15] - m[1] * m[7]  * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7]  - m[13] * m[3] * m[6];
            inv[6]  = -m[0] * m[6]  * m[15] + m[0] * m[7]  * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7]  + m[12] * m[3] * m[6];
            inv[10] =  m[0] * m[5]  * m[15] - m[0] * m[7]  * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7]  - m[12] * m[3] * m[5];
            inv[14] = -m[0] * m[5]  * m[14] + m[0] * m[6]  * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6]  + m[12] * m[2] * m[5];

            inv[3]  = -m[1] * m[6]  * m[11] + m[1] * m[7]  * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9]  * m[2] * m[7]  + m[9]  * m[3] * m[6];
            inv[7]  =  m[0] * m[6]  * m[11] - m[0] * m[7]  * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8]  * m[2] * m[7]  - m[8]  * m[3] * m[6];
            inv[11] = -m[0] * m[5]  * m[11] + m[0] * m[7]  * m[9]  + m[4] * m[1] * m[11] - m[4] * m[3] * m[9]  - m[8]  * m[1] * m[7]  + m[8]  * m[3] * m[5];
            inv[15] =  m[0] * m[5]  * m[10] - m[0] * m[6]  * m[9]  - m[4] * m[1] * m[10] + m[4] * m[2] * m[9]  + m[8]  * m[1] * m[6]  - m[8]  * m[2] * m[5];

            double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
            if (Math.Abs(det) < 1e-18)
            {
                SetIdentity4x4Double(inv);
                return;
            }

            double invDet = 1.0 / det;
            for (int i = 0; i < 16; i++)
                inv[i] *= invDet;
        }

        private static unsafe void WriteDoubleAsFloat16(double* src, float* dst)
        {
            for (int i = 0; i < 16; i++)
                dst[i] = (float)src[i];
        }
    }

    /// <summary>
    /// 管理全局持久化的 <see cref="FrameGenCapturePass"/> 体积对象（不随场景切换销毁，不依赖 ECS）。
    /// </summary>
    internal static class FrameGenCaptureHost
    {
        private static GameObject s_HostObject;

        public static bool IsActive => s_HostObject != null;

        /// <summary>
        /// 按需创建或彻底销毁 HDRP 捕获 Volume：开启「仅使用超分」或关闭插帧时立刻卸载 CustomPassVolume，
        /// 让 HDRP RenderGraph 零额外 Pass 调度开销。
        /// </summary>
        public static void SyncLifecycle(bool wantCapture)
        {
            if (wantCapture && FrameGenNative.IsLoaded)
                EnsureCreated();
            else
                Destroy();
        }

        public static void EnsureCreated()
        {
            if (!FrameGenNative.IsLoaded)
                return;
            if (s_HostObject != null)
            {
                try
                {
                    if (!s_HostObject.activeSelf)
                        s_HostObject.SetActive(true);
                    var existingVol = s_HostObject.GetComponent<CustomPassVolume>();
                    if (existingVol != null)
                    {
                        if (!existingVol.enabled)
                            existingVol.enabled = true;
                        for (int i = 0; i < existingVol.customPasses.Count; i++)
                        {
                            var p = existingVol.customPasses[i];
                            if (p != null && !p.enabled)
                                p.enabled = true;
                        }
                        if (existingVol.customPasses.Count > 0)
                            return;
                    }
                    CoreUtils.Destroy(s_HostObject);
                    s_HostObject = null;
                }
                catch
                {
                    return;
                }
            }

            try
            {
                s_HostObject = new GameObject("UpscalerTuner_FrameGenCapture");
                s_HostObject.hideFlags = HideFlags.HideAndDontSave;
                UnityEngine.Object.DontDestroyOnLoad(s_HostObject);

                var volume = s_HostObject.AddComponent<CustomPassVolume>();
                volume.isGlobal = true;
                // HDRP 按 priority 降序执行：CS2 的 OutlinesWorldUIPass (priority=0) 先把 3D 道路引导线/选框描边/区域网格画入
                // cameraColorBuffer，随后本 Pass (priority=-100) 捕获完整纯 3D 场景，严格早于 endContextRendering 中的 Coherent 2D HUD。
                volume.priority = -100f;
                volume.injectionPoint = CustomPassInjectionPoint.AfterPostProcess;
                volume.AddPassOfType(typeof(FrameGenCapturePass));

                PatchLog.Info("FrameGenCaptureHost: registered HDRP AfterPostProcess capture volume");
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "FrameGenCaptureHost.EnsureCreated failed");
            }
        }

        public static void Destroy()
        {
            if (s_HostObject != null)
            {
                try
                {
                    CoreUtils.Destroy(s_HostObject);
                }
                catch
                {
                }
                s_HostObject = null;
            }
        }
    }
}
