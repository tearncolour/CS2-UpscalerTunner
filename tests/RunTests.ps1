$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Game = if ($env:CSII_MANAGEDPATH) { $env:CSII_MANAGEDPATH } else { 'D:\SteamLibrary\steamapps\common\Cities Skylines II\Cities2_Data\Managed' }

dotnet build (Join-Path $Root 'UpscalerTuner.csproj') -c Release -p:DeployToGame=false -nologo -v q
if ($LASTEXITCODE -ne 0) { throw 'UpscalerTuner build failed' }
dotnet build (Join-Path $PSScriptRoot 'PatchTest\PatchTest.csproj') -c Release -nologo -v q
if ($LASTEXITCODE -ne 0) { throw 'PatchTest build failed' }

$Test = Join-Path $PSScriptRoot 'PatchTest\bin\Release\net10.0\PatchTest.dll'
$ModDll = Join-Path $Root 'bin\Release\UpscalerTuner.dll'
dotnet $Test $Game $ModDll
exit $LASTEXITCODE
