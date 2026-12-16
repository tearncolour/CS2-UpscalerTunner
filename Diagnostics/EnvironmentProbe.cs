using System;
using System.Diagnostics;
using System.IO;
using UnityEngine;
using UnityEngine.Rendering;

namespace UpscalerTuner.Diagnostics
{
    /// <summary>
    /// 检测当前显卡、渲染后端，以及游戏根目录与插件目录的双份 nvngx_dlss.dll 版本冲突。
    /// 只读取文件元数据，不修改任何游戏安装文件。
    /// </summary>
    internal static class EnvironmentProbe
    {
        public const int NvidiaVendorId = 4318; // 0x10DE

        public const int AmdVendorId = 4098; // 0x1002

        public const int IntelVendorId = 32902; // 0x8086

        private static bool s_Probed;

        public static string GpuName { get; private set; } = "Unknown GPU";

        public static int GpuVendorId { get; private set; }

        public static GraphicsDeviceType GraphicsApi { get; private set; } = GraphicsDeviceType.Null;

        public static bool IsNvidia => GpuVendorId == NvidiaVendorId
            || (GpuName != null && GpuName.IndexOf("NVIDIA", StringComparison.OrdinalIgnoreCase) >= 0);

        public static bool IsAmd => GpuVendorId == AmdVendorId
            || (GpuName != null && (GpuName.IndexOf("AMD", StringComparison.OrdinalIgnoreCase) >= 0
                || GpuName.IndexOf("Radeon", StringComparison.OrdinalIgnoreCase) >= 0));

        public static bool IsDirect3D11 => GraphicsApi == GraphicsDeviceType.Direct3D11;

        public static bool IsRtx20Or30 { get; private set; }

        public static bool IsRdna3OrOlderAmd { get; private set; }

        public static string RootDlssVersion { get; private set; }

        public static string PluginDlssVersion { get; private set; }

        public static bool HasDlssDualDllConflict { get; private set; }

        public static void ProbeOnce()
        {
            if (s_Probed)
                return;
            s_Probed = true;

            try
            {
                GpuName = SystemInfo.graphicsDeviceName ?? "Unknown GPU";
                GpuVendorId = SystemInfo.graphicsDeviceVendorID;
                GraphicsApi = SystemInfo.graphicsDeviceType;
                IsRtx20Or30 = IsNvidia && DetectRtx20Or30(GpuName);
                IsRdna3OrOlderAmd = IsAmd && DetectRdna3OrOlder(GpuName);
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "Failed to query SystemInfo GPU details");
            }

            try
            {
                ProbeDlssDlls();
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "Failed to probe nvngx_dlss.dll versions");
            }
        }

        internal static bool DetectRtx20Or30(string gpuName)
        {
            if (string.IsNullOrEmpty(gpuName))
                return false;
            return gpuName.IndexOf("RTX 20", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("RTX 30", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("RTX A", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("Quadro RTX", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        internal static bool DetectRdna3OrOlder(string gpuName)
        {
            if (string.IsNullOrEmpty(gpuName))
                return false;
            // RDNA 4 is RX 90xx; RDNA 3 is RX 7xxx / 780M / 890M; older is RX 6xxx / 5xxx / Vega.
            if (gpuName.IndexOf("RX 9", StringComparison.OrdinalIgnoreCase) >= 0)
                return false;
            return gpuName.IndexOf("RX 7", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("RX 6", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("RX 5", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("780M", StringComparison.OrdinalIgnoreCase) >= 0
                || gpuName.IndexOf("760M", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static void ProbeDlssDlls()
        {
            string dataPath = Application.dataPath;
            if (string.IsNullOrEmpty(dataPath))
                return;

            string gameRoot = Path.GetDirectoryName(dataPath);
            if (string.IsNullOrEmpty(gameRoot))
                return;

            ReprobeDlssDlls(gameRoot);
        }

        internal static void ReprobeDlssDlls(string gameRoot)
        {
            if (string.IsNullOrEmpty(gameRoot))
                return;

            string rootDll = Path.Combine(gameRoot, "nvngx_dlss.dll");
            string pluginDll = Path.Combine(gameRoot, "Cities2_Data", "Plugins", "x86_64", "nvngx_dlss.dll");

            RootDlssVersion = TryGetFileVersion(rootDll);
            PluginDlssVersion = TryGetFileVersion(pluginDll);

            if (!string.IsNullOrEmpty(RootDlssVersion) && !string.IsNullOrEmpty(PluginDlssVersion))
            {
                HasDlssDualDllConflict = CompareVersionStrings(RootDlssVersion, PluginDlssVersion) < 0;
            }
            else
            {
                HasDlssDualDllConflict = false;
            }
        }

        internal static int CompareVersionStrings(string a, string b)
        {
            if (Version.TryParse(a, out var va) && Version.TryParse(b, out var vb))
                return va.CompareTo(vb);
            return string.Compare(a, b, StringComparison.OrdinalIgnoreCase);
        }

        private static string TryGetFileVersion(string path)
        {
            if (!File.Exists(path))
                return null;
            var info = FileVersionInfo.GetVersionInfo(path);
            if (!string.IsNullOrEmpty(info.FileVersion))
                return info.FileVersion.Replace(',', '.').Replace(" ", string.Empty);
            return $"{info.FileMajorPart}.{info.FileMinorPart}.{info.FileBuildPart}.{info.FilePrivatePart}";
        }

        public static string FormatApiShort()
        {
            switch (GraphicsApi)
            {
                case GraphicsDeviceType.Direct3D11: return "DX11";
                case GraphicsDeviceType.Direct3D12: return "DX12";
                case GraphicsDeviceType.Vulkan: return "Vulkan";
                default: return GraphicsApi.ToString();
            }
        }
    }
}
