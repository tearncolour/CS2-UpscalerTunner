using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Colossal.PSI.Environment;
using UnityEngine;
using UpscalerTuner.FrameGen;

namespace UpscalerTuner.Diagnostics
{
    /// <summary>
    /// 检测并一键安全清理本地旧版 <c>UpscalerTuner</c> 残留、重复本地副本、旧版 Paradox Mods (<c>170832_*</c>)
    /// 多版本缓存及 <c>*.ut-old-*</c> 临时文件；遇到当前进程锁定的 DLL/目录时，交由
    /// <see cref="GameRestarter.Restart(IEnumerable{string})"/> 在游戏完全退出后自动删除并重启。
    /// <para>
    /// 安全红线：绝不触碰 <c>ModsSettings\UpscalerTuner\</c> 用户配置、绝不触碰第三方 <c>dxgi.dll</c>
    /// 或 <c>nvngx_dlss.dll.bak</c>、绝不触碰含 <c>.csproj</c>/<c>.git</c> 的源码目录。
    /// </para>
    /// </summary>
    internal static class LocalLegacyCleaner
    {
        private const string kPmodId = "170832";
        private const string kOldSuffix = ".ut-old-";
        private const int kMaxScanDepth = 3;

        private static readonly Regex s_PmodRevRegex = new Regex(@"^170832(?:_(\d+))?$", RegexOptions.IgnoreCase | RegexOptions.Compiled);

        private static readonly object s_Lock = new object();

        private static List<string> s_LocalModDirs = new List<string>();
        private static List<string> s_LocalLooseFiles = new List<string>();
        private static List<string> s_StalePmodCacheDirs = new List<string>();
        private static List<string> s_StaleTempFiles = new List<string>();
        private static List<string> s_AllPmodDirs = new List<string>();

        internal static string OverrideUserDataDirectory = null;
        internal static string OverrideGameDirectory = null;
        internal static string OverrideActiveModDirectory = null;

        public static bool HasParadoxModsCopy { get; private set; }
        public static bool HasActiveParadoxModsCopy { get; private set; }
        public static string ActivePlaysetName { get; private set; } = string.Empty;
        public static bool IsRunningFromLocalCopy { get; private set; }
        public static int LocalCopyCount { get; private set; }
        public static int StalePmodCacheCount { get; private set; }
        public static int StaleTempFileCount { get; private set; }
        public static string DetectedLocalVersion { get; private set; } = string.Empty;
        public static string LastOperationError { get; private set; } = string.Empty;
        public static bool CleanupRestartPending { get; private set; }

        /// <summary>
        /// 是否存在明确的版本遮蔽/多副本冲突：
        /// 1) 当前激活播放集确实启用了 Paradox Mods 订阅版且同时存在本地副本；
        /// 2) 存在 2 个及以上本地副本；
        /// 3) 存在多个旧版 Paradox Mods (<c>170832_*</c>) 缓存副本。
        /// 注意：若 170832 仅存在于未激活的其他播放集磁盘缓存中，绝不误判为遮蔽冲突，防止误删用户唯一的本地副本。
        /// </summary>
        public static bool HasShadowingConflict =>
            (HasActiveParadoxModsCopy && LocalCopyCount > 0)
            || LocalCopyCount > 1
            || StalePmodCacheCount > 0;

        /// <summary>是否存在任意可清理目标（含冲突项、单独本地副本或 <c>*.ut-old-*</c> 临时文件）。</summary>
        public static bool HasAnyCleanableTarget =>
            HasShadowingConflict || LocalCopyCount > 0 || StaleTempFileCount > 0;

        /// <summary>冲突模式下待清理的总条目数。</summary>
        public static int ConflictTargetCount =>
            (HasActiveParadoxModsCopy ? LocalCopyCount : Math.Max(0, LocalCopyCount - (IsRunningFromLocalCopy ? 1 : 0)))
            + StalePmodCacheCount
            + StaleTempFileCount;

        public static string UserDataDirectory
        {
            get
            {
                if (!string.IsNullOrEmpty(OverrideUserDataDirectory))
                    return OverrideUserDataDirectory;
                try
                {
                    return EnvPath.kUserDataPath ?? string.Empty;
                }
                catch
                {
                    return string.Empty;
                }
            }
        }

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

        public static string ActiveModDirectory
        {
            get
            {
                if (!string.IsNullOrEmpty(OverrideActiveModDirectory))
                    return NormalizePath(OverrideActiveModDirectory);
                try
                {
                    return NormalizePath(FrameGenBridgeInstaller.ModDirectory);
                }
                catch
                {
                    return string.Empty;
                }
            }
        }

        public static void Refresh()
        {
            lock (s_Lock)
            {
                var localDirs = new List<string>();
                var localDirSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                var localLoose = new List<string>();
                var localLooseSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                var stalePmod = new List<string>();
                var allPmod = new List<string>();
                var staleTemps = new List<string>();
                var staleTempSet = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                string detectedVer = string.Empty;

                string userData = NormalizePath(UserDataDirectory);
                string gameDir = NormalizePath(GameDirectory);
                string activeDir = ActiveModDirectory;

                // 1. 扫描常见本地 Mod 落点（支持用户改名或嵌套解压的文件夹）
                var localRoots = new List<string>();
                if (!string.IsNullOrEmpty(userData))
                {
                    localRoots.Add(Path.Combine(userData, "Mods"));
                    localRoots.Add(Path.Combine(userData, ".cache", "Mods", "local"));
                    localRoots.Add(Path.Combine(userData, ".cache", "Mods", "mods_unmanaged"));
                }
                if (!string.IsNullOrEmpty(gameDir))
                {
                    localRoots.Add(Path.Combine(gameDir, "Mods"));
                    localRoots.Add(Path.Combine(gameDir, "BepInEx", "plugins"));
                }

                foreach (string root in localRoots)
                {
                    ScanLocalRoot(root, localDirs, localDirSet, localLoose, localLooseSet, ref detectedVer);
                }

                // 2. 扫描 Paradox Mods 订阅缓存目录（170832 / 170832_*）
                if (!string.IsNullOrEmpty(userData))
                {
                    var pmodRoots = new[]
                    {
                        Path.Combine(userData, ".cache", "Mods", "pdx_mods"),
                        Path.Combine(userData, ".cache", "Mods", "mods_subscribed"),
                    };
                    foreach (string pmodRoot in pmodRoots)
                    {
                        ScanPmodCacheRoot(pmodRoot, activeDir, allPmod, stalePmod);
                    }
                }

                // 3. 扫描游戏根目录及 UpscalerTuner_FG 内的 *.ut-old-* 热替换残留
                if (!string.IsNullOrEmpty(gameDir))
                {
                    ScanTempFiles(gameDir, staleTemps, staleTempSet);
                    ScanTempFiles(Path.Combine(gameDir, FrameGenBridgeInstaller.kFgFolderName), staleTemps, staleTempSet);
                }

                bool runningLocal = false;
                if (!string.IsNullOrEmpty(activeDir))
                {
                    foreach (string ld in localDirs)
                    {
                        if (IsSameOrSubPath(activeDir, ld))
                        {
                            runningLocal = true;
                            break;
                        }
                    }
                }

                bool runningPmod = false;
                if (!string.IsNullOrEmpty(activeDir))
                {
                    foreach (string pd in allPmod)
                    {
                        if (IsSameOrSubPath(activeDir, pd))
                        {
                            runningPmod = true;
                            break;
                        }
                    }
                }

                // 严格核对 playset_config.json 中当前 activePlaysetId 是否启用了 170832：
                // 若当前本就从 PMOD 目录加载则必然为 true；否则仅当磁盘存在 PMOD 缓存且当前激活播放集显式启用 170832 才为 true。
                bool enabledInActivePlayset = CheckPmodEnabledInActivePlayset(userData, out string activePlaysetName);
                bool hasActivePmod = runningPmod || (allPmod.Count > 0 && enabledInActivePlayset);

                s_LocalModDirs = localDirs;
                s_LocalLooseFiles = localLoose;
                s_StalePmodCacheDirs = stalePmod;
                s_StaleTempFiles = staleTemps;
                s_AllPmodDirs = allPmod;

                HasParadoxModsCopy = allPmod.Count > 0;
                HasActiveParadoxModsCopy = hasActivePmod;
                ActivePlaysetName = activePlaysetName ?? string.Empty;
                IsRunningFromLocalCopy = runningLocal;
                LocalCopyCount = localDirs.Count + localLoose.Count;
                StalePmodCacheCount = stalePmod.Count;
                StaleTempFileCount = staleTemps.Count;
                DetectedLocalVersion = detectedVer;
            }
        }

        /// <summary>
        /// 执行安全清理：立即删除未锁定的旧版残留与重复缓存，并把被当前游戏进程锁定的路径返回给
        /// <see cref="GameRestarter.Restart(IEnumerable{string})"/> 在退出游戏后删除。
        /// </summary>
        /// <param name="includeSoleLocalCopy">
        /// 当未检测到 Paradox Mods 订阅缓存且仅存在单一本地副本时，是否仍允许清理该本地副本（用于维护页手动清空本地安装）。
        /// </param>
        public static bool Clean(
            bool includeSoleLocalCopy,
            out List<string> deferredDeletePaths,
            out int deletedNow,
            out string error)
        {
            deferredDeletePaths = new List<string>();
            deletedNow = 0;
            error = string.Empty;
            LastOperationError = string.Empty;

            Refresh();

            string activeDir = ActiveModDirectory;
            List<string> dirTargets;
            List<string> fileTargets;

            lock (s_Lock)
            {
                dirTargets = new List<string>();
                fileTargets = new List<string>();

                // 是否允许移除当前正在运行的本地副本：
                // 仅当当前激活播放集确实启用了 Paradox Mods 版（或用户在维护页显式要求清理单一本地副本）时才允许删除！
                bool allowRemoveActiveLocal = HasActiveParadoxModsCopy || includeSoleLocalCopy;

                foreach (string dir in s_LocalModDirs)
                {
                    if (!allowRemoveActiveLocal && !string.IsNullOrEmpty(activeDir) && IsSameOrSubPath(activeDir, dir))
                        continue;
                    dirTargets.Add(dir);
                }

                foreach (string file in s_LocalLooseFiles)
                    fileTargets.Add(file);

                foreach (string staleDir in s_StalePmodCacheDirs)
                    dirTargets.Add(staleDir);

                foreach (string tempFile in s_StaleTempFiles)
                    fileTargets.Add(tempFile);
            }

            if (dirTargets.Count == 0 && fileTargets.Count == 0)
            {
                PatchLog.Info("LocalLegacyCleaner: nothing to clean");
                return true;
            }

            foreach (string file in fileTargets)
            {
                if (!IsSafeCleanupTarget(file))
                {
                    PatchLog.Warn($"LocalLegacyCleaner: refused unsafe file target '{file}'");
                    continue;
                }

                try
                {
                    if (File.Exists(file))
                    {
                        File.Delete(file);
                        deletedNow++;
                    }
                }
                catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException)
                {
                    deferredDeletePaths.Add(file);
                }
                catch (Exception ex)
                {
                    error = $"Failed to delete {Path.GetFileName(file)}: {ex.Message}";
                    LastOperationError = error;
                    PatchLog.Warn(ex, "LocalLegacyCleaner: " + error);
                }
            }

            foreach (string dir in dirTargets)
            {
                if (!IsSafeCleanupTarget(dir))
                {
                    PatchLog.Warn($"LocalLegacyCleaner: refused unsafe directory target '{dir}'");
                    continue;
                }

                // 若当前运行程序集正来自此目录，Windows 会锁定 DLL，直接交给退出后脚本清理
                bool isActiveDir = !string.IsNullOrEmpty(activeDir) && IsSameOrSubPath(activeDir, dir);
                if (isActiveDir)
                {
                    deferredDeletePaths.Add(dir);
                    continue;
                }

                try
                {
                    if (Directory.Exists(dir))
                    {
                        Directory.Delete(dir, recursive: true);
                        deletedNow++;
                    }
                }
                catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException)
                {
                    deferredDeletePaths.Add(dir);
                }
                catch (Exception ex)
                {
                    error = $"Failed to delete {dir}: {ex.Message}";
                    LastOperationError = error;
                    PatchLog.Warn(ex, "LocalLegacyCleaner: " + error);
                }
            }

            if (deferredDeletePaths.Count > 0)
                CleanupRestartPending = true;

            Refresh();
            PatchLog.Info($"LocalLegacyCleaner: deletedNow={deletedNow}, deferredAfterExit={deferredDeletePaths.Count}");
            return string.IsNullOrEmpty(error);
        }

        private static void ScanLocalRoot(
            string rootDir,
            List<string> outDirs,
            HashSet<string> dirSet,
            List<string> outLooseFiles,
            HashSet<string> looseSet,
            ref string detectedVer)
        {
            if (string.IsNullOrEmpty(rootDir) || !Directory.Exists(rootDir))
                return;

            string normRoot = NormalizePath(rootDir);
            if (IsSourceRepositoryDir(normRoot))
                return;

            try
            {
                // 检查根目录直属散落的 UpscalerTuner*.dll（例如 BepInEx\plugins\UpscalerTuner.dll）
                foreach (string dll in SafeGetFiles(normRoot, "UpscalerTuner*.dll"))
                {
                    string normFile = NormalizePath(dll);
                    if (looseSet.Add(normFile))
                        outLooseFiles.Add(normFile);
                    TryRecordVersion(normFile, ref detectedVer);
                }

                // 遍历一级子目录，递归向下最多 kMaxScanDepth 层检索真实 UpscalerTuner 文件指纹
                foreach (string topChild in SafeGetDirectories(normRoot))
                {
                    string normChild = NormalizePath(topChild);
                    if (IsSourceRepositoryDir(normChild))
                        continue;

                    string foundDll = FindUpscalerArtifact(normChild, 0);
                    if (!string.IsNullOrEmpty(foundDll))
                    {
                        if (dirSet.Add(normChild))
                            outDirs.Add(normChild);
                        if (foundDll.EndsWith(".dll", StringComparison.OrdinalIgnoreCase))
                            TryRecordVersion(foundDll, ref detectedVer);
                    }
                }
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, $"LocalLegacyCleaner: scan failed under '{normRoot}'");
            }
        }

        private static string FindUpscalerArtifact(string dir, int depth)
        {
            if (depth > kMaxScanDepth || IsSourceRepositoryDir(dir))
                return null;

            string directDll = Path.Combine(dir, "UpscalerTuner.dll");
            if (File.Exists(directDll))
                return directDll;

            string directPayload = Path.Combine(dir, FrameGenBridgeInstaller.kPayloadFolderName, "UpscalerTunerFG.dll.payload");
            if (File.Exists(directPayload))
                return directPayload;

            if (depth == kMaxScanDepth)
                return null;

            foreach (string sub in SafeGetDirectories(dir))
            {
                string hit = FindUpscalerArtifact(sub, depth + 1);
                if (!string.IsNullOrEmpty(hit))
                    return hit;
            }
            return null;
        }

        private static void ScanPmodCacheRoot(
            string pmodRoot,
            string activeDir,
            List<string> allPmod,
            List<string> stalePmod)
        {
            if (string.IsNullOrEmpty(pmodRoot) || !Directory.Exists(pmodRoot))
                return;

            var entries = new List<(string Path, long Rev, DateTime Mtime)>();
            foreach (string child in SafeGetDirectories(pmodRoot))
            {
                string name = Path.GetFileName(child);
                if (string.IsNullOrEmpty(name))
                    continue;
                Match m = s_PmodRevRegex.Match(name);
                if (!m.Success)
                    continue;

                string norm = NormalizePath(child);
                // 确认目录内确有 UpscalerTuner.dll 或 FGPayload
                if (string.IsNullOrEmpty(FindUpscalerArtifact(norm, 1)))
                    continue;

                long rev = 0;
                if (m.Groups[1].Success)
                    long.TryParse(m.Groups[1].Value, out rev);
                DateTime mtime = DateTime.MinValue;
                try { mtime = Directory.GetLastWriteTimeUtc(norm); } catch { }
                entries.Add((norm, rev, mtime));
                allPmod.Add(norm);
            }

            if (entries.Count <= 1)
                return;

            // 保留修订号最高（或正在运行）的一份，其余标为过时重复缓存
            var ordered = entries
                .OrderByDescending(e => e.Rev)
                .ThenByDescending(e => e.Mtime)
                .ToList();

            string keepPath = ordered[0].Path;
            for (int i = 1; i < ordered.Count; i++)
            {
                string cand = ordered[i].Path;
                if (!string.IsNullOrEmpty(activeDir) && IsSameOrSubPath(activeDir, cand))
                    continue;
                if (!string.Equals(cand, keepPath, StringComparison.OrdinalIgnoreCase))
                    stalePmod.Add(cand);
            }
        }

        private static void ScanTempFiles(string dir, List<string> outFiles, HashSet<string> seen)
        {
            if (string.IsNullOrEmpty(dir) || !Directory.Exists(dir))
                return;

            foreach (string f in SafeGetFiles(dir, "*" + kOldSuffix + "*"))
            {
                string norm = NormalizePath(f);
                if (seen.Add(norm))
                    outFiles.Add(norm);
            }
        }

        private static bool IsSafeCleanupTarget(string targetPath)
        {
            string norm = NormalizePath(targetPath);
            if (string.IsNullOrEmpty(norm) || norm.Length < 10)
                return false;

            if (Directory.Exists(norm) && IsSourceRepositoryDir(norm))
                return false;

            // 绝不触碰配置目录
            if (norm.IndexOf("ModsSettings", StringComparison.OrdinalIgnoreCase) >= 0)
                return false;

            string fileName = Path.GetFileName(norm) ?? string.Empty;
            if (fileName.IndexOf(kOldSuffix, StringComparison.OrdinalIgnoreCase) >= 0)
            {
                string gameDir = NormalizePath(GameDirectory);
                return !string.IsNullOrEmpty(gameDir) && IsSameOrSubPath(norm, gameDir);
            }

            string userData = NormalizePath(UserDataDirectory);
            string game = NormalizePath(GameDirectory);

            var allowedParents = new List<string>();
            if (!string.IsNullOrEmpty(userData))
            {
                allowedParents.Add(NormalizePath(Path.Combine(userData, "Mods")));
                allowedParents.Add(NormalizePath(Path.Combine(userData, ".cache", "Mods", "local")));
                allowedParents.Add(NormalizePath(Path.Combine(userData, ".cache", "Mods", "mods_unmanaged")));
                allowedParents.Add(NormalizePath(Path.Combine(userData, ".cache", "Mods", "pdx_mods")));
                allowedParents.Add(NormalizePath(Path.Combine(userData, ".cache", "Mods", "mods_subscribed")));
            }
            if (!string.IsNullOrEmpty(game))
            {
                allowedParents.Add(NormalizePath(Path.Combine(game, "Mods")));
                allowedParents.Add(NormalizePath(Path.Combine(game, "BepInEx", "plugins")));
            }

            foreach (string parent in allowedParents)
            {
                if (string.IsNullOrEmpty(parent))
                    continue;
                // 必须是允许父目录的严格子路径（绝不能等于父目录本身！）
                if (!string.Equals(norm, parent, StringComparison.OrdinalIgnoreCase) && IsSameOrSubPath(norm, parent))
                    return true;
            }
            return false;
        }

        private static bool IsSourceRepositoryDir(string dir)
        {
            if (string.IsNullOrEmpty(dir))
                return false;
            try
            {
                return File.Exists(Path.Combine(dir, "UpscalerTuner.csproj"))
                    || Directory.Exists(Path.Combine(dir, ".git"));
            }
            catch
            {
                return false;
            }
        }

        private static void TryRecordVersion(string dllPath, ref string detectedVer)
        {
            if (!string.IsNullOrEmpty(detectedVer))
                return;
            try
            {
                var fvi = FileVersionInfo.GetVersionInfo(dllPath);
                string v = !string.IsNullOrEmpty(fvi.FileVersion) ? fvi.FileVersion : fvi.ProductVersion;
                if (!string.IsNullOrEmpty(v))
                {
                    int plus = v.IndexOf('+');
                    if (plus > 0) v = v.Substring(0, plus);
                    detectedVer = v.Trim();
                }
            }
            catch
            {
            }
        }

        private static IEnumerable<string> SafeGetDirectories(string dir)
        {
            try { return Directory.GetDirectories(dir); }
            catch { return Array.Empty<string>(); }
        }

        private static IEnumerable<string> SafeGetFiles(string dir, string pattern)
        {
            try { return Directory.GetFiles(dir, pattern); }
            catch { return Array.Empty<string>(); }
        }

        private static string NormalizePath(string path)
        {
            if (string.IsNullOrWhiteSpace(path))
                return string.Empty;
            try
            {
                return Path.GetFullPath(path.Trim()).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            }
            catch
            {
                return path.Trim().TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            }
        }

        private static bool IsSameOrSubPath(string candidate, string parent)
        {
            if (string.IsNullOrEmpty(candidate) || string.IsNullOrEmpty(parent))
                return false;
            if (string.Equals(candidate, parent, StringComparison.OrdinalIgnoreCase))
                return true;
            return candidate.StartsWith(parent + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase);
        }

        /// <summary>
        /// 解析 <c>.cache\Mods\playset_config.json</c>，检查当前激活播放集 (<c>activePlaysetId</c>) 是否包含且启用了 <c>170832</c>。
        /// 文件缺失、损坏或字段异常时一律保守返回 <c>false</c>，宁可不自动删本地副本也绝不误删。
        /// </summary>
        private static bool CheckPmodEnabledInActivePlayset(string userData, out string activePlaysetName)
        {
            activePlaysetName = string.Empty;
            if (string.IsNullOrEmpty(userData))
                return false;

            string configPath = Path.Combine(userData, ".cache", "Mods", "playset_config.json");
            if (!File.Exists(configPath))
                return false;

            try
            {
                string json = File.ReadAllText(configPath);
                if (string.IsNullOrWhiteSpace(json))
                    return false;

                var root = MiniJson.Parse(json) as Dictionary<string, object>;
                if (root == null)
                    return false;

                string activeId = TryGetString(root, "activePlaysetId");
                if (string.IsNullOrEmpty(activeId))
                    return false;

                if (!(TryGetValue(root, "playsets") is List<object> playsets))
                    return false;

                foreach (object item in playsets)
                {
                    var playset = item as Dictionary<string, object>;
                    if (playset == null)
                        continue;

                    string id = TryGetString(playset, "id");
                    if (!string.Equals(id, activeId, StringComparison.OrdinalIgnoreCase))
                        continue;

                    if (TryGetValue(playset, "presentation") is Dictionary<string, object> pres)
                        activePlaysetName = TryGetString(pres, "name") ?? string.Empty;

                    if (!(TryGetValue(playset, "mods") is List<object> mods))
                        return false;

                    foreach (object modObj in mods)
                    {
                        var mod = modObj as Dictionary<string, object>;
                        if (mod == null)
                            continue;

                        string sourceId = TryGetString(mod, "sourceId");
                        if (!string.Equals(sourceId, kPmodId, StringComparison.OrdinalIgnoreCase))
                            continue;

                        string source = TryGetString(mod, "source");
                        if (!string.IsNullOrEmpty(source)
                            && !string.Equals(source, "pdx_mods", StringComparison.OrdinalIgnoreCase))
                            continue;

                        object enabledObj = TryGetValue(mod, "isEnabled");
                        if (enabledObj is bool enabledBool)
                            return enabledBool;
                        return false;
                    }

                    return false;
                }
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "LocalLegacyCleaner: failed to inspect playset_config.json");
            }

            return false;
        }

        private static object TryGetValue(Dictionary<string, object> dict, string key)
        {
            if (dict == null || string.IsNullOrEmpty(key))
                return null;
            return dict.TryGetValue(key, out object val) ? val : null;
        }

        private static string TryGetString(Dictionary<string, object> dict, string key)
        {
            object val = TryGetValue(dict, key);
            if (val == null)
                return null;
            if (val is string s)
                return s;
            if (val is long l)
                return l.ToString();
            if (val is double d)
                return d.ToString(System.Globalization.CultureInfo.InvariantCulture);
            return val.ToString();
        }

        /// <summary>零外部依赖的极简 RFC-8259 JSON 解析器，仅用于读取 CS2 playset_config.json。</summary>
        private sealed class MiniJson
        {
            private readonly string m_Text;
            private int m_Pos;

            private MiniJson(string text)
            {
                m_Text = text;
                m_Pos = 0;
            }

            public static object Parse(string text)
            {
                var parser = new MiniJson(text);
                return parser.ParseValue(0);
            }

            private object ParseValue(int depth)
            {
                if (depth > 32)
                    return null;
                SkipWhitespace();
                if (m_Pos >= m_Text.Length)
                    return null;

                char c = m_Text[m_Pos];
                switch (c)
                {
                    case '{': return ParseObject(depth + 1);
                    case '[': return ParseArray(depth + 1);
                    case '"': return ParseString();
                    case 't': return ParseLiteral("true", true);
                    case 'f': return ParseLiteral("false", false);
                    case 'n': return ParseLiteral("null", null);
                    default:
                        if (c == '-' || (c >= '0' && c <= '9'))
                            return ParseNumber();
                        return null;
                }
            }

            private Dictionary<string, object> ParseObject(int depth)
            {
                var dict = new Dictionary<string, object>(StringComparer.OrdinalIgnoreCase);
                m_Pos++; // '{'
                while (m_Pos < m_Text.Length)
                {
                    SkipWhitespace();
                    if (m_Pos >= m_Text.Length)
                        break;
                    if (m_Text[m_Pos] == '}')
                    {
                        m_Pos++;
                        return dict;
                    }
                    if (m_Text[m_Pos] != '"')
                        break;

                    string key = ParseString();
                    SkipWhitespace();
                    if (m_Pos >= m_Text.Length || m_Text[m_Pos] != ':')
                        break;
                    m_Pos++; // ':'

                    object val = ParseValue(depth);
                    if (key != null)
                        dict[key] = val;

                    SkipWhitespace();
                    if (m_Pos < m_Text.Length && m_Text[m_Pos] == ',')
                    {
                        m_Pos++;
                        continue;
                    }
                    if (m_Pos < m_Text.Length && m_Text[m_Pos] == '}')
                    {
                        m_Pos++;
                        return dict;
                    }
                    break;
                }
                return dict;
            }

            private List<object> ParseArray(int depth)
            {
                var list = new List<object>();
                m_Pos++; // '['
                while (m_Pos < m_Text.Length)
                {
                    SkipWhitespace();
                    if (m_Pos >= m_Text.Length)
                        break;
                    if (m_Text[m_Pos] == ']')
                    {
                        m_Pos++;
                        return list;
                    }

                    list.Add(ParseValue(depth));
                    SkipWhitespace();
                    if (m_Pos < m_Text.Length && m_Text[m_Pos] == ',')
                    {
                        m_Pos++;
                        continue;
                    }
                    if (m_Pos < m_Text.Length && m_Text[m_Pos] == ']')
                    {
                        m_Pos++;
                        return list;
                    }
                    break;
                }
                return list;
            }

            private string ParseString()
            {
                m_Pos++; // '"'
                var sb = new System.Text.StringBuilder();
                while (m_Pos < m_Text.Length)
                {
                    char c = m_Text[m_Pos++];
                    if (c == '"')
                        return sb.ToString();
                    if (c == '\\' && m_Pos < m_Text.Length)
                    {
                        char esc = m_Text[m_Pos++];
                        switch (esc)
                        {
                            case '"':  sb.Append('"'); break;
                            case '\\': sb.Append('\\'); break;
                            case '/':  sb.Append('/'); break;
                            case 'b':  sb.Append('\b'); break;
                            case 'f':  sb.Append('\f'); break;
                            case 'n':  sb.Append('\n'); break;
                            case 'r':  sb.Append('\r'); break;
                            case 't':  sb.Append('\t'); break;
                            case 'u':
                                if (m_Pos + 4 <= m_Text.Length
                                    && int.TryParse(m_Text.Substring(m_Pos, 4), System.Globalization.NumberStyles.HexNumber, null, out int code))
                                {
                                    sb.Append((char)code);
                                    m_Pos += 4;
                                }
                                break;
                            default:
                                sb.Append(esc);
                                break;
                        }
                    }
                    else
                    {
                        sb.Append(c);
                    }
                }
                return sb.ToString();
            }

            private object ParseNumber()
            {
                int start = m_Pos;
                bool isFloat = false;
                if (m_Pos < m_Text.Length && m_Text[m_Pos] == '-')
                    m_Pos++;
                while (m_Pos < m_Text.Length)
                {
                    char c = m_Text[m_Pos];
                    if (c >= '0' && c <= '9')
                    {
                        m_Pos++;
                    }
                    else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')
                    {
                        isFloat = true;
                        m_Pos++;
                    }
                    else
                    {
                        break;
                    }
                }
                string slice = m_Text.Substring(start, m_Pos - start);
                if (!isFloat && long.TryParse(slice, System.Globalization.NumberStyles.Integer, System.Globalization.CultureInfo.InvariantCulture, out long l))
                    return l;
                if (double.TryParse(slice, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double d))
                    return d;
                return 0L;
            }

            private object ParseLiteral(string literal, object value)
            {
                if (m_Pos + literal.Length <= m_Text.Length
                    && string.CompareOrdinal(m_Text, m_Pos, literal, 0, literal.Length) == 0)
                {
                    m_Pos += literal.Length;
                    return value;
                }
                return null;
            }

            private void SkipWhitespace()
            {
                while (m_Pos < m_Text.Length && char.IsWhiteSpace(m_Text[m_Pos]))
                    m_Pos++;
            }
        }
    }
}
