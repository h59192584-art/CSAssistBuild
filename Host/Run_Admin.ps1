$ErrorActionPreference = 'Stop'
$desktop = Join-Path (Split-Path -Parent $PSScriptRoot) 'CSAssist.exe'
if (-not (Test-Path -LiteralPath $desktop -PathType Leaf)) { throw 'CSAssist.exe not found. Extract the full application package.' }
Start-Process -FilePath $desktop -WorkingDirectory (Split-Path -Parent $desktop) -Verb RunAs
