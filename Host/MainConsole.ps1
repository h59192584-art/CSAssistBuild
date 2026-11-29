#requires -Version 5.1
$ErrorActionPreference = 'Stop'
$desktop = Join-Path (Split-Path -Parent $PSScriptRoot) 'CSAssist.exe'
if (-not (Test-Path -LiteralPath $desktop -PathType Leaf)) { throw 'CSAssist.exe not found. Extract the full application package and launch CSAssist.exe.' }
Start-Process -FilePath $desktop -WorkingDirectory (Split-Path -Parent $desktop)
