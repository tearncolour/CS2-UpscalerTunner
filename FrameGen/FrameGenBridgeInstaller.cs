using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using Colossal.IO.AssetDatabase;
using Colossal.PSI.Environment;
using Game.Modding;
using Game.SceneFlow;
using UnityEngine;

namespace UpscalerTuner.FrameGen
{
    /// <summary>
    /// 负责原生插帧桥接组件（游戏根目录 <c>dxgi.dll</c> + <c>UpscalerTuner_FG\</c>）的随包检测、
    /// SHA-256 校验、热替换安装/更新、第三方 <c>dxgi.dll</c> 冲突保护与安全卸载。
    /// <para>
    /// 载荷文件以 <c>.payload</c> 扩展名存放在 Mod 自身目录的 <c>FGPayload\</c> 中（无论是 Paradox Mods 订阅目录
    /// <c>.cache\Mods\mods_subscribed\&lt;id&gt;\</c> 还是本地 <c>Mods\UpscalerTuner\</c> 均可自动定位），
    /// 避免 CS2 模组加载器把原生 C++ DLL 当作托管程序集扫描加载。
    /// </para>
    /// </summary>
    internal static class FrameGenBridgeInstaller
    {
        public enum InstallState
        {
            /// <summary>包内缺少 FGPayload 文件，或游戏根目录不可写。</summary>
            Unavailable = 0,
            /// <summary>尚未安装原生插帧组件（可一键安装并重启）。</summary>
            NotInstalled = 1,
            /// <summary>已安装且所有文件哈希与当前 Mod 版本一致。</summary>
            Installed = 2,
            /// <summary>已安装，但 Mod 内含更新版本的原生组件或有文件缺失/不一致。</summary>
            NeedsUpdate = 3,
            /// <summary>游戏根目录已存在非本 Mod 的第三方 dxgi.dll（如 OptiScaler / ReShade），拒绝覆盖。</summary>
            Conflict = 4,
        }

        private sealed class FileSpec
        {
            public string TargetRelative;
            public string PayloadFileName;
        }

        private sealed class Manifest
        {
            public string Version = string.Empty;
            public string InstalledAt = string.Empty;
            public readonly Dictionary<string, string> Files = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        }

        public const string kFgFolderName = "UpscalerTuner_FG";

        public const string kPayloadFolderName = "FGPayload";

        private const string kManifestFileName = "install.manifest";

        private const string kOldSuffix = ".ut-old-";

        private static readonly FileSpec[] s_FileSpecs =
        {
            new FileSpec { TargetRelative = "dxgi.dll", PayloadFileName = "dxgi.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\UpscalerTunerFG.dll", PayloadFileName = "UpscalerTunerFG.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\amd_fidelityfx_loader_dx12.dll", PayloadFileName = "amd_fidelityfx_loader_dx12.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\amd_fidelityfx_framegeneration_dx12.dll", PayloadFileName = "amd_fidelityfx_framegeneration_dx12.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\sl.interposer.dll", PayloadFileName = "sl.interposer.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\sl.common.dll", PayloadFileName = "sl.common.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\sl.dlss_g.dll", PayloadFileName = "sl.dlss_g.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\sl.reflex.dll", PayloadFileName = "sl.reflex.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\sl.pcl.dll", PayloadFileName = "sl.pcl.dll.payload" },
            new FileSpec { TargetRelative = kFgFolderName + "\\nvngx_dlssg.dll", PayloadFileName = "nvngx_dlssg.dll.payload" },
        };

        private static InstallState s_CurrentState = InstallState.Unavailable;

        private static int s_LastAutoRetryTick;

        private static IMod s_ModInstance;

        private static string s_ResolvedModDirectory = string.Empty;

        public static InstallState CurrentState
        {
            get
            {
                if (s_CurrentState == InstallState.Unavailable)
                {
                    int now = Environment.TickCount;
                    if (unchecked(now - s_LastAutoRetryTick) >= 2000)
                    {
                        s_LastAutoRetryTick = now;
                        RefreshState();
                    }
                }
                return s_CurrentState;
            }
            private set => s_CurrentState = value;
        }

        public static string PayloadVersion { get; private set; } = string.Empty;

        public static string InstalledVersion { get; private set; } = string.Empty;

        public static string ConflictInfo { get; private set; } = string.Empty;

        public static string UnavailableReason { get; private set; } = string.Empty;

        public static string LastOperationError { get; private set; } = string.Empty;

        public static bool RestartPending { get; private set; }

        internal static string OverrideGameDirectory = null;

        internal static string OverridePayloadDirectory = null;

        internal static string OverrideUserDataDirectory = null;

        internal static bool DisableAssemblyLocationFallback = false;

        public static void Initialize(IMod mod)
        {
            s_ModInstance = mod;
            s_ResolvedModDirectory = string.Empty;
        }

        public static string ModDirectory
        {
            get
            {
                if (!string.IsNullOrEmpty(s_ResolvedModDirectory) && HasPayloadDir(s_ResolvedModDirectory))
                    return s_ResolvedModDirectory;

                string resolved = ResolveModDirectory();
                if (!string.IsNullOrEmpty(resolved))
                    s_ResolvedModDirectory = resolved;
                return resolved;
            }
        }

        private static bool HasPayloadDir(string modDir)
        {
            if (string.IsNullOrEmpty(modDir))
                return false;
            try
            {
                return File.Exists(Path.Combine(modDir, kPayloadFolderName, "dxgi.dll.payload"));
            }
            catch
            {
                return false;
            }
        }

        private static string ResolveModDirectory()
        {
            // 第 1 级：CS2 官方 ModManager.TryGetExecutableAsset（支持 Paradox Mods 内存加载与本地 Mod）
            try
            {
                var mm = GameManager.instance?.modManager;
                if (mm != null)
                {
                    if (s_ModInstance != null && mm.TryGetExecutableAsset(s_ModInstance, out ExecutableAsset assetByMod) && !string.IsNullOrEmpty(assetByMod?.path))
                    {
                        string dir = Path.GetDirectoryName(assetByMod.path);
                        if (HasPayloadDir(dir))
                            return dir;
                    }
                    if (mm.TryGetExecutableAsset(typeof(Mod).Assembly, out ExecutableAsset assetByAsm) && !string.IsNullOrEmpty(assetByAsm?.path))
                    {
                        string dir = Path.GetDirectoryName(assetByAsm.path);
                        if (HasPayloadDir(dir))
                            return dir;
                    }
                }
            }
            catch
            {
            }

            // 第 2 级：Assembly.Location / Assembly.CodeBase（适用于本地 Assembly.LoadFrom 与离线测试）
            if (!DisableAssemblyLocationFallback)
            {
                try
                {
                    string loc = typeof(Mod).Assembly.Location;
                    if (!string.IsNullOrEmpty(loc))
                    {
                        string dir = Path.GetDirectoryName(loc);
                        if (HasPayloadDir(dir))
                            return dir;
                    }
                }
                catch
                {
                }

                try
                {
                    string codeBase = typeof(Mod).Assembly.CodeBase;
                    if (!string.IsNullOrEmpty(codeBase))
                    {
                        string localPath = new Uri(codeBase).LocalPath;
                        string dir = Path.GetDirectoryName(localPath);
                        if (HasPayloadDir(dir))
                            return dir;
                    }
                }
                catch
                {
                }
            }

            // 第 3 级：直接按 CS2 UserData 目录扫描 Paradox Mods 订阅缓存与本地 Mods 目录（零依赖 ModManager/Assembly.Location）
            try
            {
                string userData = !string.IsNullOrEmpty(OverrideUserDataDirectory)
                    ? OverrideUserDataDirectory
                    : EnvPath.kUserDataPath;

                if (!string.IsNullOrEmpty(userData) && Directory.Exists(userData))
                {
                    string found = FindModDirInPmodRoot(Path.Combine(userData, ".cache", "Mods", "pdx_mods"))
                        ?? FindModDirInPmodRoot(Path.Combine(userData, ".cache", "Mods", "mods_subscribed"))
                        ?? FindModDirInLocalRoot(Path.Combine(userData, "Mods"))
                        ?? FindModDirInLocalRoot(Path.Combine(userData, ".cache", "Mods", "local"));
                    if (!string.IsNullOrEmpty(found))
                        return found;
                }
            }
            catch
            {
            }

            return string.Empty;
        }

        private static string FindModDirInPmodRoot(string pdxRoot)
        {
            if (string.IsNullOrEmpty(pdxRoot) || !Directory.Exists(pdxRoot))
                return null;

            try
            {
                // 优先匹配官方 ModId 170832_* 并按修订号降序取最新版本
                var idDirs = Directory.GetDirectories(pdxRoot, "170832_*")
                    .Where(HasPayloadDir)
                    .OrderByDescending(ParseTrailingRevision)
                    .ThenByDescending(Directory.GetLastWriteTimeUtc)
                    .ToList();
                if (idDirs.Count > 0)
                    return idDirs[0];

                // 兜底：若被重新发布为其他 ModId，匹配包含 UpscalerTuner.dll 与 FGPayload 的目录
                var anyDirs = Directory.GetDirectories(pdxRoot)
                    .Where(d => File.Exists(Path.Combine(d, "UpscalerTuner.dll")) && HasPayloadDir(d))
                    .OrderByDescending(Directory.GetLastWriteTimeUtc)
                    .ToList();
                if (anyDirs.Count > 0)
                    return anyDirs[0];
            }
            catch
            {
            }

            return null;
        }

        private static string FindModDirInLocalRoot(string localRoot)
        {
            if (string.IsNullOrEmpty(localRoot) || !Directory.Exists(localRoot))
                return null;

            try
            {
                string standard = Path.Combine(localRoot, Mod.Name);
                if (HasPayloadDir(standard))
                    return standard;

                foreach (string dir in Directory.GetDirectories(localRoot))
                {
                    if (File.Exists(Path.Combine(dir, "UpscalerTuner.dll")) && HasPayloadDir(dir))
                        return dir;
                }
            }
            catch
            {
            }

            return null;
        }

        private static int ParseTrailingRevision(string dirPath)
        {
            string name = Path.GetFileName(dirPath);
            if (string.IsNullOrEmpty(name))
                return 0;
            int idx = name.LastIndexOf('_');
            if (idx >= 0 && idx + 1 < name.Length && int.TryParse(name.Substring(idx + 1), out int rev))
                return rev;
            return 0;
        }

        public static string PayloadDirectory => !string.IsNullOrEmpty(OverridePayloadDirectory)
            ? OverridePayloadDirectory
            : (string.IsNullOrEmpty(ModDirectory) ? string.Empty : Path.Combine(ModDirectory, kPayloadFolderName));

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

        public static string InstallDirectory => string.IsNullOrEmpty(GameDirectory)
            ? string.Empty
            : Path.Combine(GameDirectory, kFgFolderName);

        private static string ManifestPath => string.IsNullOrEmpty(InstallDirectory)
            ? string.Empty
            : Path.Combine(InstallDirectory, kManifestFileName);

        public static string CurrentModVersion
        {
            get
            {
                try
                {
                    var v = typeof(Mod).Assembly.GetName().Version;
                    return v != null ? $"{v.Major}.{v.Minor}.{v.Build}" : "2.2.0";
                }
                catch
                {
                    return "2.2.0";
                }
            }
        }

        /// <summary>清理上次更新或卸载时因 DLL 被占用而改名留下的 <c>*.ut-old-*</c> 残留文件。</summary>
        public static void CleanupOldFiles()
        {
            string game = GameDirectory;
            if (string.IsNullOrEmpty(game))
                return;

            foreach (string dir in new[] { game, InstallDirectory })
            {
                try
                {
                    if (string.IsNullOrEmpty(dir) || !Directory.Exists(dir))
                        continue;

                    foreach (string file in Directory.GetFiles(dir, "*" + kOldSuffix + "*"))
                    {
                        try
                        {
                            File.Delete(file);
                        }
                        catch
                        {
                        }
                    }

                    // 卸载完成后若目录已空，顺带移除空目录
                    if (string.Equals(dir, InstallDirectory, StringComparison.OrdinalIgnoreCase)
                        && !File.Exists(ManifestPath)
                        && !File.Exists(Path.Combine(dir, "UpscalerTunerFG.dll"))
                        && !Directory.EnumerateFileSystemEntries(dir).Any())
                    {
                        Directory.Delete(dir);
                    }
                }
                catch (Exception ex)
                {
                    PatchLog.Warn(ex, $"CleanupOldFiles failed in {dir}");
                }
            }
        }

        public static InstallState RefreshState()
        {
            ConflictInfo = string.Empty;
            InstalledVersion = string.Empty;
            UnavailableReason = string.Empty;
            PayloadVersion = CurrentModVersion;
            s_LastAutoRetryTick = Environment.TickCount;

            try
            {
                string game = GameDirectory;
                string payloadDir = PayloadDirectory;
                if (string.IsNullOrEmpty(game))
                {
                    UnavailableReason = "Game directory unavailable";
                    CurrentState = InstallState.Unavailable;
                    return s_CurrentState;
                }
                if (string.IsNullOrEmpty(payloadDir) || !Directory.Exists(payloadDir))
                {
                    UnavailableReason = "FGPayload folder not found in mod directory";
                    CurrentState = InstallState.Unavailable;
                    return s_CurrentState;
                }

                foreach (var spec in s_FileSpecs)
                {
                    if (!File.Exists(Path.Combine(payloadDir, spec.PayloadFileName)))
                    {
                        UnavailableReason = "Missing payload file: " + spec.PayloadFileName;
                        CurrentState = InstallState.Unavailable;
                        return s_CurrentState;
                    }
                }

                if (!IsWritable(game))
                {
                    UnavailableReason = "Game directory is not writable: " + game;
                    CurrentState = InstallState.Unavailable;
                    return s_CurrentState;
                }

                string dxgiPath = Path.Combine(game, "dxgi.dll");
                string fgDllPath = Path.Combine(InstallDirectory, "UpscalerTunerFG.dll");
                var manifest = ReadManifest(ManifestPath);

                if (manifest == null)
                {
                    if (File.Exists(dxgiPath))
                    {
                        // 必须通过载荷 SHA-256 或本 Mod 代理二进制标识确认 dxgi.dll 归属；
                        // 即使目录中残留旧 UpscalerTunerFG.dll，也绝不把第三方 ReShade/SpecialK/OptiScaler 的 dxgi.dll 误判为本 Mod！
                        if (IsOurDxgiProxy(dxgiPath, payloadDir))
                        {
                            InstalledVersion = "manual";
                            bool allMatch = AllFilesMatchPayload(game, payloadDir);
                            CurrentState = allMatch ? InstallState.Installed : InstallState.NeedsUpdate;
                            return s_CurrentState;
                        }

                        ConflictInfo = DescribeDll(dxgiPath);
                        CurrentState = InstallState.Conflict;
                        return s_CurrentState;
                    }

                    CurrentState = InstallState.NotInstalled;
                    return s_CurrentState;
                }

                // 即便存在 manifest，也要复核当前根目录 dxgi.dll 未被第三方覆盖
                if (File.Exists(dxgiPath)
                    && !(manifest.Files.TryGetValue("dxgi.dll", out string manifestDxgiHash)
                        && string.Equals(ComputeSha256(dxgiPath), manifestDxgiHash, StringComparison.OrdinalIgnoreCase))
                    && !IsOurDxgiProxy(dxgiPath, payloadDir))
                {
                    ConflictInfo = DescribeDll(dxgiPath);
                    CurrentState = InstallState.Conflict;
                    return s_CurrentState;
                }

                InstalledVersion = manifest.Version;
                bool upToDate = AllFilesMatchPayload(game, payloadDir);
                CurrentState = upToDate ? InstallState.Installed : InstallState.NeedsUpdate;
                return s_CurrentState;
            }
            catch (Exception ex)
            {
                UnavailableReason = ex.Message;
                CurrentState = InstallState.Unavailable;
                PatchLog.Warn(ex, "FrameGenBridgeInstaller.RefreshState failed");
                return s_CurrentState;
            }
        }

        /// <summary>安装或更新全部原生插帧组件到游戏根目录；已加载中的 DLL 通过重命名热替换。</summary>
        public static bool InstallOrUpdate(out string error)
        {
            error = string.Empty;
            LastOperationError = string.Empty;

            var state = RefreshState();
            if (state == InstallState.Unavailable)
            {
                error = "FGPayload missing or game directory not writable";
                LastOperationError = error;
                PatchLog.Warn("FrameGenBridgeInstaller: " + error);
                return false;
            }
            if (state == InstallState.Conflict)
            {
                error = $"Third-party dxgi.dll detected ({ConflictInfo}); refusing to overwrite";
                LastOperationError = error;
                PatchLog.Warn("FrameGenBridgeInstaller: " + error);
                return false;
            }

            string game = GameDirectory;
            string payloadDir = PayloadDirectory;

            try
            {
                Directory.CreateDirectory(InstallDirectory);

                var manifest = new Manifest
                {
                    Version = CurrentModVersion,
                    InstalledAt = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"),
                };

                foreach (var spec in s_FileSpecs)
                {
                    string src = Path.Combine(payloadDir, spec.PayloadFileName);
                    string dst = Path.Combine(game, spec.TargetRelative);
                    string dstDir = Path.GetDirectoryName(dst);
                    if (!string.IsNullOrEmpty(dstDir))
                        Directory.CreateDirectory(dstDir);

                    string srcHash = ComputeSha256(src);
                    bool needCopy = !File.Exists(dst) || !string.Equals(ComputeSha256(dst), srcHash, StringComparison.OrdinalIgnoreCase);
                    if (needCopy)
                    {
                        MoveAside(dst);
                        File.Copy(src, dst, overwrite: true);
                    }
                    manifest.Files[spec.TargetRelative] = srcHash;
                }

                WriteManifest(ManifestPath, manifest);
                EnsureIniProxyEnabled(Path.Combine(InstallDirectory, "UpscalerTunerFG.ini"), enabled: true);

                RestartPending = true;
                RefreshState();
                PatchLog.Info($"FrameGenBridgeInstaller: installed/updated native FG bridge v{CurrentModVersion} to {game}");
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                LastOperationError = error;
                PatchLog.Warn(ex, "FrameGenBridgeInstaller.InstallOrUpdate failed");
                RefreshState();
                return false;
            }
        }

        /// <summary>安全卸载本 Mod 安装的原生插帧组件（仅删除哈希匹配或确认属于本 Mod 的文件）。</summary>
        public static bool Uninstall(out string error)
        {
            error = string.Empty;
            LastOperationError = string.Empty;

            string game = GameDirectory;
            if (string.IsNullOrEmpty(game))
            {
                error = "Game directory unavailable";
                LastOperationError = error;
                return false;
            }

            try
            {
                var manifest = ReadManifest(ManifestPath);
                int removed = 0;

                if (manifest != null)
                {
                    foreach (var kv in manifest.Files)
                    {
                        string target = Path.Combine(game, kv.Key);
                        if (!File.Exists(target))
                            continue;
                        if (!string.Equals(ComputeSha256(target), kv.Value, StringComparison.OrdinalIgnoreCase))
                        {
                            PatchLog.Warn($"FrameGenBridgeInstaller: skipped modified file {kv.Key}");
                            continue;
                        }
                        MoveAside(target);
                        removed++;
                    }
                }
                else if (File.Exists(Path.Combine(InstallDirectory, "UpscalerTunerFG.dll")))
                {
                    // 兼容此前用 Install.bat 手动安装但尚无 install.manifest 的情况：
                    // 对 dxgi.dll 必须先确认确实属于本 Mod（SHA-256 或导出符号标识），绝不误删第三方代理！
                    string payloadDir = PayloadDirectory;
                    foreach (var spec in s_FileSpecs)
                    {
                        string target = Path.Combine(game, spec.TargetRelative);
                        if (!File.Exists(target))
                            continue;
                        if (string.Equals(spec.TargetRelative, "dxgi.dll", StringComparison.OrdinalIgnoreCase)
                            && !IsOurDxgiProxy(target, payloadDir))
                        {
                            PatchLog.Warn("FrameGenBridgeInstaller: skipped foreign dxgi.dll during manifest-less uninstall");
                            continue;
                        }
                        MoveAside(target);
                        removed++;
                    }
                }

                TryDeleteFile(ManifestPath);
                TryDeleteFile(Path.Combine(InstallDirectory, "UpscalerTunerFG.ini"));
                TryDeleteFile(Path.Combine(InstallDirectory, "UpscalerTunerFG.log"));
                try
                {
                    if (Directory.Exists(InstallDirectory) && !Directory.EnumerateFileSystemEntries(InstallDirectory).Any())
                        Directory.Delete(InstallDirectory);
                }
                catch
                {
                }

                RestartPending = true;
                RefreshState();
                PatchLog.Info($"FrameGenBridgeInstaller: uninstalled native FG bridge ({removed} files removed)");
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                LastOperationError = error;
                PatchLog.Warn(ex, "FrameGenBridgeInstaller.Uninstall failed");
                RefreshState();
                return false;
            }
        }

        private static bool AllFilesMatchPayload(string game, string payloadDir)
        {
            foreach (var spec in s_FileSpecs)
            {
                string src = Path.Combine(payloadDir, spec.PayloadFileName);
                string dst = Path.Combine(game, spec.TargetRelative);
                if (!File.Exists(dst))
                    return false;

                var srcInfo = new FileInfo(src);
                var dstInfo = new FileInfo(dst);
                if (srcInfo.Length != dstInfo.Length)
                    return false;

                if (!string.Equals(ComputeSha256(src), ComputeSha256(dst), StringComparison.OrdinalIgnoreCase))
                    return false;
            }
            return true;
        }

        /// <summary>Windows 上已加载的 DLL 不能删除，但可同卷改名移走；下次启动由 <see cref="CleanupOldFiles"/> 自动清理。</summary>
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

        private static void TryDeleteFile(string path)
        {
            try
            {
                if (!string.IsNullOrEmpty(path) && File.Exists(path))
                    File.Delete(path);
            }
            catch
            {
            }
        }

        private static void EnsureIniProxyEnabled(string iniPath, bool enabled)
        {
            try
            {
                if (!File.Exists(iniPath))
                    return;
                string[] lines = File.ReadAllLines(iniPath);
                bool found = false;
                for (int i = 0; i < lines.Length; i++)
                {
                    if (lines[i].TrimStart().StartsWith("ProxyEnabled=", StringComparison.OrdinalIgnoreCase))
                    {
                        lines[i] = "ProxyEnabled=" + (enabled ? "1" : "0");
                        found = true;
                    }
                    else if (enabled && lines[i].TrimStart().StartsWith("PreferredBackend=0", StringComparison.OrdinalIgnoreCase))
                    {
                        lines[i] = "PreferredBackend=1";
                    }
                    else if (enabled && lines[i].TrimStart().StartsWith("Enabled=0", StringComparison.OrdinalIgnoreCase))
                    {
                        lines[i] = "Enabled=1";
                    }
                }
                if (found)
                    File.WriteAllLines(iniPath, lines, new UTF8Encoding(false));
            }
            catch
            {
            }
        }

        private static Manifest ReadManifest(string path)
        {
            try
            {
                if (string.IsNullOrEmpty(path) || !File.Exists(path))
                    return null;
                var m = new Manifest();
                foreach (string raw in File.ReadAllLines(path))
                {
                    string line = raw.Trim();
                    if (line.Length == 0 || line.StartsWith("#"))
                        continue;
                    int eq = line.IndexOf('=');
                    if (eq <= 0)
                        continue;
                    string k = line.Substring(0, eq).Trim();
                    string v = line.Substring(eq + 1).Trim();
                    if (k.Equals("version", StringComparison.OrdinalIgnoreCase)) m.Version = v;
                    else if (k.Equals("installed", StringComparison.OrdinalIgnoreCase)) m.InstalledAt = v;
                    else if (k.StartsWith("file:", StringComparison.OrdinalIgnoreCase)) m.Files[k.Substring(5)] = v;
                }
                return m.Files.Count > 0 ? m : null;
            }
            catch
            {
                return null;
            }
        }

        private static void WriteManifest(string path, Manifest manifest)
        {
            var sb = new StringBuilder();
            sb.AppendLine("# UpscalerTuner Native FrameGen Bridge Install Manifest");
            sb.AppendLine("version=" + manifest.Version);
            sb.AppendLine("installed=" + manifest.InstalledAt);
            foreach (var kv in manifest.Files)
                sb.AppendLine("file:" + kv.Key + "=" + kv.Value);
            File.WriteAllText(path, sb.ToString(), new UTF8Encoding(false));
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

        private static string DescribeDll(string path)
        {
            try
            {
                var info = FileVersionInfo.GetVersionInfo(path);
                if (!string.IsNullOrWhiteSpace(info.ProductName))
                    return info.ProductName.Trim();
                if (!string.IsNullOrWhiteSpace(info.OriginalFilename))
                    return info.OriginalFilename.Trim();
            }
            catch
            {
            }
            return "unknown dxgi.dll";
        }

        /// <summary>
        /// 通过当前载荷 SHA-256 或本 Mod 代理独有的二进制导出标记（<c>UtFg_WrapDxgiFactory</c>）验证 <c>dxgi.dll</c> 归属，
        /// 防止与第三方 <c>dxgi.dll</c>（ReShade / SpecialK / OptiScaler）共存时误覆盖或误删。
        /// </summary>
        private static bool IsOurDxgiProxy(string dxgiPath, string payloadDir)
        {
            if (string.IsNullOrEmpty(dxgiPath) || !File.Exists(dxgiPath))
                return false;

            try
            {
                if (!string.IsNullOrEmpty(payloadDir))
                {
                    string payloadDxgi = Path.Combine(payloadDir, "dxgi.dll.payload");
                    if (File.Exists(payloadDxgi)
                        && string.Equals(ComputeSha256(dxgiPath), ComputeSha256(payloadDxgi), StringComparison.OrdinalIgnoreCase))
                    {
                        return true;
                    }
                }

                // 兼容较旧版本手装 dxgi.dll（检查 dxgi_proxy.cpp 自 v2.0 起的唯一 ASCII 符号名）
                byte[] needle = Encoding.ASCII.GetBytes("UtFg_WrapDxgiFactory");
                using (var fs = new FileStream(dxgiPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    if (fs.Length < needle.Length || fs.Length > 4 * 1024 * 1024)
                        return false;
                    byte[] buf = new byte[(int)fs.Length];
                    int read = 0;
                    while (read < buf.Length)
                    {
                        int n = fs.Read(buf, read, buf.Length - read);
                        if (n <= 0) break;
                        read += n;
                    }
                    int limit = read - needle.Length;
                    for (int i = 0; i <= limit; i++)
                    {
                        if (buf[i] != needle[0])
                            continue;
                        bool match = true;
                        for (int j = 1; j < needle.Length; j++)
                        {
                            if (buf[i + j] != needle[j]) { match = false; break; }
                        }
                        if (match)
                            return true;
                    }
                }
            }
            catch
            {
            }
            return false;
        }

        private static string ComputeSha256(string path)
        {
            using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            using (var sha = SHA256.Create())
            {
                byte[] hash = sha.ComputeHash(stream);
                var sb = new StringBuilder(hash.Length * 2);
                for (int i = 0; i < hash.Length; i++)
                    sb.Append(hash[i].ToString("X2"));
                return sb.ToString();
            }
        }
    }
}
