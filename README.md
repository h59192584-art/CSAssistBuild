# WGC Monitor ROI Tester

Windows 11 C++20 desktop capture prototype.

This tool captures a display using Windows Graphics Capture, then copies a configurable center region using Direct3D 11 on the GPU. It displays the ROI in a preview window; it never reads or modifies game memory.

To get a Windows executable, open **Actions > Build Windows EXE**, select the latest successful run, download the **WGCMonitorROI-Windows-x64** artifact, unzip and double-click the EXE.

Preview hotkeys: 1=256px; 2=320px; 3=416px; +/-=size; S=save a bitmap; Esc=quit. Command line: --monitor N --roi N --offset-x N --offset-y N.

Capture-only test software. No aim assistance, automated input, or anti-cheat bypass.