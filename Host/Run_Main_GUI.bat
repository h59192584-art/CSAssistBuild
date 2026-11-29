@echo off
setlocal
if not exist "%~dp0..\CSAssist.exe" (
  echo CSAssist.exe not found. Extract the full package.
  pause
  exit /b 1
)
start "" "%~dp0..\CSAssist.exe"
