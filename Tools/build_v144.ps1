$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = (Get-Location).Path
$tmp = $env:RUNNER_TEMP

function Assert-LastExit([string]$label) {
  if ($LASTEXITCODE -ne 0) { throw "$label failed with exit code $LASTEXITCODE" }
}
function Download-Nuget([string]$id,[string]$version,[string]$folder) {
  $lower = $id.ToLowerInvariant()
  $nupkg = Join-Path $tmp "$lower.$version.nupkg"
  $url = "https://api.nuget.org/v3-flatcontainer/$lower/$version/$lower.$version.nupkg"
  Invoke-WebRequest -Uri $url -OutFile $nupkg
  New-Item -ItemType Directory -Force -Path $folder | Out-Null
  Expand-Archive -Path $nupkg -DestinationPath $folder -Force
}

# ONNX Runtime DirectML import/runtime files.
$ortRoot = Join-Path $tmp 'ort-directml'
Download-Nuget 'Microsoft.ML.OnnxRuntime.DirectML' '1.22.0' $ortRoot
$ortInc = Get-ChildItem $ortRoot -Filter onnxruntime_cxx_api.h -File -Recurse | Select-Object -First 1
$ortLib = Get-Item (Join-Path $ortRoot 'runtimes\win-x64\native\onnxruntime.lib') -ErrorAction SilentlyContinue
if (-not $ortLib) { $ortLib = Get-Item (Join-Path $ortRoot 'build\native\lib\win-x64\onnxruntime.lib') -ErrorAction SilentlyContinue }
$ortDll = Get-Item (Join-Path $ortRoot 'runtimes\win-x64\native\onnxruntime.dll') -ErrorAction SilentlyContinue
if (-not $ortInc -or -not $ortLib -or -not $ortDll) { throw 'ONNX Runtime DirectML package is incomplete' }
$env:ORT_INCLUDE_DIR = $ortInc.DirectoryName
$env:ORT_LIBRARY = $ortLib.FullName
$env:ORT_RUNTIME_DIR = $ortDll.DirectoryName

# DirectML redistributable.
$dmlRoot = Join-Path $tmp 'directml'
Download-Nuget 'Microsoft.AI.DirectML' '1.15.4' $dmlRoot
$dmlInc = Get-ChildItem $dmlRoot -Filter DirectML.h -File -Recurse | Select-Object -First 1
$dmlLib = Get-ChildItem $dmlRoot -Filter DirectML.lib -File -Recurse | Where-Object FullName -Match 'x64' | Select-Object -First 1
$dmlDll = Get-ChildItem $dmlRoot -Filter DirectML.dll -File -Recurse | Where-Object FullName -Match 'x64' | Select-Object -First 1
if (-not $dmlInc -or -not $dmlLib -or -not $dmlDll) { throw 'DirectML package is incomplete' }
$env:DML_INCLUDE_DIR = $dmlInc.DirectoryName
$env:DML_LIBRARY = $dmlLib.FullName
$env:DML_RUNTIME_DLL = $dmlDll.FullName

# Khronos OpenCL headers and loader import library for D3D11 interop.
$clHeaders = Join-Path $tmp 'OpenCL-Headers'
$clHpp = Join-Path $tmp 'OpenCL-CLHPP'
$clLoader = Join-Path $tmp 'OpenCL-ICD-Loader'
git clone --depth 1 https://github.com/KhronosGroup/OpenCL-Headers.git $clHeaders
Assert-LastExit 'OpenCL-Headers checkout'
git clone --depth 1 https://github.com/KhronosGroup/OpenCL-CLHPP.git $clHpp
Assert-LastExit 'OpenCL-CLHPP checkout'
git clone --depth 1 https://github.com/KhronosGroup/OpenCL-ICD-Loader.git $clLoader
Assert-LastExit 'OpenCL ICD Loader checkout'
$env:OPENCL_HEADERS_DIR = $clHeaders
$env:OPENCL_CPP_INCLUDE_DIR = Join-Path $clHpp 'include'
$clBuild = Join-Path $clLoader 'build'
cmake -S $clLoader -B $clBuild -G 'Visual Studio 17 2022' -A x64 -DOPENCL_ICD_LOADER_HEADERS_DIR="$env:OPENCL_HEADERS_DIR" -DOPENCL_ICD_LOADER_BUILD_SHARED_LIBS=ON -DENABLE_OPENCL_LAYERS=OFF -DENABLE_OPENCL_LAYERINFO=OFF
Assert-LastExit 'OpenCL ICD Loader configure'
cmake --build $clBuild --config Release --target OpenCL --parallel
Assert-LastExit 'OpenCL ICD Loader build'
$clLib = Get-ChildItem $clBuild -Filter OpenCL.lib -File -Recurse | Select-Object -First 1
if (-not $clLib) { throw 'OpenCL.lib was not produced' }
$env:OPENCL_LIBRARY = $clLib.FullName

# Official OpenVINO native Windows runtime.
$ovRoot = Join-Path $tmp 'openvino_2026.4.1'
$ovZip = Join-Path $tmp 'openvino_2026.4.1.zip'
New-Item -ItemType Directory -Force -Path $ovRoot | Out-Null
$ovUrl = 'https://storage.openvinotoolkit.org/repositories/openvino/packages/2026.4.1/windows/openvino_toolkit_windows_2026.4.1.22982.07f9c262b05_x86_64.zip'
& curl.exe -fL --retry 3 --connect-timeout 30 --output $ovZip $ovUrl
Assert-LastExit 'OpenVINO download'
tar -xf $ovZip -C $ovRoot
Assert-LastExit 'OpenVINO extract'
$ovConfig = Get-ChildItem $ovRoot -Filter OpenVINOConfig.cmake -File -Recurse | Select-Object -First 1
$ovRuntime = Get-ChildItem $ovRoot -Filter openvino.dll -File -Recurse | Where-Object DirectoryName -Match 'Release' | Select-Object -First 1
if (-not $ovConfig -or -not $ovRuntime) { throw 'OpenVINO CMake config or Release runtime not found' }
$env:OpenVINO_DIR = $ovConfig.DirectoryName
$env:OV_BIN_DIR = $ovRuntime.DirectoryName
$env:OV_ARCHIVE_ROOT = $ovRoot

# Configure and build native host.
cmake -S . -B build -G 'Visual Studio 17 2022' -A x64 -DORT_INCLUDE_DIR="$env:ORT_INCLUDE_DIR" -DORT_LIBRARY="$env:ORT_LIBRARY" -DORT_RUNTIME_DIR="$env:ORT_RUNTIME_DIR" -DDML_INCLUDE_DIR="$env:DML_INCLUDE_DIR" -DDML_LIBRARY="$env:DML_LIBRARY" -DDML_RUNTIME_DLL="$env:DML_RUNTIME_DLL" -DOPENCL_HEADERS_DIR="$env:OPENCL_HEADERS_DIR" -DOPENCL_CPP_INCLUDE_DIR="$env:OPENCL_CPP_INCLUDE_DIR" -DOPENCL_LIBRARY="$env:OPENCL_LIBRARY" -DOpenVINO_DIR="$env:OpenVINO_DIR"
Assert-LastExit 'CSAssist CMake configure'
cmake --build build --config Release --parallel
Assert-LastExit 'CSAssist native build'

# Native tests, including the new readback timing-window regression.
$tbb = Get-ChildItem $ovRoot -Filter tbb12.dll -File -Recurse | Where-Object DirectoryName -NotMatch 'Debug' | Select-Object -First 1
if (-not $tbb) { throw 'OpenVINO tbb12.dll not found' }
$env:Path = "$env:OV_BIN_DIR;$($tbb.DirectoryName);$env:Path"
ctest --test-dir build -C Release --output-on-failure
Assert-LastExit 'Native CTest suite'

# WPF desktop control panel and its self-test.
dotnet build Desktop/CSAssist.Desktop.csproj -c Release -o desktop-out
Assert-LastExit 'Desktop build'
$desktopTest = Start-Process -FilePath (Join-Path $root 'desktop-out/CSAssist.exe') -ArgumentList '--self-test' -Wait -PassThru
if ($desktopTest.ExitCode -ne 0) { throw "Desktop self-test failed: $($desktopTest.ExitCode)" }

# Verify and stage the GPU plugin, ONNX frontend and runtime DLLs.
foreach ($required in @('openvino_intel_gpu_plugin.dll','openvino_onnx_frontend.dll')) {
  if (-not (Get-ChildItem $env:OV_BIN_DIR -Filter $required -File -Recurse | Select-Object -First 1)) { throw "Missing OpenVINO component: $required" }
}
$stage = Join-Path $root 'package'
$hostStage = Join-Path $stage 'Host'
$receiverStage = Join-Path $stage 'Receiver'
New-Item -ItemType Directory -Force -Path $stage,$hostStage,$receiverStage | Out-Null
Copy-Item 'build\Release\*' $stage -Recurse -Force
foreach ($testExe in @('gpu_preprocess_tests.exe','ov_callback_tests.exe','readback_metrics_tests.exe','preprocess_tests.exe','resource_governor_tests.exe','pid_udp_tests.exe','latency_stats_tests.exe','crosshair_tracker_tests.exe')) {
  Remove-Item (Join-Path $stage $testExe) -ErrorAction SilentlyContinue
}
foreach ($name in @('openvino.dll','openvino_intel_gpu_plugin.dll','openvino_onnx_frontend.dll','openvino_ir_frontend.dll','cache.json')) {
  $found = Get-ChildItem $env:OV_BIN_DIR -Filter $name -File -Recurse | Select-Object -First 1
  if (-not $found) { if ($name -eq 'cache.json') { continue } else { throw "Missing required OpenVINO file: $name" } }
  Copy-Item $found.FullName $stage -Force
}
foreach ($name in @('tbb12.dll','tbbmalloc.dll','tbbmalloc_proxy.dll')) {
  if (-not (Test-Path (Join-Path $stage $name))) {
    $found = Get-ChildItem $ovRoot -Filter $name -File -Recurse | Where-Object DirectoryName -NotMatch 'Debug' | Select-Object -First 1
    if ($found) { Copy-Item $found.FullName $stage -Force }
  }
}
if (-not (Test-Path (Join-Path $stage 'openvino_intel_gpu_plugin.dll'))) { throw 'OpenVINO GPU plugin not staged' }
Get-ChildItem $stage -File | Copy-Item -Destination $hostStage -Force
Copy-Item 'Host\*' $hostStage -Recurse -Force
Copy-Item 'Receiver\*' $receiverStage -Recurse -Force
Copy-Item 'desktop-out\*' $stage -Force
Copy-Item 'Tools' $stage -Recurse -Force
Copy-Item 'V1.44.0-Guide.md' $stage -Force
@'
CSAssist V1.44.0 - Windows 11 x64
Start CSAssist.exe. Keep Host runtime DLLs beside Host\WGCMonitorROI.exe.
For B580 readback A/B, stop any active inference and use Help -> Open B580 readback A/B test, or Host\Run_V1.44_Readback_AB_256.bat.
A/B modes are fixed read-only and do not send mouse, UDP or MAKCU output. Menu 5 enables OpenVINO profiling and is diagnostic only; do not compare its FPS with normal mode.
See V1.44.0-Guide.md. The private ONNX model is not bundled.
'@ | Set-Content -Path (Join-Path $stage 'README_FIRST.txt') -Encoding UTF8
# Root is the desktop app only; native host runtime is in Host/.
Get-ChildItem $stage -File | Where-Object { $_.Extension -in @('.dll','.lib') -or $_.Name -eq 'WGCMonitorROI.exe' -or $_.Name -like 'Run_*.bat' } | Remove-Item -Force

# Buildable source archive.
$sourceRoot = Join-Path $tmp 'CSAssist-V1.44.0-Source'
New-Item -ItemType Directory -Force -Path $sourceRoot | Out-Null
foreach ($folder in @('src','tests','Tools','test_shims','docs','Host','Receiver')) { if (Test-Path $folder) { Copy-Item $folder $sourceRoot -Recurse -Force } }
New-Item -ItemType Directory -Force -Path (Join-Path $sourceRoot 'Desktop') | Out-Null
Copy-Item 'Desktop\*.cs','Desktop\*.csproj','Desktop\app.manifest' (Join-Path $sourceRoot 'Desktop') -Force
Copy-Item 'CMakeLists.txt','README.md','.gitattributes' $sourceRoot -Force
Get-ChildItem -File -Filter 'V1.*.md' | Copy-Item -Destination $sourceRoot -Force
New-Item -ItemType Directory -Force -Path (Join-Path $sourceRoot '.github\workflows') | Out-Null
Copy-Item '.github\workflows\windows-build.yml','.github\workflows\v144-build.yml' (Join-Path $sourceRoot '.github\workflows') -Force
$sourceZip = Join-Path $root 'CSAssist-V1.44.0-Source.zip'
Compress-Archive -Path (Join-Path $sourceRoot '*') -DestinationPath $sourceZip -Force
Write-Host "V1.44 package ready: $stage"
Write-Host "V1.44 source ready: $sourceZip"
