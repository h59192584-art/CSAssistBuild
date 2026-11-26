@echo off
setlocal
cd /d "%~dp0"
echo CSAssist V1.33 - offline INT8 calibration tool
if not exist ".ptq-env\Scripts\python.exe" (
    py -3.12 -m venv .ptq-env
    if errorlevel 1 goto fail
)
if not exist ".ptq-env\ready.flag" (
    ".ptq-env\Scripts\python.exe" -m pip install --disable-pip-version-check -r requirements.txt
    if errorlevel 1 goto fail
    type nul > ".ptq-env\ready.flag"
)
".ptq-env\Scripts\python.exe" quantize_int8.py %*
if errorlevel 1 goto fail
pause
exit /b 0
:fail
echo Failed. See errors above. Python 3.12 x64 and internet access are required for initial setup.
pause
exit /b 1
