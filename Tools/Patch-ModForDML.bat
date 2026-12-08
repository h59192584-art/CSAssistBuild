@echo off
setlocal
cd /d "%~dp0"
echo CSAssist - DirectML graph-capture model patch
echo Rewrites int64 Mod so DirectML can own every node (required for graph capture).
if "%~1"=="" (
    echo Drag an .onnx model onto this file, or run: Patch-ModForDML.bat MODEL.onnx
    pause
    exit /b 1
)
if not exist ".mod-env\Scripts\python.exe" (
    py -3.12 -m venv .mod-env
    if errorlevel 1 goto fail
)
if not exist ".mod-env\ready.flag" (
    ".mod-env\Scripts\python.exe" -m pip install --disable-pip-version-check -r requirements-mod.txt
    if errorlevel 1 goto fail
    type nul > ".mod-env\ready.flag"
)
".mod-env\Scripts\python.exe" patch_mod_for_dml.py %*
if errorlevel 1 goto fail
pause
exit /b 0
:fail
echo Failed. See errors above. Python 3.12 x64 and internet access are required for initial setup.
pause
exit /b 1
