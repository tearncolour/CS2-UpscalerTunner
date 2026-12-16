using System;
using System.Runtime.InteropServices;

namespace UpscalerTuner.FrameGen
{
    internal enum FgBackendType : int
    {
        None  = 0,
        Auto  = 1,
        Fsr   = 2,
        DlssG = 3,
    }

    internal enum FgHudMode : int
    {
        HudlessDiff = 0,
        ExplicitUi  = 1,
        None        = 2,
    }

    internal enum FgReflexMode : int
    {
        Off     = 0,
        On      = 1,
        OnBoost = 2,
    }

    [Flags]
    internal enum FgDebugOverlayFlags : uint
    {
        None        = 0u,
        TearLines   = 1u << 0,
        ResetInd    = 1u << 1,
        DebugView   = 1u << 2,
        PacingLines = 1u << 3,
    }

    internal enum FgPacingMode : int
    {
        Cs2AntiStall   = 0,
        Balanced       = 1,
        LowVariance    = 2,
        AmdDefaultSpin = 3,
    }

    internal enum FgDlssgDynamicMode : int
    {
        Fixed   = 0,
        Auto    = 1,
        Dynamic = 2,
    }

    [StructLayout(LayoutKind.Sequential, Pack = 8)]
    internal struct FgRuntimeConfig
    {
        public uint StructSize;
        public int  Enabled;
        public int  PreferredBackend;
        public int  HudMode;
        public int  DlssgMultiplier;
        public int  ReflexMode;
        public int  AllowAsyncCompute;
        public int  FlipMotionVectorY;
        public uint DebugFlags;
        public int  PacingMode;
        public int  BaseFpsCap;
        public int  UiPremulAlpha;
        public int  DlssgDynamicMode;
    }

    [StructLayout(LayoutKind.Sequential, Pack = 8)]
    internal unsafe struct FgFrameInput
    {
        public uint   StructSize;
        public ulong  FrameIndex;
        public IntPtr HudlessColorTex;
        public IntPtr DepthTex;
        public IntPtr MotionVectorsTex;
        public IntPtr UiOverlayTex;

        public uint RenderWidth;
        public uint RenderHeight;
        public uint DisplayWidth;
        public uint DisplayHeight;

        public float JitterX;
        public float JitterY;
        public float CameraNear;
        public float CameraFar;
        public float CameraFovYRad;
        public float CameraAspect;
        public float FrameTimeDeltaMs;

        public int DepthInverted;
        public int ResetHistory;
        public int HudlessFlipY;
        public int UiFlipY;

        public fixed float CameraPos[3];
        public fixed float CameraUp[3];
        public fixed float CameraRight[3];
        public fixed float CameraForward[3];

        public fixed float ViewToClip[16];
        public fixed float ClipToView[16];
        public fixed float ClipToPrevClip[16];
        public fixed float PrevClipToClip[16];
    }

    [StructLayout(LayoutKind.Sequential, Pack = 8)]
    internal unsafe struct FgTrackedFramePacket
    {
        public FgFrameInput Input;
        public int          State; // 0 = free, 1 = queued on Render Thread, 2 = consumed by Render Thread
        public uint         Reserved;
    }

    [StructLayout(LayoutKind.Sequential, Pack = 8, CharSet = CharSet.Ansi)]
    internal struct FgStatus
    {
        public uint  StructSize;
        public uint  AbiVersion;
        public int   ProxyActive;
        public int   ActiveBackend;
        public int   FgCurrentlyGenerating;
        public int   FsrSupported;
        public int   DlssgSupported;
        public int   DlssgMaxMultiplier;
        public int   HudModeActive;
        public int   LastErrorCode;
        public ulong PresentedFrames;
        public ulong GeneratedFrames;
        public float BaseFps;
        public float PresentedFps;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]
        public string BackendVersion;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
        public string GpuName;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
        public string LastErrorText;

        public float MonitorRefreshHz;
        public int   EffectiveBaseFpsCap;
        public int   EffectivePacingMode;
        public int   DlssgDynamicSupported;
    }

    [StructLayout(LayoutKind.Sequential, Pack = 8)]
    internal struct FgMetrics
    {
        public uint StructSize, Samples;
        public float BaseHz, GeneratedHz, P95Ms, P99Ms;
        public ulong ChannelSkips, BackendSkips, HistoryResets, TextureBytes;
    }

    /// <summary>
    /// 动态绑定已由 <c>dxgi.dll</c> 预加载的 <c>UpscalerTunerFG.dll</c>（不静态 P/Invoke，
    /// 因此未安装原生 FG 代理时不会抛出 <see cref="DllNotFoundException"/>，所有基础调优功能照常工作）。
    /// </summary>
    internal static class FrameGenNative
    {
        public const uint ExpectedAbiVersion = 2u;

        public const int EventCaptureFrame = 0x46470001;

        public const int EventCaptureFrameAck = 0x46470002;

        public const uint CapTrackedCaptureAck = 1u << 0;

        private const uint CapUiFallback = 1u << 1;
        public const uint PacketFlagUiFallback = 1u << 1;
        public static bool PreserveUnityUi => IsLoaded && SupportsUiFallback && ActiveBackendCached == FgBackendType.Fsr;
        private static bool SupportsUiFallback;

        public const uint PacketFlagDrsActive = 1u << 0;

        internal static readonly uint SizeOfRuntimeConfig = (uint)Marshal.SizeOf<FgRuntimeConfig>();

        internal static readonly uint SizeOfFrameInput = (uint)Marshal.SizeOf<FgFrameInput>();

        internal static readonly uint SizeOfTrackedFramePacket = (uint)Marshal.SizeOf<FgTrackedFramePacket>();

        internal static readonly uint SizeOfStatus = (uint)Marshal.SizeOf<FgStatus>();

        private struct DeferredPacket
        {
            public IntPtr Ptr;
            public bool   RequiresAck;
            public int    MinReleaseFrame;
        }

        private static readonly object s_DeferredFreeLock = new object();

        private static readonly System.Collections.Generic.List<DeferredPacket> s_DeferredPackets =
            new System.Collections.Generic.List<DeferredPacket>(32);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr GetModuleHandleW(string lpModuleName);

        [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)]
        private static extern IntPtr GetProcAddress(IntPtr hModule, string procName);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint DGetAbiVersion();

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate uint DGetCapabilities();

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DSetConfig(ref FgRuntimeConfig cfg);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DGetConfig(ref FgRuntimeConfig cfg);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DGetMetrics(ref FgMetrics metrics);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DGetStatus(ref FgStatus status);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DSaveConfigToIni();

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int DShouldSuppressUnityUiBlit();

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DNotifyMainThreadFrameStart(ulong frameIndex);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void DNotifyRenderSubmitPhase(int phase);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate IntPtr DGetRenderEventCallback();

        private static bool s_Initialized;

        private static DGetAbiVersion s_GetAbiVersion;
        private static DGetCapabilities s_GetCapabilities;
        private static DSetConfig s_SetConfig;
        private static DGetConfig s_GetConfig;
        private static DGetMetrics s_GetMetrics;
        private static DGetStatus s_GetStatus;
        private static DSaveConfigToIni s_SaveConfigToIni;
        private static DShouldSuppressUnityUiBlit s_ShouldSuppressUi;
        private static DNotifyMainThreadFrameStart s_NotifyFrameStart;
        private static DNotifyRenderSubmitPhase s_NotifyRenderSubmitPhase;
        private static DGetRenderEventCallback s_GetRenderEventCb;

        private static IntPtr s_RenderEventCallback;

        private static ulong s_MainThreadFrameIndex;

        public static ulong LastMainThreadFrameIndex => s_MainThreadFrameIndex;

        public static bool IsLoaded { get; private set; }

        /// <summary>
        /// 仅当当前加载的原生 <c>UpscalerTunerFG.dll</c> 导出 <c>UtFg_GetCapabilities</c> 并声明
        /// <see cref="CapTrackedCaptureAck"/> 时才发送 <c>0x46470002</c>；混装旧版原生 DLL（v2.4.0–v2.4.8）
        /// 时自动回落兼容旧事件 <c>0x46470001</c>，绝不会因未回执导致 16 槽耗尽丢捕获。
        /// </summary>
        public static bool SupportsTrackedCaptureAck { get; private set; }

        public static FgBackendType ActiveBackendCached { get; private set; } = FgBackendType.None;

        public static bool ProxyActiveCached { get; private set; }

        public static bool DynamicMfgSupportedCached { get; private set; }

        public static IntPtr RenderEventCallback => s_RenderEventCallback;

        public static bool TryBind()
        {
            if (s_Initialized)
                return IsLoaded;
            s_Initialized = true;

            try
            {
                IntPtr hMod = GetModuleHandleW("UpscalerTunerFG.dll");
                if (hMod == IntPtr.Zero)
                {
                    PatchLog.Info("FrameGenNative: UpscalerTunerFG.dll not loaded (dxgi.dll proxy not installed); running upscaler-only mode");
                    return false;
                }

                s_GetAbiVersion    = Bind<DGetAbiVersion>(hMod, "UtFg_GetAbiVersion");
                s_GetCapabilities  = Bind<DGetCapabilities>(hMod, "UtFg_GetCapabilities");
                s_SetConfig        = Bind<DSetConfig>(hMod, "UtFg_SetConfig");
                s_GetConfig        = Bind<DGetConfig>(hMod, "UtFg_GetConfig");
                s_GetMetrics = Bind<DGetMetrics>(hMod, "UtFg_GetMetrics");
                s_GetStatus        = Bind<DGetStatus>(hMod, "UtFg_GetStatus");
                s_SaveConfigToIni  = Bind<DSaveConfigToIni>(hMod, "UtFg_SaveConfigToIni");
                s_ShouldSuppressUi        = Bind<DShouldSuppressUnityUiBlit>(hMod, "UtFg_ShouldSuppressUnityUiBlit");
                s_NotifyFrameStart        = Bind<DNotifyMainThreadFrameStart>(hMod, "UtFg_NotifyMainThreadFrameStart");
                s_NotifyRenderSubmitPhase = Bind<DNotifyRenderSubmitPhase>(hMod, "UtFg_NotifyRenderSubmitPhase");
                s_GetRenderEventCb        = Bind<DGetRenderEventCallback>(hMod, "UtFg_GetRenderEventCallback");

                if (s_GetAbiVersion == null || s_SetConfig == null || s_GetStatus == null || s_GetRenderEventCb == null)
                {
                    PatchLog.Warn("FrameGenNative: UpscalerTunerFG.dll is missing required exports");
                    return false;
                }

                uint abi = s_GetAbiVersion();
                if (abi != ExpectedAbiVersion)
                {
                    PatchLog.Warn($"FrameGenNative: ABI mismatch (DLL={abi}, expected={ExpectedAbiVersion})");
                    return false;
                }

                s_RenderEventCallback = s_GetRenderEventCb();
                IsLoaded = s_RenderEventCallback != IntPtr.Zero;
                uint caps = s_GetCapabilities != null ? s_GetCapabilities() : 0u;
                SupportsTrackedCaptureAck = IsLoaded && ((caps & CapTrackedCaptureAck) != 0u);
                SupportsUiFallback = SupportsTrackedCaptureAck && (caps & CapUiFallback) != 0;
                if (IsLoaded)
                {
                    var st = GetStatus();
                    ActiveBackendCached = (FgBackendType)st.ActiveBackend;
                    ProxyActiveCached = st.ProxyActive != 0;
                    DynamicMfgSupportedCached = st.DlssgDynamicSupported != 0;
                    PatchLog.Info($"FrameGenNative bound: proxy={st.ProxyActive}, backend={st.ActiveBackend} ({st.BackendVersion}), caps=0x{caps:X} (ack={SupportsTrackedCaptureAck}), refresh={st.MonitorRefreshHz:0.#}Hz, dynMFG={st.DlssgDynamicSupported}, GPU=\"{st.GpuName}\"");
                }
                return IsLoaded;
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "FrameGenNative.TryBind failed");
                IsLoaded = false;
                return false;
            }
        }

        private static T Bind<T>(IntPtr hMod, string name) where T : Delegate
        {
            IntPtr p = GetProcAddress(hMod, name);
            return p != IntPtr.Zero ? Marshal.GetDelegateForFunctionPointer<T>(p) : null;
        }

        public static void SetConfig(in FgRuntimeConfig cfg, bool saveToIni)
        {
            if (!IsLoaded || s_SetConfig == null)
                return;
            FgRuntimeConfig copy = cfg;
            copy.StructSize = SizeOfRuntimeConfig;
            s_SetConfig(ref copy);
            if (saveToIni)
                s_SaveConfigToIni?.Invoke();
        }

        public static FgMetrics GetMetrics()
        {
            var m = new FgMetrics { StructSize = (uint)Marshal.SizeOf<FgMetrics>() };
            if (IsLoaded) s_GetMetrics?.Invoke(ref m);
            return m;
        }

        public static FgStatus GetStatus()
        {
            var st = new FgStatus { StructSize = SizeOfStatus };
            if (IsLoaded && s_GetStatus != null)
            {
                s_GetStatus(ref st);
                ActiveBackendCached = (FgBackendType)st.ActiveBackend;
                ProxyActiveCached = st.ProxyActive != 0;
                DynamicMfgSupportedCached = st.DlssgDynamicSupported != 0;
            }
            return st;
        }

        public static bool ShouldSuppressUnityUiBlit()
        {
            return IsLoaded && s_ShouldSuppressUi != null && s_ShouldSuppressUi() != 0;
        }

        public static void NotifyMainThreadFrameStart(ulong frameIndex)
        {
            if (IsLoaded && s_NotifyFrameStart != null)
                s_NotifyFrameStart(frameIndex);
        }

        public static void NotifyMainThreadFrameStartNext()
        {
            if (IsLoaded && s_NotifyFrameStart != null)
                s_NotifyFrameStart(++s_MainThreadFrameIndex);
        }

        public static void NotifyRenderSubmitPhase(int phase)
        {
            if (IsLoaded && s_NotifyRenderSubmitPhase != null)
                s_NotifyRenderSubmitPhase(phase);
        }

        public static void NotifyFocusChanged(bool hasFocus)
        {
            if (IsLoaded && s_NotifyRenderSubmitPhase != null)
                s_NotifyRenderSubmitPhase(hasFocus ? 101 : 100);
        }

        /// <summary>
        /// 将非托管 <see cref="FgTrackedFramePacket"/> 指针移交延迟释放队列，
        /// 仅在渲染线程把 <c>State</c> 写回 <c>2</c>（或从未入队 <c>0</c>）后才调用 <see cref="Marshal.FreeHGlobal"/>，
        /// 彻底杜绝清理/卸载时与在飞渲染线程事件的 Use-After-Free 竞争。
        /// </summary>
        public static void DeferFreeTrackedPackets(IntPtr[] slots)
        {
            if (slots == null)
                return;
            int nowFrame = SafeGetFrameCount();
            bool ackMode = SupportsTrackedCaptureAck;
            lock (s_DeferredFreeLock)
            {
                for (int i = 0; i < slots.Length; i++)
                {
                    if (slots[i] != IntPtr.Zero)
                    {
                        s_DeferredPackets.Add(new DeferredPacket
                        {
                            Ptr             = slots[i],
                            RequiresAck     = ackMode,
                            MinReleaseFrame = nowFrame + (ackMode ? 0 : 16),
                        });
                        slots[i] = IntPtr.Zero;
                    }
                }
            }
            PumpDeferredPacketFrees(waitBriefly: false);
        }

        public static unsafe void PumpDeferredPacketFrees(bool waitBriefly)
        {
            int attempts = waitBriefly ? 40 : 1;
            for (int a = 0; a < attempts; a++)
            {
                int nowFrame = SafeGetFrameCount();
                int remaining;
                lock (s_DeferredFreeLock)
                {
                    for (int i = s_DeferredPackets.Count - 1; i >= 0; i--)
                    {
                        var item = s_DeferredPackets[i];
                        if (item.Ptr == IntPtr.Zero)
                        {
                            s_DeferredPackets.RemoveAt(i);
                            continue;
                        }
                        if (item.RequiresAck)
                        {
                            var pkt = (FgTrackedFramePacket*)item.Ptr.ToPointer();
                            int st = System.Threading.Volatile.Read(ref pkt->State);
                            if (st != 1)
                            {
                                Marshal.FreeHGlobal(item.Ptr);
                                s_DeferredPackets.RemoveAt(i);
                            }
                        }
                        else if (nowFrame >= item.MinReleaseFrame || (waitBriefly && a >= 10))
                        {
                            Marshal.FreeHGlobal(item.Ptr);
                            s_DeferredPackets.RemoveAt(i);
                        }
                    }
                    remaining = s_DeferredPackets.Count;
                }
                if (remaining == 0 || !waitBriefly)
                    return;
                System.Threading.Thread.Sleep(2);
            }
        }

        private static int SafeGetFrameCount()
        {
            try { return UnityEngine.Time.frameCount; }
            catch { return 0; }
        }
    }
}
