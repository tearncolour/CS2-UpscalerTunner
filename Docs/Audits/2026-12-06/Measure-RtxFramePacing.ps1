[CmdletBinding(DefaultParameterSetName='Live')]
param(
    [Parameter(Mandatory,ParameterSetName='Live')][string]$PresentMon,
    [Parameter(Mandatory,ParameterSetName='Offline')][string]$Csv,
    [Parameter(ParameterSetName='Live')][ValidateRange(1,900)][int]$Seconds=60,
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
    $envInfo=[ordered]@{adapters=$graphics;processStarted=$game[0].StartTime.ToString('o');presentMonVersion=(Get-Item -LiteralPath $pm).VersionInfo.FileVersion;presentMonSha256=(Get-FileHash -LiteralPath $pm).Hash;modLogContext=$modLines;captureStarted=(Get-Date).ToString('o')}
    & $pm --process_id $GameProcessId --session_name ('UT-Pacing-'+[guid]::NewGuid().ToString('N')) --track_frame_type --no_console_stats --timed $Seconds --terminate_after_timed --output_file $Csv
    if($LASTEXITCODE -ne 0){throw "PresentMon exited with $LASTEXITCODE"}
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
    [ordered]@{process=$g.Group[0].ProcessID;swapchain=$g.Group[0].SwapChainAddress;rows=$g.Count;explicitDropped=$drop;displayedTimeNA=$unshown;frameTypeCounts=$byType;metrics=$metrics}
})
$report=[ordered]@{scenario=$Scenario;csvSha256=(Get-FileHash -LiteralPath $Csv).Hash;inputRows=$rows.Count;gameRows=$gameRows.Count;environment=$envInfo;groups=$groups}
$report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $summaryPath -Encoding utf8
Write-Output $summaryPath