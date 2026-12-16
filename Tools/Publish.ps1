# 发布 / 更新 UpscalerTuner 到 Paradox Mods（完整打包：托管 C# Mod + FGPayload\*.payload 原生插帧运行时）。
# 原生 DLL 统一改名为 .payload 放进 FGPayload 子目录，避免 CS2 模组加载器将其当作 .NET 程序集加载；
# 玩家在游戏「选项 → 超分与插帧调优 → 帧生成 / 插帧」里点「安装插帧组件并重启」即可一键部署到游戏根目录。
# 用法（在 PowerShell 中）：
#   .\Tools\Publish.ps1                     # 自动使用游戏已登录的 Paradox 账号（首次 Publish，已有 ModId 则 NewVersion）
#   .\Tools\Publish.ps1 -Command Update     # 仅更新封面/介绍/可见性，不上传新版本
#   .\Tools\Publish.ps1 -Email you@x.com    # 自动登录失败时使用邮箱 + 密码登录
#   .\Tools\Publish.ps1 -DryRun             # 仅编译、打包并执行上传前检查，不实际上传
param(
    [string]$Email,
    [ValidateSet('Auto', 'Publish', 'NewVersion', 'Update')]
    [string]$Command = 'Auto',
    [string]$GamePath = '',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($GamePath)) {
    if (-not [string]::IsNullOrWhiteSpace($env:CSII_INSTALLATIONPATH)) {
        $GamePath = $env:CSII_INSTALLATIONPATH
    } else {
        $GamePath = 'D:\SteamLibrary\steamapps\common\Cities Skylines II'
    }
}

$root        = Split-Path $PSScriptRoot -Parent
$config      = Join-Path $root 'Properties\PublishConfiguration.xml'
$thumb       = Join-Path $root 'Properties\Thumbnail.png'
$nativeBin   = Join-Path $root 'native\bin'
$nativeFgDir = Join-Path $nativeBin 'UpscalerTuner_FG'
$publisher   = Join-Path $GamePath 'Cities2_Data\Content\Game\.ModdingToolchain\ModPublisher\ModPublisher.exe'
if (-not (Test-Path $config)) { throw "找不到发布配置：$config" }
if (-not (Test-Path $thumb))  { throw "找不到封面图片：$thumb" }
if (-not $DryRun -and -not (Test-Path $publisher)) { throw "找不到 ModPublisher：$publisher" }

$thumbBytes = (Get-Item $thumb).Length
if ($thumbBytes -gt 2202009) {
    throw "封面图片超过 Paradox Mods 2.1 MB 上限：$thumbBytes bytes"
}

$xml = [xml](Get-Content $config -Raw -Encoding UTF8)
$modId = $xml.Publish.ModId.Value
$accessLevel = $xml.Publish.AccessLevel.Value
$modVersion = $xml.Publish.ModVersion.Value
if ($Command -eq 'Auto') {
    if ([string]::IsNullOrWhiteSpace($modId)) {
        $Command = 'Publish'
    } else {
        $Command = 'NewVersion'
    }
}

Write-Host "== 1. 编译 C# Release 构建 (DeployToGame=false) =="
dotnet build (Join-Path $root 'UpscalerTuner.csproj') -c Release -p:DeployToGame=false "-p:CS2Path=$GamePath" | Out-Host
if ($LASTEXITCODE -ne 0) { throw "C# 编译失败" }

Write-Host "== 2. 整理 Paradox Mods 完整上传包（托管程序集 + FGPayload\*.payload） =="
$content = Join-Path $root 'bin\PublishContent'
if (Test-Path $content) { Remove-Item $content -Recurse -Force }
$payloadDst = Join-Path $content 'FGPayload'
New-Item -ItemType Directory -Path $payloadDst -Force | Out-Null

$releaseDir = Join-Path $root 'bin\Release'
Copy-Item (Join-Path $releaseDir 'UpscalerTuner.dll') $content
Copy-Item (Join-Path $releaseDir '0Harmony.dll') $content
if (Test-Path (Join-Path $releaseDir 'UpscalerTuner.pdb')) {
    Copy-Item (Join-Path $releaseDir 'UpscalerTuner.pdb') $content
}

$payloadPairs = @(
    @{ Src = (Join-Path $nativeBin   'dxgi.dll');                                Dst = 'dxgi.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'UpscalerTunerFG.dll');                     Dst = 'UpscalerTunerFG.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'amd_fidelityfx_loader_dx12.dll');          Dst = 'amd_fidelityfx_loader_dx12.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'amd_fidelityfx_framegeneration_dx12.dll'); Dst = 'amd_fidelityfx_framegeneration_dx12.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'sl.interposer.dll');                       Dst = 'sl.interposer.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'sl.common.dll');                           Dst = 'sl.common.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'sl.dlss_g.dll');                           Dst = 'sl.dlss_g.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'sl.reflex.dll');                           Dst = 'sl.reflex.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'sl.pcl.dll');                              Dst = 'sl.pcl.dll.payload' },
    @{ Src = (Join-Path $nativeFgDir 'nvngx_dlssg.dll');                         Dst = 'nvngx_dlssg.dll.payload' }
)

foreach ($p in $payloadPairs) {
    if (-not (Test-Path $p.Src)) {
        throw "缺少原生插帧载荷文件：$($p.Src)（请先运行 native\build_native.cmd）"
    }
    Copy-Item $p.Src (Join-Path $payloadDst $p.Dst) -Force
}

# 严格校验：根目录只能有托管文件，FGPayload 下不能有任何裸 .dll 防止被游戏扫描加载
$rootDlls = Get-ChildItem $content -File | Select-Object -ExpandProperty Name
$allowedRoot = @('UpscalerTuner.dll', 'UpscalerTuner.pdb', '0Harmony.dll')
$unexpectedRoot = $rootDlls | Where-Object { $allowedRoot -notcontains $_ }
if ($unexpectedRoot) {
    throw "上传根目录包含多余文件：$($unexpectedRoot -join ', ')"
}
$strayPayloadDlls = Get-ChildItem $payloadDst -Recurse -File -Filter '*.dll'
if ($strayPayloadDlls) {
    throw "FGPayload 中存在未改名为 .payload 的 .dll：$($strayPayloadDlls.Name -join ', ')"
}

$allUploaded = Get-ChildItem $content -Recurse -File
$totalBytes = ($allUploaded | Measure-Object -Property Length -Sum).Sum
Write-Host ("上传内容检查通过：共 {0} 个文件，未压缩总计 {1:N2} MB（含 10 个 FGPayload\*.payload）" -f $allUploaded.Count, ($totalBytes / 1MB))
Write-Host "封面检查通过：$thumb ($([math]::Round($thumbBytes/1KB,1)) KB)"
Write-Host "配置摘要：Command=$Command | ModId='$modId' | Version=$modVersion | AccessLevel=$accessLevel"

if ($DryRun) {
    Write-Host "DryRun 完成（未执行实际上传）。"
    return
}

$publishArgs = @($Command, $config, '-c', $content, '-v')
if ($Email) {
    $secure = Read-Host "Paradox 账号密码" -AsSecureString
    $plain = [Runtime.InteropServices.Marshal]::PtrToStringAuto([Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure))
    $publishArgs += @('--noAutoLogin', '-e', $Email, '-p', $plain)
}

Write-Host "== 3. 运行 ModPublisher $Command =="
Push-Location $root
try {
    $output = & $publisher @publishArgs 2>&1
    $exitCode = $LASTEXITCODE
    $output | ForEach-Object { Write-Host $_ }
    if ($exitCode -ne 0) {
        throw "ModPublisher 失败（退出码 $exitCode）"
    }

    if ($Command -eq 'Publish' -and [string]::IsNullOrWhiteSpace($modId)) {
        $joined = ($output | Out-String)
        $m = [regex]::Match($joined, '(?i)(?:Mod\s+published\s+with\s+Id|Mod\s*ID|Published\s+mod\s+with\s+id|ModId)\s*[:=#]?\s*(\d{5,8})')
        if ($m.Success) {
            $newId = $m.Groups[1].Value
            $rawXml = Get-Content $config -Raw -Encoding UTF8
            $updatedXml = $rawXml -replace '<ModId Value="" />', "<ModId Value=`"$newId`" />"
            if ($updatedXml -ne $rawXml) {
                [IO.File]::WriteAllText($config, $updatedXml, (New-Object System.Text.UTF8Encoding($false)))
                Write-Host "已自动回写平台分配的 ModId=$newId 到 $config"
            }
        }
    }
}
finally {
    Pop-Location
}
Write-Host "Paradox Mods 发布完成。"
