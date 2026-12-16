using System;
using System.Diagnostics;
using System.IO;
using UnityEngine;

namespace UpscalerTuner.Diagnostics
{
    /// <summary>
    /// 为 Paradox Mods 订阅玩家提供游戏内一键修复/还原 CS2 自带双份 <c>nvngx_dlss.dll</c> 遮蔽冲突的能力：
    /// <list type="bullet">
    /// <item>先将游戏根目录旧版 <c>nvngx_dlss.dll</c> 备份为 <c>nvngx_dlss.dll.bak</c>（若尚未备份）；</item>
    /// <item>通过同卷改名热替换（<c>*.ut-old-*</c>）移走正在被 <c>Cities2.exe</c> 加载的旧版 DLL；</item>
    /// <item>将 <c>Cities2_Data\Plugins\x86_64\nvngx_dlss.dll</c>（DLSS 4.5）复制到游戏根目录并核对版本号；</item>
    /// <item>下次启动由 <c>FrameGenBridgeInstaller.CleanupOldFiles()</c> 自动清理 <c>*.ut-old-*</c> 残留；</item>
    /// <item>随时支持通过 <see cref="RestoreBackup"/> 无损还原原版 <c>nvngx_dlss.dll.bak</c>。</item>
    /// </list>
    /// </summary>
    internal static class DlssShadowFixer
    {
        private const string kOldSuffix = ".ut-old-";

        internal static string OverrideGameDirectory = null;

        public static string LastOperationError { get; private set; } = string.Empty;

        public static string GameDirectory
        {
            get
            {
                if (!string.IsNullOrEmpty(OverrideGameDirectory))
                    return OverrideGameDirectory;
                try
                {
                    string dataPath = Application.dataPath;
                    return string.IsNullOrEmpty(dataPath) ? string.Empty : Path.GetDirectoryName(dataPath);
                }
                catch
                {
                    return string.Empty;
                }
            }
        }

        public static string RootDllPath => string.IsNullOrEmpty(GameDirectory)
            ? string.Empty
            : Path.Combine(GameDirectory, "nvngx_dlss.dll");

        public static string BackupDllPath => string.IsNullOrEmpty(GameDirectory)
            ? string.Empty
            : Path.Combine(GameDirectory, "nvngx_dlss.dll.bak");

        public static string PluginDllPath => string.IsNullOrEmpty(GameDirectory)
            ? string.Empty
            : Path.Combine(GameDirectory, "Cities2_Data", "Plugins", "x86_64", "nvngx_dlss.dll");

        public static bool HasBackup
        {
            get
            {
                string bak = BackupDllPath;
                return !string.IsNullOrEmpty(bak) && File.Exists(bak);
            }
        }

        /// <summary>备份根目录旧版 nvngx_dlss.dll 并同步替换为 Plugins 目录中的 DLSS 4.5 版本。</summary>
        public static bool FixShadowing(out string error)
        {
            error = string.Empty;
            LastOperationError = string.Empty;

            string game = GameDirectory;
            string root = RootDllPath;
            string bak = BackupDllPath;
            string plugin = PluginDllPath;

            if (string.IsNullOrEmpty(game) || !File.Exists(root) || !File.Exists(plugin))
            {
                error = "nvngx_dlss.dll not found in game root or Cities2_Data/Plugins/x86_64";
                LastOperationError = error;
                PatchLog.Warn("DlssShadowFixer: " + error);
                return false;
            }

            if (!IsWritable(game))
            {
                error = "Game directory is not writable (try running Cities2 as administrator once)";
                LastOperationError = error;
                PatchLog.Warn("DlssShadowFixer: " + error);
                return false;
            }

            try
            {
                string oldVer = TryGetFileVersion(root);
                string newVer = TryGetFileVersion(plugin);

                if (!File.Exists(bak))
                {
                    File.Copy(root, bak, overwrite: false);
                }

                MoveAside(root);
                File.Copy(plugin, root, overwrite: true);

                string verifyVer = TryGetFileVersion(root);
                if (!string.Equals(verifyVer, newVer, StringComparison.OrdinalIgnoreCase))
                {
                    error = $"Version mismatch after copy (got {verifyVer}, expected {newVer})";
                    LastOperationError = error;
                    PatchLog.Warn("DlssShadowFixer: " + error);
                    return false;
                }

                EnvironmentProbe.ReprobeDlssDlls(game);
                PatchLog.Info($"DlssShadowFixer: backed up root nvngx_dlss.dll ({oldVer}) to .bak and synced DLSS ({verifyVer})");
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                LastOperationError = error;
                PatchLog.Warn(ex, "DlssShadowFixer.FixShadowing failed");
                return false;
            }
        }

        /// <summary>将 nvngx_dlss.dll.bak 无损还原回游戏根目录 nvngx_dlss.dll。</summary>
        public static bool RestoreBackup(out string error)
        {
            error = string.Empty;
            LastOperationError = string.Empty;

            string game = GameDirectory;
            string root = RootDllPath;
            string bak = BackupDllPath;

            if (string.IsNullOrEmpty(game) || !File.Exists(bak))
            {
                error = "nvngx_dlss.dll.bak not found";
                LastOperationError = error;
                PatchLog.Warn("DlssShadowFixer: " + error);
                return false;
            }

            if (!IsWritable(game))
            {
                error = "Game directory is not writable";
                LastOperationError = error;
                PatchLog.Warn("DlssShadowFixer: " + error);
                return false;
            }

            try
            {
                MoveAside(root);
                File.Move(bak, root);
                EnvironmentProbe.ReprobeDlssDlls(game);
                PatchLog.Info($"DlssShadowFixer: restored original nvngx_dlss.dll ({TryGetFileVersion(root)}) from backup");
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                LastOperationError = error;
                PatchLog.Warn(ex, "DlssShadowFixer.RestoreBackup failed");
                return false;
            }
        }

        private static void MoveAside(string path)
        {
            if (!File.Exists(path))
                return;
            try
            {
                File.Delete(path);
            }
            catch
            {
                File.Move(path, path + kOldSuffix + DateTime.UtcNow.Ticks);
            }
        }

        private static bool IsWritable(string dir)
        {
            try
            {
                string probe = Path.Combine(dir, ".upscalertuner_write_probe");
                File.WriteAllText(probe, string.Empty);
                File.Delete(probe);
                return true;
            }
            catch
            {
                return false;
            }
        }

        private static string TryGetFileVersion(string path)
        {
            if (!File.Exists(path))
                return string.Empty;
            var info = FileVersionInfo.GetVersionInfo(path);
            if (!string.IsNullOrEmpty(info.FileVersion))
                return info.FileVersion.Replace(',', '.').Replace(" ", string.Empty);
            return $"{info.FileMajorPart}.{info.FileMinorPart}.{info.FileBuildPart}.{info.FilePrivatePart}";
        }
    }
}
