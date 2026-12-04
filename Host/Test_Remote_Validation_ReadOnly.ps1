# Read-only OpenVINO remote tensor correctness check on a controlled desktop test pattern.
# Never enables device output. Use a non-game test scene.
[CmdletBinding()]
param(
    [ValidateSet("Direct","Copy")][string]$Mode = "Direct",
    [string]$Model = "",
    [ValidateSet("monitor","dxgi")][string]$Capture = "monitor",
    [ValidateRange(64,4096)][int]$Roi = 640
)
$ErrorActionPreference = "Stop"
$exe = Join-Path $PSScriptRoot "WGCMonitorROI.exe"
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Put this script alongside the V3.1.13 WGCMonitorROI.exe." }
$logDir = Join-Path $PSScriptRoot "logs"
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$log = Join-Path $logDir ("remote-{0}-{1}.log" -f $Mode,(Get-Date -Format "yyyyMMdd-HHmmss"))
$argv = @("--capture",$Capture,"--roi","$Roi","--backend","openvino","--ov-input","fp32","--ov-requests","1","--dispatch","event","--wgc-buffers","2","--ov-remote","--remote-execution","sync","--gpu-sync","auto","--fixed-read-only","--no-preview")
if ($Mode -eq "Direct") { $argv += "--gpu-direct-alias" }
if ($Model) { $argv += @("--model",(Resolve-Path -LiteralPath $Model).Path) }
"Requested mode: $Mode; capture: $Capture; device output disabled." | Tee-Object -FilePath $log
"Arguments: $($argv -join ' ')" | Tee-Object -FilePath $log -Append
Write-Host "Display a controlled changing desktop test pattern, not a game. Close the test normally when finished. Log: $log"
Push-Location $PSScriptRoot
try {
    # Preserve both streams, including startup rejection reasons.
    $ErrorActionPreference = "Continue"
    & $exe @argv 2>&1 | ForEach-Object { $_.ToString() } | Tee-Object -FilePath $log -Append
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
"Exit code: $code" | Tee-Object -FilePath $log -Append
Write-Host "Startup path and rejection messages:"
Select-String -LiteralPath $log -Pattern "Bridge path=|Direct alias .*test passed|Direct alias rejected|RemoteTensor path rejected|shared context initialization failed|ownership unresolved|\[ERROR\]" | ForEach-Object { Write-Host $_.Line }
Write-Host "Log saved: $log"
