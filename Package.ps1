# 一键编译（原生 C++ + C# Mod）、运行全量验证（实机 GPU 冒烟 + 托管 PatchTest）、
# 安装到本地游戏目录并打包部署包：dist\UpscalerTuner-<版本>.zip
# 用法：powershell -ExecutionPolicy Bypass -File Package.ps1
param(
    [switch]$SkipLocalInstall,
    [switch]$SkipTests,
    [switch]$SkipNativeBuild
)

$ErrorActionPreference = 'Stop'
$Root        = $PSScriptRoot
$OutManaged  = Join-Path $Root 'bin\Release'
$NativeRoot  = Join-Path $Root 'native'
$NativeBin   = Join-Path $NativeRoot 'bin'
$NativeFgDir = Join-Path $NativeBin 'UpscalerTuner_FG'
$GameRoot    = if ($env:CSII_INSTALLATIONPATH) { $env:CSII_INSTALLATIONPATH } else { 'D:\SteamLibrary\steamapps\common\Cities Skylines II' }
$GameManaged = if ($env:CSII_MANAGEDPATH) { $env:CSII_MANAGEDPATH } else { Join-Path $GameRoot 'Cities2_Data\Managed' }
$UserData    = if ($env:CSII_USERDATAPATH) { $env:CSII_USERDATAPATH } else { Join-Path $env:USERPROFILE 'AppData\LocalLow\Colossal Order\Cities Skylines II' }

if (-not $SkipNativeBuild) {
    Write-Host '== 1. 编译原生 C++ 插帧桥接层 (UpscalerTunerFG.dll + dxgi.dll + FgSmokeTest.dll)'
    cmd.exe /c (Join-Path $NativeRoot 'build_native.cmd')
    if ($LASTEXITCODE -ne 0) { throw '原生 C++ 编译失败' }
}

if (-not $SkipTests) {
    Write-Host '== 2. 运行实机 GPU 冒烟测试 (FgSmokeTest.dll on local GPU)'
    $smokeDll = Join-Path $NativeBin 'FgSmokeTest.dll'
    $escapedSmoke = $smokeDll.Replace('\', '\\')
    $smokeCode = @"
using System;
using System.Runtime.InteropServices;
public static class PkgSmokeRunner {
    [DllImport("$escapedSmoke", CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int RunFgSmokeTest(string binDir);
}
"@
    if (-not ('PkgSmokeRunner' -as [type])) { Add-Type -TypeDefinition $smokeCode }
    $smokeRc = [PkgSmokeRunner]::RunFgSmokeTest($NativeBin)
    if ($smokeRc -ne 0) { throw "实机 GPU 冒烟测试失败 (rc=$smokeRc)" }

    Write-Host '== 2b. 运行 NVIDIA DLSS-G & DRS 共享资源池 D3D12 WARP 单元测试 (FgDlssUnitTest.dll)'
    $dlssUtDll = Join-Path $NativeRoot 'obj\ut\FgDlssUnitTest.dll'
    $escapedUt = $dlssUtDll.Replace('\', '\\')
    $utCode = @"
using System;
using System.Runtime.InteropServices;
public static class PkgDlssUtRunner {
    [DllImport("$escapedUt", CallingConvention = CallingConvention.Cdecl)]
    public static extern int RunFgDlssUnitTest();
}
"@
    if (-not ('PkgDlssUtRunner' -as [type])) { Add-Type -TypeDefinition $utCode }
    $utRc = [PkgDlssUtRunner]::RunFgDlssUnitTest()
    if ($utRc -ne 0) { throw "FgDlssUnitTest 失败 (rc=$utRc)" }
}

$deployArg = if ($SkipLocalInstall) { '-p:DeployToGame=false' } else { '-p:DeployToGame=true' }
$modeText  = if ($SkipLocalInstall) { '(跳过本地安装)' } else { '+ 部署到本地 Mods 目录' }
Write-Host "== 3. 编译 C# Mod (Release) $modeText"
dotnet build (Join-Path $Root 'UpscalerTuner.csproj') -c Release $deployArg -nologo -v minimal
if ($LASTEXITCODE -ne 0) { throw 'UpscalerTuner C# 编译失败' }

if (-not $SkipTests) {
    Write-Host '== 4. 运行 C# 离线 PatchTest（全部 6 组补丁 + C++/C# ABI 字节对齐 + 选项 UI/词条）'
    dotnet build (Join-Path $Root 'tests\PatchTest\PatchTest.csproj') -c Release -nologo -v q
    if ($LASTEXITCODE -ne 0) { throw 'PatchTest 编译失败' }
    $testDll = Join-Path $Root 'tests\PatchTest\bin\Release\net10.0\PatchTest.dll'
    $modDll  = Join-Path $OutManaged 'UpscalerTuner.dll'
    dotnet $testDll $GameManaged $modDll
    if ($LASTEXITCODE -ne 0) { throw '离线 PatchTest 未通过，中止打包' }
}

# 确认全部打包文件齐全
$managedFiles = @(
    @{ Source = Join-Path $OutManaged 'UpscalerTuner.dll'; Entry = 'Mods/UpscalerTuner/UpscalerTuner.dll' },
    @{ Source = Join-Path $OutManaged '0Harmony.dll';      Entry = 'Mods/UpscalerTuner/0Harmony.dll' },
    @{ Source = Join-Path $Root 'README.md';               Entry = 'Mods/UpscalerTuner/README.md' }
)

$nativeRuntimeNames = @(
    'UpscalerTunerFG.dll',
    'amd_fidelityfx_loader_dx12.dll',
    'amd_fidelityfx_framegeneration_dx12.dll',
    'sl.interposer.dll',
    'sl.common.dll',
    'sl.dlss_g.dll',
    'sl.reflex.dll',
    'sl.pcl.dll',
    'nvngx_dlssg.dll'
)

$nativeFiles = @(
    @{ Source = Join-Path $NativeBin 'dxgi.dll'; Entry = 'GameRoot/dxgi.dll' }
)
$payloadFiles = @(
    @{ Source = Join-Path $NativeBin 'dxgi.dll'; Entry = 'Mods/UpscalerTuner/FGPayload/dxgi.dll.payload' }
)
foreach ($n in $nativeRuntimeNames) {
    $nativeFiles  += @{ Source = Join-Path $NativeFgDir $n; Entry = "GameRoot/UpscalerTuner_FG/$n" }
    $payloadFiles += @{ Source = Join-Path $NativeFgDir $n; Entry = "Mods/UpscalerTuner/FGPayload/$n.payload" }
}

$rootFiles = @(
    @{ Source = Join-Path $Root 'Install.bat';   Entry = 'Install.bat' },
    @{ Source = Join-Path $Root 'Uninstall.bat'; Entry = 'Uninstall.bat' },
    @{ Source = Join-Path $Root 'README.md';     Entry = 'README.md' }
)

$allFiles = $managedFiles + $payloadFiles + $nativeFiles + $rootFiles
foreach ($f in $allFiles) {
    if (-not (Test-Path $f.Source)) { throw "缺少打包文件: $($f.Source)" }
}

# 本地完整安装（C# Mod + 游戏根目录原生 FG 代理）
if (-not $SkipLocalInstall) {
    Write-Host '== 5. 同步本地完整安装（C# Mod + 游戏根目录原生 FG 代理）'
    $localModDir = Join-Path $UserData 'Mods\UpscalerTuner'
    Copy-Item (Join-Path $Root 'README.md') (Join-Path $localModDir 'README.md') -Force

    $localFgDir = Join-Path $GameRoot 'UpscalerTuner_FG'
    New-Item -ItemType Directory -Force -Path $localFgDir | Out-Null
    Copy-Item (Join-Path $NativeBin 'dxgi.dll') (Join-Path $GameRoot 'dxgi.dll') -Force
    foreach ($n in $nativeRuntimeNames) {
        Copy-Item (Join-Path $NativeFgDir $n) (Join-Path $localFgDir $n) -Force
    }
    Write-Host "  已安装 C# Mod -> $localModDir"
    Write-Host "  已安装原生 FG 代理 -> $GameRoot\dxgi.dll + $localFgDir"
}

Write-Host '== 6. 产物内容卫生检查'
$forbidden = @('Project Metropolis', 'DayNightFixer', 'SomeBugFixer', 'BootOptimizer')
$checkSources = @(
    (Join-Path $OutManaged 'UpscalerTuner.dll'),
    (Join-Path $NativeBin 'dxgi.dll'),
    (Join-Path $NativeFgDir 'UpscalerTunerFG.dll'),
    (Join-Path $Root 'README.md')
)
foreach ($src in $checkSources) {
    $bytes  = [System.IO.File]::ReadAllBytes($src)
    $utf8   = [System.Text.Encoding]::UTF8.GetString($bytes)
    $utf16  = [System.Text.Encoding]::Unicode.GetString($bytes)
    $utf16b = if ($bytes.Length -gt 1) { [System.Text.Encoding]::Unicode.GetString($bytes, 1, $bytes.Length - 1) } else { '' }
    foreach ($word in $forbidden) {
        if ($utf8.Contains($word) -or $utf16.Contains($word) -or $utf16b.Contains($word)) {
            throw "$(Split-Path $src -Leaf) 中包含不应出现的字符串 '$word'，中止打包"
        }
    }
}
Write-Host '卫生检查通过'

Write-Host '== 7. 生成部署压缩包'
$version = [System.Reflection.AssemblyName]::GetAssemblyName((Join-Path $OutManaged 'UpscalerTuner.dll')).Version.ToString(3)
$dist = Join-Path $Root 'dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null
$zip = Join-Path $dist "UpscalerTuner-$version.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    foreach ($f in $allFiles) {
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $archive,
            $f.Source,
            $f.Entry,
            [System.IO.Compression.CompressionLevel]::Optimal)
    }
}
finally {
    $archive.Dispose()
}

$hash = (Get-FileHash -Algorithm SHA256 -Path $zip).Hash
Write-Host "已生成部署包: $zip"
Write-Host "SHA256: $hash"

$check = [System.IO.Compression.ZipFile]::OpenRead($zip)
try {
    $check.Entries | ForEach-Object {
        Write-Host ("  {0,-60} ({1,12:N0} bytes)" -f $_.FullName, $_.Length)
    }
}
finally {
    $check.Dispose()
}
