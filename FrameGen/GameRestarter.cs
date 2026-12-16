using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using Game.SceneFlow;

namespace UpscalerTuner.FrameGen
{
    /// <summary>
    /// 安全重启游戏：先启动一个隐藏 PowerShell 进程等待当前 <c>Cities2.exe</c> 完全退出，
    /// 可选执行退出后文件/目录清理（用于移除当前进程锁定的本地旧版 Mod DLL），
    /// 再按 Steam（<c>steam://rungameid/949230</c>）或原命令行重新拉起，随后调用游戏原生的
    /// <see cref="GameManager.QuitGame"/> 正常退出并保存设置。
    /// </summary>
    internal static class GameRestarter
    {
        private const string kSteamAppId = "949230";

        public static bool Restart() => Restart(null);

        public static bool Restart(IEnumerable<string> postExitDeletePaths)
        {
            try
            {
                Process current = Process.GetCurrentProcess();
                string exe = current.MainModule.FileName;
                string launch = IsSteam(exe)
                    ? $"Start-Process 'steam://rungameid/{kSteamAppId}'"
                    : BuildDirectLaunchCommand(exe);

                var sb = new StringBuilder();
                sb.Append($"Wait-Process -Id {current.Id} -Timeout 180 -ErrorAction SilentlyContinue; ");
                sb.Append("Start-Sleep -Seconds 2; ");

                bool hasCleanup = false;
                if (postExitDeletePaths != null)
                {
                    foreach (string rawPath in postExitDeletePaths)
                    {
                        if (string.IsNullOrWhiteSpace(rawPath))
                            continue;
                        string q = QuoteSingle(rawPath.Trim());
                        sb.Append($"if (Test-Path -LiteralPath '{q}') {{ Remove-Item -LiteralPath '{q}' -Recurse -Force -ErrorAction SilentlyContinue }}; ");
                        hasCleanup = true;
                    }
                    if (hasCleanup)
                        sb.Append("Start-Sleep -Seconds 1; ");
                }

                sb.Append(launch);

                // 使用 UTF-16LE Base64 -EncodedCommand 规避中文用户名/空格/引号转义问题
                string encoded = Convert.ToBase64String(Encoding.Unicode.GetBytes(sb.ToString()));
                var psi = new ProcessStartInfo("powershell.exe", $"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -EncodedCommand {encoded}")
                {
                    UseShellExecute = false,
                    CreateNoWindow = true,
                };

                // 避免把 Doorstop 注入防重入环境变量带给重启后的新进程
                foreach (string key in psi.EnvironmentVariables.Keys.Cast<string>()
                    .Where(k => k.StartsWith("DOORSTOP_", StringComparison.OrdinalIgnoreCase))
                    .ToList())
                {
                    psi.EnvironmentVariables.Remove(key);
                }

                Process.Start(psi);
                PatchLog.Info(hasCleanup
                    ? "GameRestarter: quitting game; post-exit local cleanup + automatic relaunch scheduled"
                    : "GameRestarter: quitting game; automatic relaunch scheduled");
                GameManager.QuitGame();
                return true;
            }
            catch (Exception ex)
            {
                PatchLog.Warn(ex, "GameRestarter.Restart failed; please restart the game manually");
                return false;
            }
        }

        private static string BuildDirectLaunchCommand(string exe)
        {
            string args = string.Join(" ", Environment.GetCommandLineArgs().Skip(1));
            if (string.IsNullOrWhiteSpace(args))
                return $"Start-Process -FilePath '{QuoteSingle(exe)}'";
            return $"Start-Process -FilePath '{QuoteSingle(exe)}' -ArgumentList '{QuoteSingle(args)}'";
        }

        private static bool IsSteam(string exe)
        {
            if (string.IsNullOrEmpty(exe))
                return false;
            string dir = Path.GetDirectoryName(exe);
            if (string.IsNullOrEmpty(dir))
                return false;

            if (File.Exists(Path.Combine(dir, "steam_api64.dll")))
                return true;
            if (File.Exists(Path.Combine(dir, "Cities2_Data", "Plugins", "x86_64", "steam_api64.dll")))
                return true;
            return dir.IndexOf("steamapps", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static string QuoteSingle(string s) => (s ?? string.Empty).Replace("'", "''");
    }
}
