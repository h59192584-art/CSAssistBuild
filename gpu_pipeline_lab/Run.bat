@echo off
cd /d "%~dp0"
if not exist gpu_pipeline_lab.exe (echo Windows executable missing. & pause & exit /b 1)
gpu_pipeline_lab.exe
pause
