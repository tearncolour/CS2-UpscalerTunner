[CmdletBinding(DefaultParameterSetName='Live')]
param(
    [Parameter(Mandatory,ParameterSetName='Live')][string]$PresentMon,
    [Parameter(Mandatory,ParameterSetName='Offline')][string]$Csv,
    [Parameter(ParameterSetName='Live')][ValidateRange(1,900)][int]$Seconds=60,
    [Parameter(Mandatory,ParameterSetName='Live')][ValidateSet('FSR','RTX40','RTX50')][string]$Profile,
    [Parameter(ParameterSetName='Live')][string]$ExpectedVersion='2.4.17',
    [int]$GameProcessId=0,
    [string]$Scenario='unspecified',
    [string]$OutDir=(Join-Path $PWD ('rtx-pacing-'+[guid]::NewGuid().ToString('N')))
)
$ErrorActionPreference='Stop'
$inv=[Globalization.CultureInfo]::InvariantCulture
$dest=[IO.Directory]::CreateDirectory($OutDir).FullName
$summaryPath=Join-Path $dest 'summary.json'
if(Test-Path -LiteralPath $summaryPath){throw "Output already exists: $summaryPath"}
$envInfo=$null
if($PSCmdlet.ParameterSetName -eq 'Live'){
    $pm=(Resolve-Path -LiteralPath $PresentMon).Path
    $game=@(Get-Process -Name Cities2 -ErrorAction SilentlyContinue | Where-Object { !$GameProcessId -or $_.Id -eq $GameProcessId })
    if($game.Count -ne 1){throw 'Specify one running Cities2 process using -GameProcessId.'}
    $GameProcessId=$game[0].Id
    $Csv=Join-Path $dest 'frames.csv'
    if(Test-Path -LiteralPath $Csv){throw "Output already exists: $Csv"}
    $graphics=@(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion)
    $modLog=Join-Path $env:USERPROFILE 'AppData/LocalLow/Colossal Order/Cities Skylines II/Logs/UpscalerTuner.log'
    $modLines=if(Test-Path -LiteralPath $modLog){@(Get-Content -LiteralPath $modLog | Select-String 'Loading UpscalerTuner v|Environment: GPU|FrameGenNative bound:|Options loaded:' | Select-Object -Last 4 | ForEach-Object {$_.Line})}
    $binding=$modLines | Where-Object {$_ -match 'FrameGenNative bound:'} | Select-Object -Last 1
    if(!$binding -or $binding -notmatch 'proxy=1, backend=(\d+).*GPU="([^"]+)"'){throw 'No active native provider identified.'}
    $provider=[int]$Matches[1]
    $gpu=$Matches[2]
    if($Profile -eq 'FSR'){
        if($provider -ne 2){throw 'Expected FSR FG, actual provider mismatch.'}
    }elseif($provider -ne 3 -or $gpu -notmatch ("RTX\s*"+$Profile.Substring(3)+"\d\d")){
        throw "Expected $Profile with DLSS-G. Detected $gpu backend=$provider."
    }
    $lines=Get-Content -LiteralPath $modLog
    if(!($modLines -match ("Loading UpscalerTuner v"+[regex]::Escape($ExpectedVersion)+"\.\.\.")) -or
       (Get-Item -LiteralPath $modLog).LastWriteTime -lt $game[0].StartTime -or
       $lines -match 'UpscalerTuner disposed'){throw 'Version or session mismatch.'}
    $root=Split-Path $game[0].Path -Parent
    $bridge=Join-Path $root 'UpscalerTuner_FG/UpscalerTunerFG.dll'
    $ini=Join-Path $root 'UpscalerTuner_FG/UpscalerTunerFG.ini'
    $hash=(Get-FileHash -LiteralPath $bridge).Hash
    $cfg=(Get-FileHash -LiteralPath $ini).Hash
    Copy-Item -LiteralPath $ini -Destination (Join-Path $dest 'before.ini')
    $sessionStart=$game[0].StartTime
    $envInfo=[ordered]@{requestedProfile=$Profile;activeAdapter=$gpu;backend=$provider;bridgeSha256=$hash;iniSha256=$cfg;adapters=$graphics;processStarted=$game[0].StartTime.ToString('o');presentMonVersion=(Get-Item -LiteralPath $pm).VersionInfo.FileVersion;presentMonSha256=(Get-FileHash -LiteralPath $pm).Hash;modLogContext=$modLines;captureStarted=(Get-Date).ToString('o')}
    & $pm --process_id $GameProcessId --session_name ('UT-Pacing-'+[guid]::NewGuid().ToString('N')) --track_frame_type --no_console_stats --timed $Seconds --terminate_after_timed --output_file $Csv
    if($LASTEXITCODE -ne 0){throw "PresentMon exited with $LASTEXITCODE"}
    if((Get-Process -Id $GameProcessId).StartTime -ne $sessionStart -or
       (Get-FileHash -LiteralPath $ini).Hash -ne $cfg -or
       (Get-FileHash -LiteralPath $bridge).Hash -ne $hash){throw 'Game session, settings or bridge changed during capture.'}
}
$rows=@(Import-Csv -LiteralPath $Csv)
if($rows.Count -eq 0){throw 'CSV contains no frame rows.'}
$columns=@($rows[0].PSObject.Properties.Name)
foreach($field in 'Application','ProcessID','SwapChainAddress'){
    if($field -notin $columns){throw "Missing PresentMon column: $field"}
}
$gameRows=@($rows | Where-Object { [IO.Path]::GetFileName($_.Application) -ieq 'Cities2.exe' -and (!$GameProcessId -or $_.ProcessID -eq "$GameProcessId") })
if(!$gameRows.Count){throw 'No matching Cities2.exe frames.'}
function Measure-Column($samples,[string]$field,[bool]$includeZero){
    $values=@(foreach($row in $samples){
        $v=0.0
        if([double]::TryParse($row.$field,[Globalization.NumberStyles]::Float,$inv,[ref]$v) -and ![double]::IsInfinity($v) -and ($v -gt 0 -or ($includeZero -and $v -eq 0))){$v}
    })
    if(!$values.Count){return [ordered]@{valid=0;excluded=$samples.Count}}
    [Array]::Sort($values)
    $result=[ordered]@{valid=$values.Count;excluded=$samples.Count-$values.Count}
    foreach($pct in 50,95,99){$i=[int][Math]::Ceiling($pct*$values.Count/100.0)-1;$result["p${pct}Ms"]=$values[$i]}
    $result.maxMs=$values[-1]
    if($field -in 'DisplayedTime','MsBetweenDisplayChange'){$result.holdsOver33_3ms=@($values|Where-Object {$_ -gt (1000.0/30)}).Count}
    return $result
}
$groups=@(foreach($g in ($gameRows | Group-Object ProcessID,SwapChainAddress)){
    $byType=[ordered]@{}
    if('FrameType' -in $columns){foreach($t in ($g.Group | Group-Object FrameType)){ $key=if($t.Name){$t.Name}else{'(empty)'}; $byType[$key]=$t.Count }}
    $metrics=[ordered]@{}
    foreach($col in 'MsBetweenPresents','CPUFrameTime','FrameTime','DisplayedTime','MsBetweenDisplayChange','GPUBusy','GPUTime','MsPCLatency','InstrumentedLatency'){
        if($col -in $columns){$metrics[$col]=Measure-Column $g.Group $col ($col -in 'GPUTime','GPUBusy')}
    }
    $drop=$null
    if('Dropped' -in $columns){$drop=@($g.Group | Where-Object {$_.Dropped -in '1','true'}).Count}
    $unshown=$null
    if('DisplayedTime' -in $columns){$unshown=@($g.Group | Where-Object {$_.DisplayedTime -eq 'NA'}).Count}
    $displaySamples=0
    foreach($field in 'DisplayedTime','MsBetweenDisplayChange'){
        if($metrics.Contains($field)){$displaySamples=[math]::Max($displaySamples,[int]$metrics[$field].valid)}
    }
    [ordered]@{hasDisplayIntervals=($displaySamples -gt 0);process=$g.Group[0].ProcessID;swapchain=$g.Group[0].SwapChainAddress;rows=$g.Count;explicitDropped=$drop;displayedTimeNA=$unshown;frameTypeCounts=$byType;metrics=$metrics}
})
$report=[ordered]@{scenario=$Scenario;source=$PSCmdlet.ParameterSetName;csvSha256=(Get-FileHash -LiteralPath $Csv).Hash;inputRows=$rows.Count;gameRows=$gameRows.Count;environment=$envInfo;groups=$groups}
$report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $summaryPath -Encoding utf8
Write-Output $summaryPath