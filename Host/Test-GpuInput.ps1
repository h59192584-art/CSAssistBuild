param(
  [Parameter(Mandatory=$true)][string]$Model,
  [ValidateSet(256,320,416,512,640)][int]$ModelSize=416,
  [ValidateRange(64,1440)][int]$Roi=416,
  [ValidateRange(10,300)][int]$Seconds=30,
  [ValidateRange(0,30)][int]$Monitor=0,
  [ValidateSet(1,2)][int]$Requests=1
)
$ErrorActionPreference='Stop'
$exe=Join-Path $PSScriptRoot 'WGCMonitorROI.exe'
if(!(Test-Path -LiteralPath $exe)){throw 'Build the Windows package first; WGCMonitorROI.exe is missing.'}
$modelPath=(Resolve-Path -LiteralPath $Model).Path
if($modelPath.Contains('"')){throw 'Invalid model path.'}
$out=Join-Path $PSScriptRoot ('gpu-input-test-'+(Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Path $out | Out-Null
$cases=@(@{Name='WGC-host';Capture='monitor';Remote=$false},@{Name='WGC-remote';Capture='monitor';Remote=$true},@{Name='DXGI-host';Capture='dxgi';Remote=$false},@{Name='DXGI-remote';Capture='dxgi';Remote=$true})
foreach($case in $cases){
  $dir=Join-Path $out $case.Name
  New-Item -ItemType Directory -Path $dir | Out-Null
  $name='Local\CSAssist.GpuInputTest.'+[Guid]::NewGuid().ToString('N')
  $event=New-Object System.Threading.EventWaitHandle($false,[System.Threading.EventResetMode]::ManualReset,$name)
  $proc=$null
  try {
    # Keep async scheduling, model, ROI and display fixed in all four runs.
    $argsLine="--fixed-read-only --no-preview --backend openvino --ov-async --ov-input fp32 --dispatch event --capture $($case.Capture) --monitor $Monitor --roi $Roi --model-size $ModelSize --ov-requests $Requests --wgc-buffers 2 --wgc-min-interval-ms 4 --model `"$modelPath`" --stop-event $name --parent-pid $PID"
    if($case.Remote){$argsLine+=' --ov-remote'}
    $stdout=Join-Path $dir 'stdout.txt';$stderr=Join-Path $dir 'stderr.txt'
    Write-Host "Testing $($case.Name) - keep the same continuously changing visual test content on the selected monitor."
    $proc=Start-Process -FilePath $exe -ArgumentList $argsLine -WorkingDirectory $dir -RedirectStandardOutput $stdout -RedirectStandardError $stderr -PassThru -WindowStyle Hidden
    $deadline=(Get-Date).AddMinutes(3)
    $ready=$false
    while((Get-Date) -lt $deadline){
      $proc.Refresh();if($proc.HasExited){break}
      if((Test-Path $stdout) -and (Select-String -Path $stdout -Pattern '\[PERF\]' -Quiet)){$ready=$true;break}
      Start-Sleep -Milliseconds 500
    }
    if(!$ready){Write-Warning "$($case.Name) did not reach performance reporting. Inspect stderr and stdout.";continue}
    # The first 5 seconds are warm-up; retain all original samples for inspection.
    Start-Sleep -Seconds 5
    $sampleStart=Get-Date
    $first= @(Select-String -Path $stdout -Pattern '^\[PERF\]').Count
    while(((Get-Date)-$sampleStart).TotalSeconds -lt $Seconds){$proc.Refresh();if($proc.HasExited){break};Start-Sleep -Milliseconds 500}
    $proc.Refresh()
    if($proc.HasExited){Write-Warning "$($case.Name) exited before the test interval ended."}
    $lines=@(Select-String -Path $stdout -Pattern '^\[PERF\]' | Select-Object -Skip $first | ForEach-Object {$_.Line})
    if($lines.Count -gt 0){$lines | Set-Content -Path (Join-Path $dir 'measurement.txt') -Encoding UTF8}
    if($case.Remote -and !($lines | Where-Object {$_ -match 'GpuInputReady=1' -and $_ -match 'GpuInputCompleted=[1-9][0-9]*' -and $_ -match 'Readback/s=0(\s|$)'})){
      Write-Warning "$($case.Name): no successful remote inference with zero pixel readbacks was observed."
    }
  } finally {
    if($proc){$proc.Refresh();if(!$proc.HasExited){[void]$event.Set();if(!$proc.WaitForExit(10000)){Write-Warning 'Graceful stop timed out; terminating the read-only test process.';$proc.Kill();$proc.WaitForExit()}};Write-Host "Exit code: $($proc.ExitCode)";$proc.Dispose()}
    $event.Dispose()
  }
}
Write-Host "Logs: $out"
