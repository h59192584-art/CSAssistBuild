@echo off
cd /d "%~dp0"
GpuVisionLab.exe
if errorlevel 1 echo GPU test failed. See error above.
pause
