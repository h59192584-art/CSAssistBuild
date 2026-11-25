$ErrorActionPreference = 'Stop'
$scriptPath = Join-Path $PSScriptRoot 'MainConsole.ps1'
$powerShell = Join-Path $PSHOME 'powershell.exe'
$argumentLine = '-NoLogo -NoProfile -ExecutionPolicy Bypass -STA -File "' + $scriptPath + '"'
Start-Process -FilePath $powerShell -ArgumentList $argumentLine -WorkingDirectory $PSScriptRoot -Verb RunAs
