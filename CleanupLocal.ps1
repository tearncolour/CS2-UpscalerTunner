<#
.SYNOPSIS
    UpscalerTuner 本地部署残余全面排查与清理脚本 v2（兼容 PowerShell 5.1 / 7+）。

.DESCRIPTION
    专为解决“从本地部署切换到 Paradox Mods 订阅版后，游戏内仍提示版本冲突 / 重复 Mod / ABI 不匹配”而设计。
    脚本会自动覆盖所有常见及非常见路径，不再局限于单一默认目录：
      1. 多路径自动发现全部 CS2 用户数据目录：
         - -UserDataDir / $env:CSII_USERDATAPATH / Windows KnownFolder (LocalAppDataLow)
         - 本机全部 Windows 用户账户（解决管理员运行 PowerShell 与普通账号游玩错位问题）
         - Steam 启动项 -userData / Skyve 自定义数据路径 / mod_directory.json 中的自定义 rootPaths
      2. 多路径自动发现全部 CS2 游戏安装目录（不再只取第一个）：
         - -GameDir / $env:CSII_INSTALLATIONPATH / 正在运行的 Cities2.exe
         - Player.log 中的 Mono path[0]（无论游戏装在哪个盘/自定义目录都能精确反查）
         - Steam 注册表 + 全部 libraryfolders.vdf + 卸载注册表 (Steam App 949230) + 常见盘符
      3. 按真实文件与二进制指纹递归检索（不受文件夹改名影响）：
         - 递归扫描 Mods\**、.cache\Mods\local\**、.cache\Mods\mods_unmanaged\**、.packages\**、
           <GameDir>\Mods\**、<GameDir>\BepInEx\plugins\**、<GameDir>\Cities2_Data\Managed\ 等处的
           任意 UpscalerTuner*.dll / FGPayload\UpscalerTunerFG.dll.payload（哪怕文件夹被改名或嵌套解压）
         - 检查 .cache\Mods\pdx_mods\170832_* 与 mods_subscribed\170832_* 中的多版本并存冲突，
           自动清理旧版重复缓存（保留最新订阅版，或加 -CleanPmodCache 全部清掉让游戏重新拉取）
         - 校验并清理所有游戏根目录的 dxgi.dll（SHA-256 + 二进制指纹校验，绝不误删 OptiScaler/ReShade 等第三方 dxgi.dll）、
           UpscalerTuner_FG\、*.ut-old-*、.upscalertuner_write_probe，并在存在 dxgi.dll.bak 时自动恢复
         - 可选 -DeepScan 全盘扫描所有本地固定磁盘，找出藏在任意目录里的 UpscalerTuner.dll / UpscalerTuner_FG
      4. 内置冲突诊断报告：
         - 列出全机发现的每一份 UpscalerTuner.dll（含精确程序集版本号与来源）与 UpscalerTunerFG.dll
         - 自动读取 Logs\Modding.log / Logs\UpscalerTuner.log / Player.log / playset_config.json 中的冲突与加载记录

.PARAMETER GameDir
    手动指定 Cities2.exe 所在目录（仍可配合自动发现）。

.PARAMETER UserDataDir
    手动指定 CS2 用户数据目录。

.PARAMETER ModOnly
    仅清理本地托管 Mod 与重复缓存（保留游戏根目录的 dxgi.dll + UpscalerTuner_FG）。

.PARAMETER NativeOnly
    仅清理游戏根目录的原生插帧桥接残余（保留本地 Mods）。

.PARAMETER CleanPmodCache
    连同 Paradox Mods 订阅缓存（.cache\Mods\pdx_mods\170832_* 与 mods_subscribed\170832_*）一并清空，
    重启游戏后由 Paradox Mods 重新下载干净的最新版（用于彻底消除 PMOD 缓存损坏/版本冲突）。

.PARAMETER IncludeSettings
    同时清理 ModsSettings\UpscalerTuner\ 配置文件（默认保留）。

.PARAMETER IncludeLogs
    同时清理 Logs\UpscalerTuner*.log* 日志文件（默认保留）。

.PARAMETER All
    彻底清理本地 Mod + 原生插帧桥接 + 配置文件 + 日志（不含 PMOD 缓存，如需一并重置 PMOD 缓存请再加 -CleanPmodCache）。

.PARAMETER DeepScan
    扫描本机所有本地固定磁盘（跳过 Windows/ProgramData/$Recycle.Bin 及源码仓库目录），彻底揪出隐藏在任意位置的 UpscalerTuner.dll 与 UpscalerTuner_FG。

.PARAMETER FixDlssShadowing
    修复游戏本体双份 nvngx_dlss.dll 遮蔽冲突：将游戏根目录旧版 nvngx_dlss.dll（如 3.1.11.0）备份为 nvngx_dlss.dll.bak，并用 Cities2_Data\Plugins\x86_64\nvngx_dlss.dll（如 310.9.16.0 DLSS 4.5）同步覆盖，彻底消除游戏内「双份 nvngx_dlss.dll 冲突」提示。

.PARAMETER RestoreDlssBackup
    将 nvngx_dlss.dll.bak 还原回游戏根目录 nvngx_dlss.dll。

.PARAMETER NoRestoreBackup
    删除本 Mod 的 dxgi.dll 后，不自动还原 dxgi.dll.bak。

.PARAMETER DryRun
    仅扫描与诊断预览，不删除或修改任何文件（等同 -WhatIf）。

.PARAMETER Yes
    跳过确认提示直接执行清理。

.PARAMETER IgnoreRunningGame
    允许在 Cities2.exe 运行时继续尝试清理（默认在游戏运行时中止以防文件占用）。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File .\CleanupLocal.ps1 -DryRun
    全面扫描诊断当前电脑上的所有 UpscalerTuner 版本、冲突日志与本地残余（只读预览）。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File .\CleanupLocal.ps1
    标准清理：移除全部位置的本地部署 Mod、重复旧 PMOD 缓存与游戏根目录原生桥接。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File .\CleanupLocal.ps1 -CleanPmodCache -DeepScan
    全盘深度排查 + 重置 PMOD 170832 缓存（彻底解决顽固版本冲突）。
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [string]$GameDir,
    [string]$UserDataDir,
    [switch]$ModOnly,
    [switch]$NativeOnly,
    [switch]$CleanPmodCache,
    [switch]$IncludeSettings,
    [switch]$IncludeLogs,
    [switch]$All,
    [switch]$DeepScan,
    [switch]$FixDlssShadowing,
    [switch]$RestoreDlssBackup,
    [switch]$NoRestoreBackup,
    [switch]$DryRun,
    [switch]$Yes,
    [switch]$IgnoreRunningGame
)

$ErrorActionPreference = 'Stop'

if ($ModOnly -and $NativeOnly) {
    Write-Error '参数冲突：-ModOnly 与 -NativeOnly 不能同时使用。'
    exit 2
}
if ($FixDlssShadowing -and $RestoreDlssBackup) {
    Write-Error '参数冲突：-FixDlssShadowing 与 -RestoreDlssBackup 不能同时使用。'
    exit 2
}

$isPreview     = [bool]($DryRun -or $WhatIfPreference)
$dlssOnlyMode  = [bool](($FixDlssShadowing -or $RestoreDlssBackup) -and (-not $ModOnly) -and (-not $NativeOnly) -and (-not $CleanPmodCache) -and (-not $IncludeSettings) -and (-not $IncludeLogs) -and (-not $All) -and (-not $DeepScan))
$cleanMod      = (-not $NativeOnly) -and (-not $dlssOnlyMode)
$cleanNative   = (-not $ModOnly) -and (-not $dlssOnlyMode)
$cleanSettings = [bool]($IncludeSettings -or $All)
$cleanLogs     = [bool]($IncludeLogs -or $All)
$scriptRepoRoot = if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'UpscalerTuner.csproj')) { $PSScriptRoot } else { $null }

# ==================== 工具函数 ====================

function Format-ByteSize {
    param([long]$Bytes)
    if ($Bytes -ge 1GB) { return ('{0:N2} GB' -f ($Bytes / 1GB)) }
    if ($Bytes -ge 1MB) { return ('{0:N2} MB' -f ($Bytes / 1MB)) }
    if ($Bytes -ge 1KB) { return ('{0:N1} KB' -f ($Bytes / 1KB)) }
    return "$Bytes B"
}

function Normalize-Path {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return $null }
    try {
        $p = $Path.Trim().Trim('"').Replace('/', '\').TrimEnd('\')
        if ($p.Length -eq 2 -and $p[1] -eq ':') { $p += '\' }
        return [System.IO.Path]::GetFullPath($p).TrimEnd('\')
    } catch {
        return $Path.Trim().Trim('"').Replace('/', '\').TrimEnd('\')
    }
}

function Add-UniqueExistingDir {
    param(
        [System.Collections.Generic.List[string]]$List,
        [System.Collections.Generic.HashSet[string]]$Seen,
        [string]$Path
    )
    $norm = Normalize-Path -Path $Path
    if ([string]::IsNullOrWhiteSpace($norm)) { return }
    if (-not (Test-Path -LiteralPath $norm -PathType Container)) { return }
    if ($Seen.Add($norm)) { $List.Add($norm) }
}

function Get-PathMetrics {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) {
        return [pscustomobject]@{ Exists = $false; FileCount = 0; TotalBytes = [long]0; IsDir = $false }
    }
    $item = Get-Item -LiteralPath $Path -Force
    if ($item.PSIsContainer) {
        $files = @(Get-ChildItem -LiteralPath $Path -Recurse -File -Force -ErrorAction SilentlyContinue)
        $sum = [long]0
        foreach ($f in $files) { $sum += $f.Length }
        return [pscustomobject]@{ Exists = $true; FileCount = $files.Count; TotalBytes = $sum; IsDir = $true }
    }
    return [pscustomobject]@{ Exists = $true; FileCount = 1; TotalBytes = [long]$item.Length; IsDir = $false }
}

function Get-KnownLocalAppDataLow {
    try {
        $typeName = 'UtCleanupKnownFolder'
        if (-not ($typeName -as [type])) {
            Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class $typeName {
    [DllImport("shell32.dll")]
    private static extern int SHGetKnownFolderPath(ref Guid rfid, uint dwFlags, IntPtr hToken, out IntPtr ppszPath);
    public static string GetLocalLow() {
        Guid id = new Guid("A520A1A4-1780-4FF6-BD18-167343C5AF16");
        IntPtr ptr;
        if (SHGetKnownFolderPath(ref id, 0, IntPtr.Zero, out ptr) == 0 && ptr != IntPtr.Zero) {
            try { return Marshal.PtrToStringUni(ptr); }
            finally { Marshal.FreeCoTaskMem(ptr); }
        }
        return null;
    }
}
"@
        }
        return [UtCleanupKnownFolder]::GetLocalLow()
    } catch {
        return $null
    }
}

function Get-ManagedAssemblyVersion {
    param([string]$DllPath)
    if (-not (Test-Path -LiteralPath $DllPath)) { return '?' }
    try {
        $an = [System.Reflection.AssemblyName]::GetAssemblyName($DllPath)
        if ($an -and $an.Version) { return $an.Version.ToString() }
    } catch {
    }
    try {
        $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($DllPath)
        if (-not [string]::IsNullOrWhiteSpace($vi.FileVersion)) { return $vi.FileVersion.Trim() }
    } catch {
    }
    return 'unknown'
}

function Get-SteamRoots {
    $roots = New-Object System.Collections.Generic.List[string]
    $seen  = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

    $regKeys = @(
        @{ Path = 'HKCU:\Software\Valve\Steam'; Name = 'SteamPath' },
        @{ Path = 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam'; Name = 'InstallPath' },
        @{ Path = 'HKLM:\SOFTWARE\Valve\Steam'; Name = 'InstallPath' }
    )
    foreach ($rk in $regKeys) {
        try {
            $val = (Get-ItemProperty -Path $rk.Path -Name $rk.Name -ErrorAction Stop).($rk.Name)
            Add-UniqueExistingDir -List $roots -Seen $seen -Path $val
        } catch {
        }
    }

    foreach ($drv in (Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue)) {
        Add-UniqueExistingDir -List $roots -Seen $seen -Path (Join-Path $drv.Root 'Program Files (x86)\Steam')
        Add-UniqueExistingDir -List $roots -Seen $seen -Path (Join-Path $drv.Root 'Steam')
    }
    return $roots
}

function Discover-Cs2UserDataDirs {
    param([string]$Explicit)

    $dirs = New-Object System.Collections.Generic.List[string]
    $seen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

    # 显式指定 -UserDataDir 时严格只操作该目录，避免误扫其他账号/实例
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) {
        Add-UniqueExistingDir -List $dirs -Seen $seen -Path $Explicit
        return $dirs
    }

    # 1. 环境变量
    Add-UniqueExistingDir -List $dirs -Seen $seen -Path $env:CSII_USERDATAPATH

    # 2. Windows KnownFolder LocalAppDataLow（兼容重定向 LocalLow）
    $knownLow = Get-KnownLocalAppDataLow
    if ($knownLow) {
        Add-UniqueExistingDir -List $dirs -Seen $seen -Path (Join-Path $knownLow 'Colossal Order\Cities Skylines II')
    }

    # 3. 当前用户与本机全部 Windows 用户配置文件（解决管理员/普通账号错位）
    Add-UniqueExistingDir -List $dirs -Seen $seen -Path (Join-Path $env:USERPROFILE 'AppData\LocalLow\Colossal Order\Cities Skylines II')
    try {
        foreach ($prof in @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\ProfileList\*' -ErrorAction SilentlyContinue)) {
            if ($prof.ProfileImagePath) {
                Add-UniqueExistingDir -List $dirs -Seen $seen -Path (Join-Path $prof.ProfileImagePath 'AppData\LocalLow\Colossal Order\Cities Skylines II')
            }
        }
    } catch {
    }
    if (Test-Path -LiteralPath 'C:\Users') {
        foreach ($uDir in @(Get-ChildItem -LiteralPath 'C:\Users' -Directory -ErrorAction SilentlyContinue)) {
            Add-UniqueExistingDir -List $dirs -Seen $seen -Path (Join-Path $uDir.FullName 'AppData\LocalLow\Colossal Order\Cities Skylines II')
        }
    }

    # 4. Steam 启动项中的 -userData（读取 localconfig.vdf）
    foreach ($sr in (Get-SteamRoots)) {
        $udRoot = Join-Path $sr 'userdata'
        if (-not (Test-Path -LiteralPath $udRoot)) { continue }
        foreach ($cfg in @(Get-ChildItem -LiteralPath $udRoot -Recurse -Filter 'localconfig.vdf' -File -ErrorAction SilentlyContinue)) {
            try {
                $raw = Get-Content -LiteralPath $cfg.FullName -Raw -ErrorAction Stop
                foreach ($m in [regex]::Matches($raw, '-userData\s+(?:\\?"([^"]+)"|([^\s"]+))', 'IgnoreCase')) {
                    $cand = if ($m.Groups[1].Success) { $m.Groups[1].Value } else { $m.Groups[2].Value }
                    $cand = $cand.Replace('\\', '\')
                    Add-UniqueExistingDir -List $dirs -Seen $seen -Path $cand
                }
            } catch {
            }
        }
    }

    # 5. Skyve 配置中可能记录的自定义 AppData/UserData 路径
    $skyveRoots = @(
        (Join-Path $env:LOCALAPPDATA 'Skyve'),
        (Join-Path $env:APPDATA 'Skyve')
    )
    foreach ($sk in $skyveRoots) {
        if (-not (Test-Path -LiteralPath $sk)) { continue }
        foreach ($jf in @(Get-ChildItem -LiteralPath $sk -Recurse -Include '*.json','*.xml' -File -ErrorAction SilentlyContinue)) {
            try {
                $txt = Get-Content -LiteralPath $jf.FullName -Raw -ErrorAction Stop
                foreach ($m in [regex]::Matches($txt, '[A-Za-z]:[/\\]{1,2}[^"<>|*?]+?Cities Skylines II', 'IgnoreCase')) {
                    $cand = $m.Value.Replace('\\', '\').Replace('/', '\')
                    if (-not (Test-Path -LiteralPath (Join-Path $cand 'Cities2.exe'))) {
                        Add-UniqueExistingDir -List $dirs -Seen $seen -Path $cand
                    }
                }
            } catch {
            }
        }
    }

    return $dirs
}

function Discover-Cs2GameDirs {
    param(
        [string]$Explicit,
        [System.Collections.Generic.List[string]]$UserDataDirs
    )

    $dirs = New-Object System.Collections.Generic.List[string]
    $seen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

    function Try-AddGameDir([string]$Candidate) {
        $norm = Normalize-Path -Path $Candidate
        if ([string]::IsNullOrWhiteSpace($norm)) { return }
        if (Test-Path -LiteralPath (Join-Path $norm 'Cities2.exe')) {
            if ($seen.Add($norm)) { $dirs.Add($norm) }
        }
    }

    # 显式指定 -GameDir 时严格只操作该目录，避免误扫其他盘副本
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) {
        $normExp = Normalize-Path -Path $Explicit
        if ((Test-Path -LiteralPath $normExp -PathType Container) -and $seen.Add($normExp)) {
            $dirs.Add($normExp)
        }
        return $dirs
    }

    # 1. 环境变量
    Try-AddGameDir $env:CSII_INSTALLATIONPATH

    # 2. 正在运行的 Cities2.exe（排除非标准开发测试临时目录以外的全部实例）
    try {
        foreach ($proc in @(Get-CimInstance Win32_Process -Filter "Name='Cities2.exe'" -ErrorAction SilentlyContinue)) {
            if ($proc.ExecutablePath) {
                $dir = Split-Path -Path $proc.ExecutablePath -Parent
                if (Test-Path -LiteralPath (Join-Path $dir 'Cities2_Data\Managed\Game.dll')) {
                    Try-AddGameDir $dir
                }
            }
        }
    } catch {
    }

    # 3. 从各个 UserData 的 Player.log / Player-prev.log 中反查真实运行过的游戏目录（Mono path[0] = '.../Cities2_Data/Managed'）
    foreach ($ud in $UserDataDirs) {
        foreach ($plName in @('Player.log', 'Player-prev.log')) {
            $pl = Join-Path $ud $plName
            if (-not (Test-Path -LiteralPath $pl)) { continue }
            try {
                $head = Get-Content -LiteralPath $pl -TotalCount 40 -ErrorAction Stop
                foreach ($line in $head) {
                    $m = [regex]::Match($line, "Mono path\[0\]\s*=\s*'([^']+)[/\\]Cities2_Data[/\\]Managed'", 'IgnoreCase')
                    if ($m.Success) { Try-AddGameDir $m.Groups[1].Value }
                }
            } catch {
            }
        }
    }

    # 4. Windows 卸载注册表（Steam App 949230 / GOG / Xbox）
    $uninstallPaths = @(
        'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 949230',
        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 949230',
        'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 949230'
    )
    foreach ($up in $uninstallPaths) {
        try {
            $loc = (Get-ItemProperty -Path $up -Name 'InstallLocation' -ErrorAction Stop).InstallLocation
            Try-AddGameDir $loc
        } catch {
        }
    }

    # 5. Steam 注册表 + 全部 libraryfolders.vdf
    foreach ($sr in (Get-SteamRoots)) {
        Try-AddGameDir (Join-Path $sr 'steamapps\common\Cities Skylines II')
        $vdf = Join-Path $sr 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            try {
                $content = Get-Content -LiteralPath $vdf -Raw -ErrorAction Stop
                foreach ($m in [regex]::Matches($content, '"path"\s+"([^"]+)"')) {
                    $lib = $m.Groups[1].Value.Replace('\\', '\').TrimEnd('\')
                    Try-AddGameDir (Join-Path $lib 'steamapps\common\Cities Skylines II')
                }
            } catch {
            }
        }
    }

    # 6. 全部本地盘符常见目录回退
    foreach ($drv in (Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue)) {
        $root = $drv.Root
        foreach ($sub in @(
            'SteamLibrary\steamapps\common\Cities Skylines II',
            'Steam\steamapps\common\Cities Skylines II',
            'Games\Steam\steamapps\common\Cities Skylines II',
            'Games\Cities Skylines II',
            'Program Files (x86)\Steam\steamapps\common\Cities Skylines II',
            'XboxGames\Cities- Skylines II - PC Edition\Content'
        )) {
            Try-AddGameDir (Join-Path $root $sub)
        }
    }

    return $dirs
}

function Read-ManifestFileHashes {
    param([string]$ManifestPath)
    $map = @{}
    if (-not (Test-Path -LiteralPath $ManifestPath)) { return $map }
    try {
        foreach ($raw in (Get-Content -LiteralPath $ManifestPath -ErrorAction Stop)) {
            $line = $raw.Trim()
            if ($line.Length -eq 0 -or $line.StartsWith('#')) { continue }
            $eq = $line.IndexOf('=')
            if ($eq -le 0) { continue }
            $k = $line.Substring(0, $eq).Trim()
            $v = $line.Substring($eq + 1).Trim()
            if ($k.StartsWith('file:', [System.StringComparison]::OrdinalIgnoreCase)) {
                $map[$k.Substring(5).ToLowerInvariant()] = $v.ToUpperInvariant()
            }
        }
    } catch {
    }
    return $map
}

function Get-DllDescription {
    param([string]$Path)
    try {
        $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
        $parts = @($vi.ProductName, $vi.FileDescription, $vi.CompanyName, $vi.OriginalFilename) |
            Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
            Select-Object -Unique
        if ($parts.Count -gt 0) { return ($parts -join ' / ') }
    } catch {
    }
    return '未知第三方 DLL'
}

function Test-IsUpscalerTunerDxgi {
    param(
        [string]$DxgiPath,
        [hashtable]$ManifestHashes
    )
    if (-not (Test-Path -LiteralPath $DxgiPath)) {
        return [pscustomobject]@{ IsOurs = $false; Reason = 'absent' }
    }

    if ($ManifestHashes -and $ManifestHashes.ContainsKey('dxgi.dll')) {
        try {
            $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $DxgiPath).Hash.ToUpperInvariant()
            if ($actual -eq $ManifestHashes['dxgi.dll']) {
                return [pscustomobject]@{ IsOurs = $true; Reason = 'manifest SHA-256 匹配' }
            }
        } catch {
        }
    }

    try {
        $bytes = [System.IO.File]::ReadAllBytes($DxgiPath)
        $ascii = [System.Text.Encoding]::ASCII.GetString($bytes)
        if ($ascii.Contains('UtFg_WrapDxgiFactory') -or $ascii.Contains('UtFg_SetRealDxgiModule')) {
            return [pscustomobject]@{ IsOurs = $true; Reason = 'UpscalerTuner dxgi 代理指纹匹配' }
        }
        $utf16 = [System.Text.Encoding]::Unicode.GetString($bytes)
        if ($utf16.Contains('UpscalerTuner_FG\UpscalerTunerFG.dll')) {
            return [pscustomobject]@{ IsOurs = $true; Reason = 'UpscalerTuner UTF-16 指纹匹配' }
        }
    } catch {
    }

    return [pscustomobject]@{ IsOurs = $false; Reason = (Get-DllDescription -Path $DxgiPath) }
}

function Test-IsDedicatedUpscalerTunerDir {
    param(
        [string]$DirPath,
        [string]$ScanRoot
    )
    $normDir  = Normalize-Path -Path $DirPath
    $normRoot = Normalize-Path -Path $ScanRoot
    if ([string]::Equals($normDir, $normRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $false
    }
    $knownOwn = @(
        'upscalertuner.dll', 'upscalertuner.pdb', 'upscalertuner.dll.cid', 'upscalertuner.deps.json',
        '0harmony.dll', '0harmony.pdb', '0harmony.xml', '0harmony.dll.cid',
        'readme.md', 'install.bat', 'uninstall.bat', 'license', 'license.txt', 'changelog.md',
        'dxgi.dll', 'upscalertunerfg.dll', 'upscalertunerfg.ini', 'upscalertunerfg.log', 'install.manifest'
    )
    $files = @(Get-ChildItem -LiteralPath $normDir -Recurse -File -Force -ErrorAction SilentlyContinue)
    foreach ($f in $files) {
        $nameLow = $f.Name.ToLowerInvariant()
        if ($nameLow.EndsWith('.payload') -or $nameLow.Contains('upscalertuner') -or ($knownOwn -contains $nameLow)) {
            continue
        }
        # 存在其他 Mod 的 DLL，说明不是独占目录，不能整目录删除
        if ($nameLow.EndsWith('.dll')) {
            return $false
        }
    }
    return $true
}

function Test-IsInsideRepo {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($scriptRepoRoot)) { return $false }
    $normP = Normalize-Path -Path $Path
    $normR = Normalize-Path -Path $scriptRepoRoot
    return $normP.StartsWith($normR + '\', [System.StringComparison]::OrdinalIgnoreCase) -or
           [string]::Equals($normP, $normR, [System.StringComparison]::OrdinalIgnoreCase)
}

function Get-ModDirectoryJsonRoots {
    param([string]$UserData)
    $res = @{ Local = (New-Object System.Collections.Generic.List[string]); Pdx = (New-Object System.Collections.Generic.List[string]) }
    $jsonPath = Join-Path $UserData '.cache\Mods\mod_directory.json'
    if (-not (Test-Path -LiteralPath $jsonPath)) { return $res }
    try {
        $obj = Get-Content -LiteralPath $jsonPath -Raw -ErrorAction Stop | ConvertFrom-Json
        foreach ($src in @($obj.modsSources)) {
            foreach ($rp in @($src.rootPaths)) {
                $norm = Normalize-Path -Path $rp
                if ([string]::IsNullOrWhiteSpace($norm) -or (-not (Test-Path -LiteralPath $norm))) { continue }
                if ($src.source -eq 'local') { $res.Local.Add($norm) }
                elseif ($src.source -eq 'pdx_mods') { $res.Pdx.Add($norm) }
            }
        }
    } catch {
    }
    return $res
}

# ==================== 1. 环境发现与进程检测 ====================

Write-Host '============================================================' -ForegroundColor Cyan
Write-Host '  UpscalerTuner 本地部署残余全面排查与清理工具 v2' -ForegroundColor Cyan
Write-Host '============================================================' -ForegroundColor Cyan

$userDataDirs = Discover-Cs2UserDataDirs -Explicit $UserDataDir
$gameDirs     = Discover-Cs2GameDirs -Explicit $GameDir -UserDataDirs $userDataDirs

if ($userDataDirs.Count -eq 0) {
    Write-Host '用户数据目录 : 未自动检测到（请使用 -UserDataDir 手动指定或追加 -DeepScan）' -ForegroundColor Yellow
} else {
    foreach ($u in $userDataDirs) { Write-Host ("用户数据目录 : {0}" -f $u) }
}
if ($gameDirs.Count -eq 0) {
    Write-Host '游戏安装目录 : 未自动检测到（请使用 -GameDir 手动指定或追加 -DeepScan）' -ForegroundColor Yellow
} else {
    foreach ($g in $gameDirs) { Write-Host ("游戏安装目录 : {0}" -f $g) }
}

$modeLabels = @()
if ($cleanMod)          { $modeLabels += '全路径本地 Mod' }
if ($cleanNative)       { $modeLabels += '原生插帧桥接' }
if ($CleanPmodCache)    { $modeLabels += '重置 PMOD 170832 缓存' }
if ($cleanSettings)     { $modeLabels += '配置文件' }
if ($cleanLogs)         { $modeLabels += '日志文件' }
if ($FixDlssShadowing)  { $modeLabels += '修复双份 nvngx_dlss.dll 冲突' }
if ($RestoreDlssBackup) { $modeLabels += '还原 nvngx_dlss.dll.bak' }
if ($DeepScan)          { $modeLabels += '全盘深度扫描' }
$previewTag = if ($isPreview) { ' [仅预览 DryRun/WhatIf]' } else { '' }
Write-Host ("清理范围     : {0}{1}" -f ($modeLabels -join ' + '), $previewTag)
Write-Host ''

# 检查真实游戏进程（避免误报开发探针进程，但也保护锁文件）
$runningGames = @()
try {
    foreach ($proc in @(Get-CimInstance Win32_Process -Filter "Name='Cities2.exe'" -ErrorAction SilentlyContinue)) {
        $runningGames += $proc
    }
} catch {
}
if ($runningGames.Count -gt 0) {
    $pids = ($runningGames | ForEach-Object { $_.ProcessId }) -join ', '
    if ($isPreview) {
        Write-Host ("[提示] 检测到 Cities2.exe 正在运行 (PID: {0})；当前为预览模式，仅扫描不修改。" -f $pids) -ForegroundColor Yellow
    } elseif (-not $IgnoreRunningGame) {
        Write-Host ("[中止] 检测到 Cities2.exe 正在运行 (PID: {0})。" -f $pids) -ForegroundColor Red
        Write-Host '       请先彻底退出游戏后再执行清理（仅查看诊断报告可追加 -DryRun）。' -ForegroundColor Yellow
        exit 3
    } else {
        Write-Host ("[警告] Cities2.exe 正在运行 (PID: {0})，已因 -IgnoreRunningGame 继续执行。" -f $pids) -ForegroundColor Yellow
    }
}

# ==================== 2. 全面扫描所有副本与残余 ====================

$actions     = New-Object System.Collections.Generic.List[object]
$actionSeen  = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
$allModDlls  = New-Object System.Collections.Generic.List[object]
$dllSeen     = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
$diagNotes   = New-Object System.Collections.Generic.List[string]

function Record-FoundModDll {
    param([string]$DllPath, [string]$SourceKind)
    $norm = Normalize-Path -Path $DllPath
    if (-not $dllSeen.Add($norm)) { return }
    $ver = Get-ManagedAssemblyVersion -DllPath $norm
    $fi  = Get-Item -LiteralPath $norm -Force -ErrorAction SilentlyContinue
    $allModDlls.Add([pscustomobject]@{
        SourceKind = $SourceKind
        Version    = $ver
        Path       = $norm
        LastWrite  = if ($fi) { $fi.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss') } else { '' }
    })
}

function Add-PlanItem {
    param(
        [string]$Category,
        [string]$Action,    # Delete | RestoreBackup | Keep | Protect
        [string]$Path,
        [string]$Note,
        [string]$TargetPath = ''
    )
    $norm = Normalize-Path -Path $Path
    if ([string]::IsNullOrWhiteSpace($norm) -or (-not (Test-Path -LiteralPath $norm))) { return }
    # 若父目录已在待删除清单中，避免重复列出子项
    foreach ($existing in $actions) {
        if ($existing.Action -eq 'Delete' -and $existing.IsDir) {
            if ($norm.StartsWith($existing.Path + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
                return
            }
        }
    }
    $dedupKey = "$Action|$norm"
    if (-not $actionSeen.Add($dedupKey)) { return }
    $m = Get-PathMetrics -Path $norm
    if (-not $m.Exists) { return }
    $actions.Add([pscustomobject]@{
        Category   = $Category
        Action     = $Action
        Path       = $norm
        TargetPath = $TargetPath
        IsDir      = $m.IsDir
        FileCount  = $m.FileCount
        TotalBytes = $m.TotalBytes
        Note       = $Note
    })
}

function Scan-LocalModRoot {
    param(
        [string]$ScanRoot,
        [string]$CategoryLabel
    )
    if ([string]::IsNullOrWhiteSpace($ScanRoot) -or (-not (Test-Path -LiteralPath $ScanRoot))) { return }

    # 1. 递归找出该根目录下所有 UpscalerTuner*.dll 或 UpscalerTunerFG.dll.payload（不受文件夹名称影响）
    $hitFiles = @(Get-ChildItem -LiteralPath $ScanRoot -Recurse -File -Force -ErrorAction SilentlyContinue |
        Where-Object {
            $_.Name -like 'UpscalerTuner*.dll' -or
            $_.Name -like 'UpscalerTuner*.pdb' -or
            $_.Name -ieq 'UpscalerTunerFG.dll.payload' -or
            $_.Name -like 'UpscalerTuner*.zip'
        })

    $handledDirs = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

    foreach ($hf in $hitFiles) {
        if ($hf.Name -ieq 'UpscalerTuner.dll') {
            Record-FoundModDll -DllPath $hf.FullName -SourceKind $CategoryLabel
        }

        # 确定该文件所在的 Mod 目录（如 FGPayload 里的 payload 向上回退一层）
        $parentDir = $hf.Directory.FullName
        if ([string]::Equals($hf.Directory.Name, 'FGPayload', [System.StringComparison]::OrdinalIgnoreCase)) {
            $parentDir = $hf.Directory.Parent.FullName
        }

        if (Test-IsDedicatedUpscalerTunerDir -DirPath $parentDir -ScanRoot $ScanRoot) {
            if ($handledDirs.Add((Normalize-Path -Path $parentDir))) {
                $verText = ''
                $mainDll = Join-Path $parentDir 'UpscalerTuner.dll'
                if (Test-Path -LiteralPath $mainDll) {
                    $verText = " (v$(Get-ManagedAssemblyVersion -DllPath $mainDll))"
                }
                if ($cleanMod) {
                    Add-PlanItem -Category $CategoryLabel -Action 'Delete' -Path $parentDir -Note ("递归检出本地部署目录{0}" -f $verText)
                } else {
                    $keepWhy = if ($dlssOnlyMode) { '仅修复 DLSS 模式，保留' } else { '因 -NativeOnly 保留' }
                    Add-PlanItem -Category $CategoryLabel -Action 'Keep' -Path $parentDir -Note ("{0}{1}" -f $keepWhy, $verText)
                }
            }
        } else {
            # 散落文件（例如直接把 DLL 丢在 Mods\ 根目录或混放目录），精准删除单个文件
            if ($cleanMod) {
                Add-PlanItem -Category $CategoryLabel -Action 'Delete' -Path $hf.FullName -Note '递归检出散落的本地部署文件（不影响同目录其他 Mod）'
            } else {
                $keepWhy = if ($dlssOnlyMode) { '仅修复 DLSS 模式，保留' } else { '因 -NativeOnly 保留' }
                Add-PlanItem -Category $CategoryLabel -Action 'Keep' -Path $hf.FullName -Note $keepWhy
            }
        }
    }

    # 2. 兜底：若存在空的或仅剩 README/FGPayload 的 UpscalerTuner* 文件夹
    foreach ($d in @(Get-ChildItem -LiteralPath $ScanRoot -Directory -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -like '*UpscalerTuner*' })) {
        $normD = Normalize-Path -Path $d.FullName
        if ($handledDirs.Contains($normD)) { continue }
        if (Test-IsDedicatedUpscalerTunerDir -DirPath $normD -ScanRoot $ScanRoot) {
            if ($cleanMod) {
                Add-PlanItem -Category $CategoryLabel -Action 'Delete' -Path $normD -Note '残留 UpscalerTuner 本地目录'
            } else {
                $keepWhy = if ($dlssOnlyMode) { '仅修复 DLSS 模式，保留' } else { '因 -NativeOnly 保留' }
                Add-PlanItem -Category $CategoryLabel -Action 'Keep' -Path $normD -Note $keepWhy
            }
        }
    }
}

# --- A. 扫描每个 UserData 目录 ---
foreach ($ud in $userDataDirs) {
    $modJsonRoots = Get-ModDirectoryJsonRoots -UserData $ud

    # A1. 所有本地 Mod 搜索根（Mods\、.cache\Mods\local\、.cache\Mods\mods_unmanaged\、.packages\ 及 mod_directory.json 自定义 local 根）
    $localRoots = New-Object System.Collections.Generic.List[string]
    $localSeen  = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    Add-UniqueExistingDir -List $localRoots -Seen $localSeen -Path (Join-Path $ud 'Mods')
    Add-UniqueExistingDir -List $localRoots -Seen $localSeen -Path (Join-Path $ud '.cache\Mods\local')
    Add-UniqueExistingDir -List $localRoots -Seen $localSeen -Path (Join-Path $ud '.cache\Mods\mods_unmanaged')
    Add-UniqueExistingDir -List $localRoots -Seen $localSeen -Path (Join-Path $ud '.packages')
    foreach ($lr in $modJsonRoots.Local) {
        Add-UniqueExistingDir -List $localRoots -Seen $localSeen -Path $lr
    }
    foreach ($lr in $localRoots) {
        Scan-LocalModRoot -ScanRoot $lr -CategoryLabel '本地 Mod'
    }

    # A2. 扫描 PMOD 订阅缓存目录（pdx_mods 与旧版 mods_subscribed 及 mod_directory.json 中的 pdx_mods 根）
    $pdxRoots = New-Object System.Collections.Generic.List[string]
    $pdxSeen  = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    Add-UniqueExistingDir -List $pdxRoots -Seen $pdxSeen -Path (Join-Path $ud '.cache\Mods\pdx_mods')
    Add-UniqueExistingDir -List $pdxRoots -Seen $pdxSeen -Path (Join-Path $ud '.cache\Mods\mods_subscribed')
    foreach ($pr in $modJsonRoots.Pdx) {
        Add-UniqueExistingDir -List $pdxRoots -Seen $pdxSeen -Path $pr
    }

    $pmodEntries = New-Object System.Collections.Generic.List[object]
    $pmodDirSeen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($pr in $pdxRoots) {
        # 既查 170832_* 目录，也查任意子目录下含 UpscalerTuner.dll 的目录（兼容其他 ModId 或本地推送测试 ID）
        $candDirs = New-Object System.Collections.Generic.List[System.IO.DirectoryInfo]
        foreach ($d in @(Get-ChildItem -LiteralPath $pr -Directory -Filter '170832*' -ErrorAction SilentlyContinue)) { $candDirs.Add($d) }
        foreach ($dll in @(Get-ChildItem -LiteralPath $pr -Recurse -Filter 'UpscalerTuner.dll' -File -ErrorAction SilentlyContinue)) {
            $candDirs.Add($dll.Directory)
        }
        foreach ($cd in $candDirs) {
            $normCd = Normalize-Path -Path $cd.FullName
            if (-not $pmodDirSeen.Add($normCd)) { continue }
            $dllPath = Join-Path $normCd 'UpscalerTuner.dll'
            $ver = if (Test-Path -LiteralPath $dllPath) { Get-ManagedAssemblyVersion -DllPath $dllPath } else { 'no-dll' }
            if (Test-Path -LiteralPath $dllPath) {
                Record-FoundModDll -DllPath $dllPath -SourceKind "PMOD 订阅 ($($cd.Name))"
            }
            $rev = 0
            $mRev = [regex]::Match($cd.Name, '_(\d+)$')
            if ($mRev.Success) { $rev = [int]$mRev.Groups[1].Value }
            $pmodEntries.Add([pscustomobject]@{
                Name      = $cd.Name
                Path      = $normCd
                Revision  = $rev
                Version   = $ver
                LastWrite = $cd.LastWriteTime
            })
        }
    }

    if ($pmodEntries.Count -gt 0) {
        # 按修订号与修改时间降序，最新的一份为当前订阅版
        $ordered = @($pmodEntries | Sort-Object @{ Expression = { $_.Revision }; Descending = $true }, @{ Expression = { $_.LastWrite }; Descending = $true })
        for ($i = 0; $i -lt $ordered.Count; $i++) {
            $pe = $ordered[$i]
            if ($CleanPmodCache) {
                Add-PlanItem -Category 'PMOD 缓存' -Action 'Delete' -Path $pe.Path -Note ("重置 PMOD 订阅缓存 ({0}, v{1})，重启游戏后将自动重新拉取" -f $pe.Name, $pe.Version)
            } elseif ($i -gt 0 -and $cleanMod) {
                # 存在多个 170832_* 旧版本并存，自动清理旧副本消除版本冲突！
                Add-PlanItem -Category '重复 PMOD 缓存' -Action 'Delete' -Path $pe.Path -Note ("检测到多个 PMOD 缓存并存，移除旧版本 {0} (v{1})，保留最新 {2}" -f $pe.Name, $pe.Version, $ordered[0].Name)
            } else {
                Add-PlanItem -Category 'PMOD 订阅' -Action 'Keep' -Path $pe.Path -Note ("当前 PMOD 订阅版 ({0}, v{1})，默认保留（加 -CleanPmodCache 可强制重置）" -f $pe.Name, $pe.Version)
            }
        }
    }

    # A3. 检查 playset_config.json 中是否残留 local 来源的 UpscalerTuner
    $playsetJson = Join-Path $ud '.cache\Mods\playset_config.json'
    if (Test-Path -LiteralPath $playsetJson) {
        try {
            $pRaw = Get-Content -LiteralPath $playsetJson -Raw -ErrorAction Stop
            if ($pRaw -match '"source"\s*:\s*"local"[^}]*UpscalerTuner' -or $pRaw -match 'UpscalerTuner[^}]*"source"\s*:\s*"local"') {
                $diagNotes.Add("playset_config.json 中存在 source=local 的 UpscalerTuner 条目: $playsetJson")
            }
        } catch {
        }
    }

    # A4. 诊断日志提取（Modding.log / UpscalerTuner.log / Player.log）
    $modLog = Join-Path $ud 'Logs\Modding.log'
    if (Test-Path -LiteralPath $modLog) {
        try {
            $mHits = @(Select-String -Path $modLog -Pattern 'UpscalerTuner|170832' -ErrorAction SilentlyContinue)
            foreach ($h in ($mHits | Select-Object -Last 6)) {
                $diagNotes.Add("Modding.log: $($h.Line.Trim())")
            }
        } catch {
        }
    }
    $utLog = Join-Path $ud 'Logs\UpscalerTuner.log'
    if (Test-Path -LiteralPath $utLog) {
        try {
            $uHits = @(Select-String -Path $utLog -Pattern 'Loading UpscalerTuner|ABI mismatch|Conflict|dual-DLL|shadowing|not loaded|bound:' -ErrorAction SilentlyContinue)
            foreach ($h in ($uHits | Select-Object -Last 6)) {
                $diagNotes.Add("UpscalerTuner.log: $($h.Line.Trim())")
            }
        } catch {
        }
    }

    # A5. 用户配置与托管日志
    $settingsDir = Join-Path $ud 'ModsSettings\UpscalerTuner'
    if (Test-Path -LiteralPath $settingsDir) {
        if ($cleanSettings) {
            Add-PlanItem -Category '配置文件' -Action 'Delete' -Path $settingsDir -Note '移除 ModsSettings\UpscalerTuner'
        } else {
            Add-PlanItem -Category '配置文件' -Action 'Keep' -Path $settingsDir -Note '默认保留（加 -IncludeSettings 或 -All 可清理）'
        }
    }

    $logsDir = Join-Path $ud 'Logs'
    if (Test-Path -LiteralPath $logsDir) {
        foreach ($lf in @(Get-ChildItem -LiteralPath $logsDir -Filter 'UpscalerTuner*.log*' -File -Force -ErrorAction SilentlyContinue)) {
            if ($cleanLogs) {
                Add-PlanItem -Category '日志文件' -Action 'Delete' -Path $lf.FullName -Note '移除托管 Mod 日志'
            } else {
                Add-PlanItem -Category '日志文件' -Action 'Keep' -Path $lf.FullName -Note '默认保留（加 -IncludeLogs 或 -All 可清理）'
            }
        }
    }
}

# --- B. 扫描每个游戏根目录（支持多安装副本） ---
foreach ($gd in $gameDirs) {
    # B1. 检查是否有人把 Mod DLL 误放进 <GameDir>\Mods、BepInEx\plugins、Cities2_Data\Managed
    Scan-LocalModRoot -ScanRoot (Join-Path $gd 'Mods') -CategoryLabel '游戏目录误放 Mod'
    Scan-LocalModRoot -ScanRoot (Join-Path $gd 'BepInEx\plugins') -CategoryLabel 'BepInEx 误放 Mod'
    $managedUt = Join-Path $gd 'Cities2_Data\Managed\UpscalerTuner.dll'
    if (Test-Path -LiteralPath $managedUt) {
        Record-FoundModDll -DllPath $managedUt -SourceKind '游戏 Managed 目录'
        if ($cleanMod) {
            Add-PlanItem -Category '游戏目录误放 Mod' -Action 'Delete' -Path $managedUt -Note '移除误放入 Cities2_Data\Managed 的 UpscalerTuner.dll'
        }
    }

    # B2. 原生插帧桥接组件（dxgi.dll + UpscalerTuner_FG + 各类热替换残留）
    $fgDir        = Join-Path $gd 'UpscalerTuner_FG'
    $manifestPath = Join-Path $fgDir 'install.manifest'
    $manifestMap  = Read-ManifestFileHashes -ManifestPath $manifestPath
    $dxgiPath     = Join-Path $gd 'dxgi.dll'
    $dxgiBakPath  = Join-Path $gd 'dxgi.dll.bak'

    $willRemoveOurDxgi = $false
    if (Test-Path -LiteralPath $dxgiPath) {
        $probe = Test-IsUpscalerTunerDxgi -DxgiPath $dxgiPath -ManifestHashes $manifestMap
        if ($probe.IsOurs) {
            if ($cleanNative) {
                Add-PlanItem -Category '原生桥接' -Action 'Delete' -Path $dxgiPath -Note ("本 Mod 代理 ({0})" -f $probe.Reason)
                $willRemoveOurDxgi = $true
            } else {
                $keepWhy = if ($dlssOnlyMode) { '仅修复 DLSS 模式，保留' } else { '因 -ModOnly 保留' }
                Add-PlanItem -Category '原生桥接' -Action 'Keep' -Path $dxgiPath -Note $keepWhy
            }
        } else {
            Add-PlanItem -Category '原生桥接' -Action 'Protect' -Path $dxgiPath -Note ("第三方 dxgi.dll（{0}），拒绝删除" -f $probe.Reason)
        }
    }

    if ($willRemoveOurDxgi -and (Test-Path -LiteralPath $dxgiBakPath)) {
        if (-not $NoRestoreBackup) {
            Add-PlanItem -Category '原生桥接' -Action 'RestoreBackup' -Path $dxgiBakPath -TargetPath $dxgiPath -Note '自动还原安装前备份 dxgi.dll.bak -> dxgi.dll'
        } else {
            Add-PlanItem -Category '原生桥接' -Action 'Keep' -Path $dxgiBakPath -Note '因 -NoRestoreBackup 保留备份文件'
        }
    }

    if (Test-Path -LiteralPath $fgDir) {
        if ($cleanNative) {
            Add-PlanItem -Category '原生桥接' -Action 'Delete' -Path $fgDir -Note '移除 UpscalerTuner_FG 运行时、清单、INI 与日志'
        } else {
            $keepWhy = if ($dlssOnlyMode) { '仅修复 DLSS 模式，保留' } else { '因 -ModOnly 保留' }
            Add-PlanItem -Category '原生桥接' -Action 'Keep' -Path $fgDir -Note $keepWhy
        }
    }

    $rootResidualPatterns = @(
        'dxgi.dll.ut-old-*',
        'UpscalerTunerFG.dll',
        'UpscalerTunerFG.dll.ut-old-*',
        '.upscalertuner_write_probe'
    )
    foreach ($pat in $rootResidualPatterns) {
        foreach ($f in @(Get-ChildItem -LiteralPath $gd -Filter $pat -File -Force -ErrorAction SilentlyContinue)) {
            if ($cleanNative) {
                Add-PlanItem -Category '原生残余' -Action 'Delete' -Path $f.FullName -Note '移除热替换/探针残余文件'
            } else {
                $keepWhy = if ($dlssOnlyMode) { '仅修复 DLSS 模式，保留' } else { '因 -ModOnly 保留' }
                Add-PlanItem -Category '原生残余' -Action 'Keep' -Path $f.FullName -Note $keepWhy
            }
        }
    }

    $pluginFg = Join-Path $gd 'Cities2_Data\Plugins\x86_64\UpscalerTunerFG.dll'
    if (Test-Path -LiteralPath $pluginFg) {
        if ($cleanNative) {
            Add-PlanItem -Category '原生残余' -Action 'Delete' -Path $pluginFg -Note '移除误放入 Plugins\x86_64 的 UpscalerTunerFG.dll'
        }
    }

    # B3. 游戏本体双份 nvngx_dlss.dll 遮蔽冲突检测与可选一键修复
    $rootDlss    = Join-Path $gd 'nvngx_dlss.dll'
    $rootDlssBak = Join-Path $gd 'nvngx_dlss.dll.bak'
    $pluginDlss  = Join-Path $gd 'Cities2_Data\Plugins\x86_64\nvngx_dlss.dll'
    if ($RestoreDlssBackup -and (Test-Path -LiteralPath $rootDlssBak)) {
        Add-PlanItem -Category 'DLSS 修复' -Action 'RestoreDlssBackup' -Path $rootDlssBak -TargetPath $rootDlss -Note '将 nvngx_dlss.dll.bak 还原回游戏根目录 nvngx_dlss.dll'
    } elseif ((Test-Path -LiteralPath $rootDlss) -and (Test-Path -LiteralPath $pluginDlss)) {
        try {
            $v1Raw = ([System.Diagnostics.FileVersionInfo]::GetVersionInfo($rootDlss).FileVersion -replace ',', '.' -replace '\s', '')
            $v2Raw = ([System.Diagnostics.FileVersionInfo]::GetVersionInfo($pluginDlss).FileVersion -replace ',', '.' -replace '\s', '')
            $isRootOlder = $false
            $ver1 = $null; $ver2 = $null
            if ([version]::TryParse($v1Raw, [ref]$ver1) -and [version]::TryParse($v2Raw, [ref]$ver2)) {
                $isRootOlder = ($ver1 -lt $ver2)
            } elseif ($v1Raw -and $v2Raw -and $v1Raw -ne $v2Raw) {
                $isRootOlder = $true
            }
            if ($isRootOlder) {
                if ($FixDlssShadowing) {
                    Add-PlanItem -Category 'DLSS 修复' -Action 'FixDlss' -Path $rootDlss -TargetPath $pluginDlss -Note ("备份根目录旧版 ({0}) 为 nvngx_dlss.dll.bak，并同步替换为 Plugins 目录 DLSS 4.5 ({1})" -f $v1Raw, $v2Raw)
                } else {
                    $diagNotes.Add("检测到游戏自带双份 nvngx_dlss.dll 遮蔽冲突：根目录=$v1Raw < Plugins=$v2Raw（加 -FixDlssShadowing 可一键备份旧版并同步为 $v2Raw）")
                }
            }
        } catch {
        }
    }
}

# --- C. 可选全盘深度扫描 (-DeepScan) ---
if ($DeepScan) {
    Write-Host '正在执行全盘深度扫描（跳过 Windows / ProgramData / $Recycle.Bin / 本仓库目录）...' -ForegroundColor Cyan
    $skipTopDirs = @('Windows', 'ProgramData', '$Recycle.Bin', 'System Volume Information', 'Recovery', 'PerfLogs', 'MSOCache')
    $fixedDrives = @(Get-CimInstance Win32_LogicalDisk -Filter 'DriveType=3' -ErrorAction SilentlyContinue)
    foreach ($ld in $fixedDrives) {
        $drvRoot = $ld.DeviceID + '\'
        foreach ($top in @(Get-ChildItem -LiteralPath $drvRoot -Force -ErrorAction SilentlyContinue)) {
            if ($top.PSIsContainer -and ($skipTopDirs -contains $top.Name)) { continue }
            if (Test-IsInsideRepo -Path $top.FullName) { continue }
            if ($top.PSIsContainer) {
                $found = @(Get-ChildItem -LiteralPath $top.FullName -Recurse -Force -ErrorAction SilentlyContinue |
                    Where-Object {
                        ($_.Name -ieq 'UpscalerTuner.dll' -or $_.Name -ieq 'UpscalerTunerFG.dll' -or ($_.PSIsContainer -and $_.Name -ieq 'UpscalerTuner_FG')) -and
                        (-not (Test-IsInsideRepo -Path $_.FullName))
                    })
                foreach ($hit in $found) {
                    $normHit = Normalize-Path -Path $hit.FullName
                    if ($hit.Name -ieq 'UpscalerTuner.dll') {
                        if ($normHit -match '\\\.cache\\Mods\\(pdx_mods|mods_subscribed)\\') {
                            Record-FoundModDll -DllPath $normHit -SourceKind 'PMOD 订阅(全盘扫描)'
                            continue
                        }
                        Record-FoundModDll -DllPath $normHit -SourceKind '全盘扫描检出'
                        $parent = $hit.Directory.FullName
                        if (Test-IsDedicatedUpscalerTunerDir -DirPath $parent -ScanRoot $drvRoot) {
                            if ($cleanMod) { Add-PlanItem -Category '全盘检出 Mod' -Action 'Delete' -Path $parent -Note "全盘扫描检出本地副本 (v$(Get-ManagedAssemblyVersion -DllPath $normHit))" }
                        } else {
                            if ($cleanMod) { Add-PlanItem -Category '全盘检出 Mod' -Action 'Delete' -Path $normHit -Note "全盘扫描检出散落 DLL (v$(Get-ManagedAssemblyVersion -DllPath $normHit))" }
                        }
                    } elseif ($hit.PSIsContainer -and $hit.Name -ieq 'UpscalerTuner_FG') {
                        if ($cleanNative) {
                            Add-PlanItem -Category '全盘检出原生桥接' -Action 'Delete' -Path $normHit -Note '全盘扫描检出 UpscalerTuner_FG'
                            $sibDxgi = Join-Path $hit.Parent.FullName 'dxgi.dll'
                            if (Test-Path -LiteralPath $sibDxgi) {
                                $p = Test-IsUpscalerTunerDxgi -DxgiPath $sibDxgi -ManifestHashes (Read-ManifestFileHashes -ManifestPath (Join-Path $normHit 'install.manifest'))
                                if ($p.IsOurs) {
                                    Add-PlanItem -Category '全盘检出原生桥接' -Action 'Delete' -Path $sibDxgi -Note ("全盘扫描检出同目录 dxgi.dll ({0})" -f $p.Reason)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

# ==================== 3. 输出版本冲突诊断与清理报告 ====================

if ($allModDlls.Count -gt 0) {
    Write-Host '发现的全部 UpscalerTuner.dll 副本清单：' -ForegroundColor White
    foreach ($d in $allModDlls) {
        $verColor = if ($allModDlls.Count -gt 1) { 'Yellow' } else { 'Gray' }
        Write-Host ("  - [{0}] v{1} | {2} | {3}" -f $d.SourceKind, $d.Version, $d.LastWrite, $d.Path) -ForegroundColor $verColor
    }
    if ($allModDlls.Count -gt 1) {
        Write-Host ("  [!] 检测到 {0} 份 UpscalerTuner.dll 同时存在，这正是游戏内提示重复/版本冲突的直接原因！" -f $allModDlls.Count) -ForegroundColor Red
    }
    Write-Host ''
}

if ($diagNotes.Count -gt 0) {
    Write-Host '日志与配置诊断线索：' -ForegroundColor White
    foreach ($n in ($diagNotes | Select-Object -Unique)) {
        Write-Host ("  * {0}" -f $n) -ForegroundColor DarkGray
    }
    Write-Host ''
}

if ($actions.Count -eq 0) {
    Write-Host '未在常见及自动发现路径中检测到 UpscalerTuner 本地部署残余。' -ForegroundColor Green
    if (-not $DeepScan) {
        Write-Host '如果游戏内仍提示版本冲突，请使用以下任一命令进行全盘深度排查或重置 PMOD 缓存：' -ForegroundColor Yellow
        Write-Host '  powershell -NoProfile -ExecutionPolicy Bypass -File .\CleanupLocal.ps1 -DeepScan -DryRun' -ForegroundColor Cyan
        Write-Host '  powershell -NoProfile -ExecutionPolicy Bypass -File .\CleanupLocal.ps1 -DeepScan -CleanPmodCache' -ForegroundColor Cyan
    }
    exit 0
}

Write-Host '清理计划：' -ForegroundColor White
$deleteItems      = @($actions | Where-Object { $_.Action -eq 'Delete' })
$restoreItems     = @($actions | Where-Object { $_.Action -eq 'RestoreBackup' })
$fixDlssItems     = @($actions | Where-Object { $_.Action -eq 'FixDlss' })
$restoreDlssItems = @($actions | Where-Object { $_.Action -eq 'RestoreDlssBackup' })
$totalDeleteBytes = [long]0
$totalDeleteFiles = 0

foreach ($a in $actions) {
    $badge = switch ($a.Action) {
        'Delete'            { '[清理]'; $color = 'Yellow' }
        'RestoreBackup'     { '[还原]'; $color = 'Cyan' }
        'FixDlss'           { '[修复]'; $color = 'Green' }
        'RestoreDlssBackup' { '[还原]'; $color = 'Cyan' }
        'Protect'           { '[保护]'; $color = 'Magenta' }
        default             { '[保留]'; $color = 'DarkGray' }
    }
    if ($a.Action -eq 'Delete') {
        $totalDeleteBytes += $a.TotalBytes
        $totalDeleteFiles += $a.FileCount
    }
    $sizeText = Format-ByteSize -Bytes $a.TotalBytes
    $countText = if ($a.IsDir) { "$($a.FileCount) 个文件, $sizeText" } else { $sizeText }
    Write-Host ("  {0} [{1}] {2} ({3})" -f $badge, $a.Category, $a.Path, $countText) -ForegroundColor $color
    Write-Host ("         说明: {0}" -f $a.Note) -ForegroundColor DarkGray
}

Write-Host ''
if ($deleteItems.Count -eq 0 -and $restoreItems.Count -eq 0 -and $fixDlssItems.Count -eq 0 -and $restoreDlssItems.Count -eq 0) {
    Write-Host '当前清理范围内没有需要执行的修改项。' -ForegroundColor Green
    if (-not $FixDlssShadowing -and ($diagNotes | Where-Object { $_ -like '*nvngx_dlss.dll*' })) {
        Write-Host '提示：如需消除「双份 nvngx_dlss.dll 冲突」，请追加 -FixDlssShadowing 参数一键修复。' -ForegroundColor Yellow
    } elseif (-not $CleanPmodCache) {
        Write-Host '提示：若问题来自 Paradox Mods 订阅缓存本身，可加 -CleanPmodCache 重置，或加 -DeepScan 全盘排查隐藏副本。' -ForegroundColor Yellow
    }
    exit 0
}

$mutTotal = $deleteItems.Count + $restoreItems.Count + $fixDlssItems.Count + $restoreDlssItems.Count
Write-Host ("待执行汇总：{0} 项（其中待删除 {1} 项 / {2} 个文件 / 释放 {3}，DLSS 修复/还原 {4} 项）" -f $mutTotal, $deleteItems.Count, $totalDeleteFiles, (Format-ByteSize -Bytes $totalDeleteBytes), ($fixDlssItems.Count + $restoreDlssItems.Count)) -ForegroundColor White

if ($isPreview) {
    Write-Host ''
    Write-Host '[预览完成] 当前为 -DryRun / -WhatIf 模式，未修改任何文件。' -ForegroundColor Cyan
    exit 0
}

if (-not $Yes) {
    Write-Host ''
    $reply = Read-Host '确认执行以上清理操作？输入 Y 继续，其他键取消 [y/N]'
    if ($reply -notin @('y', 'Y', 'yes', 'YES')) {
        Write-Host '已取消清理，未修改任何文件。' -ForegroundColor Yellow
        exit 0
    }
}

# ==================== 4. 执行清理 ====================

Write-Host ''
$failed = New-Object System.Collections.Generic.List[string]
$removedCount = 0
$freedBytes = [long]0

foreach ($a in $deleteItems) {
    if (-not $PSCmdlet.ShouldProcess($a.Path, "删除 $($a.Category)")) { continue }
    try {
        if ($a.IsDir) {
            Remove-Item -LiteralPath $a.Path -Recurse -Force -ErrorAction Stop
        } else {
            Remove-Item -LiteralPath $a.Path -Force -ErrorAction Stop
        }
        $removedCount++
        $freedBytes += $a.TotalBytes
        Write-Host ("  [已删除] {0}" -f $a.Path) -ForegroundColor Green
    } catch {
        $msg = ("{0} -> {1}" -f $a.Path, $_.Exception.Message)
        $failed.Add($msg)
        Write-Host ("  [失败]   {0}" -f $msg) -ForegroundColor Red
    }
}

foreach ($r in $restoreItems) {
    if (-not $PSCmdlet.ShouldProcess($r.Path, "还原至 $($r.TargetPath)")) { continue }
    if (Test-Path -LiteralPath $r.TargetPath) {
        $msg = ("无法还原 {0}：目标 {1} 仍然存在" -f $r.Path, $r.TargetPath)
        $failed.Add($msg)
        Write-Host ("  [失败]   {0}" -f $msg) -ForegroundColor Red
        continue
    }
    try {
        Move-Item -LiteralPath $r.Path -Destination $r.TargetPath -Force -ErrorAction Stop
        Write-Host ("  [已还原] {0} -> {1}" -f $r.Path, $r.TargetPath) -ForegroundColor Cyan
    } catch {
        $msg = ("{0} -> {1}" -f $r.Path, $_.Exception.Message)
        $failed.Add($msg)
        Write-Host ("  [失败]   {0}" -f $msg) -ForegroundColor Red
    }
}

foreach ($fx in $fixDlssItems) {
    if (-not $PSCmdlet.ShouldProcess($fx.Path, "备份并同步替换为 $($fx.TargetPath)")) { continue }
    try {
        $bak = $fx.Path + '.bak'
        if (-not (Test-Path -LiteralPath $bak)) {
            Copy-Item -LiteralPath $fx.Path -Destination $bak -Force -ErrorAction Stop
            Write-Host ("  [已备份] {0} -> {1}" -f $fx.Path, $bak) -ForegroundColor DarkCyan
        }
        Copy-Item -LiteralPath $fx.TargetPath -Destination $fx.Path -Force -ErrorAction Stop
        $removedCount++
        Write-Host ("  [已修复] {0} <= {1}" -f $fx.Path, $fx.TargetPath) -ForegroundColor Green
    } catch {
        $msg = ("{0} -> {1}" -f $fx.Path, $_.Exception.Message)
        $failed.Add($msg)
        Write-Host ("  [失败]   {0}" -f $msg) -ForegroundColor Red
    }
}

foreach ($rd in $restoreDlssItems) {
    if (-not $PSCmdlet.ShouldProcess($rd.Path, "还原至 $($rd.TargetPath)")) { continue }
    try {
        Move-Item -LiteralPath $rd.Path -Destination $rd.TargetPath -Force -ErrorAction Stop
        $removedCount++
        Write-Host ("  [已还原] {0} -> {1}" -f $rd.Path, $rd.TargetPath) -ForegroundColor Cyan
    } catch {
        $msg = ("{0} -> {1}" -f $rd.Path, $_.Exception.Message)
        $failed.Add($msg)
        Write-Host ("  [失败]   {0}" -f $msg) -ForegroundColor Red
    }
}

# ==================== 5. 最终结果 ====================

Write-Host ''
if ($failed.Count -eq 0) {
    Write-Host ("清理完成：成功移除 {0} 项，释放 {1}。" -f $removedCount, (Format-ByteSize -Bytes $freedBytes)) -ForegroundColor Green
    exit 0
} else {
    Write-Host ("清理部分完成：成功 {0} 项，失败 {1} 项。" -f $removedCount, $failed.Count) -ForegroundColor Red
    Write-Host '若有文件被占用，请先彻底退出 Cities2.exe 后重新运行本脚本。' -ForegroundColor Yellow
    exit 1
}
