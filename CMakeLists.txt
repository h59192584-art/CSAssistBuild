cmake_minimum_required(VERSION 3.24)
project(WGCMonitorROI VERSION 5.0.2 LANGUAGES CXX)
# Unmodified user-provided V3 headers are packaged in an ASCII-path archive.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/v3_upstream")
file(ARCHIVE_EXTRACT INPUT "${CMAKE_CURRENT_SOURCE_DIR}/src/v3/upstream.zip" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/v3_upstream")

if(NOT DEFINED ORT_INCLUDE_DIR OR NOT EXISTS "${ORT_INCLUDE_DIR}/onnxruntime_cxx_api.h")
  message(FATAL_ERROR "ORT_INCLUDE_DIR must point to the ONNX Runtime native include folder")
endif()
if(NOT DEFINED ORT_LIBRARY OR NOT EXISTS "${ORT_LIBRARY}")
  message(FATAL_ERROR "ORT_LIBRARY must point to onnxruntime.lib")
endif()
if(NOT DEFINED ORT_RUNTIME_DIR OR NOT EXISTS "${ORT_RUNTIME_DIR}/onnxruntime.dll")
  message(FATAL_ERROR "ORT_RUNTIME_DIR must point to the ONNX Runtime win-x64 native runtime folder")
endif()
if(NOT DEFINED DML_INCLUDE_DIR OR NOT EXISTS "${DML_INCLUDE_DIR}/DirectML.h")
  message(FATAL_ERROR "DML_INCLUDE_DIR must point to the DirectML native include folder")
endif()
if(NOT DEFINED DML_LIBRARY OR NOT EXISTS "${DML_LIBRARY}")
  message(FATAL_ERROR "DML_LIBRARY must point to DirectML.lib")
endif()
if(NOT DEFINED DML_RUNTIME_DLL OR NOT EXISTS "${DML_RUNTIME_DLL}")
  message(FATAL_ERROR "DML_RUNTIME_DLL must point to DirectML.dll")
endif()
if(NOT DEFINED OPENCL_HEADERS_DIR OR NOT EXISTS "${OPENCL_HEADERS_DIR}/CL/cl.h")
  message(FATAL_ERROR "OPENCL_HEADERS_DIR must point to Khronos OpenCL-Headers")
endif()
if(NOT DEFINED OPENCL_CPP_INCLUDE_DIR OR NOT EXISTS "${OPENCL_CPP_INCLUDE_DIR}/CL/cl2.hpp")
  message(FATAL_ERROR "OPENCL_CPP_INCLUDE_DIR must point to Khronos OpenCL-CLHPP")
endif()
if(NOT DEFINED OPENCL_LIBRARY OR NOT EXISTS "${OPENCL_LIBRARY}")
  message(FATAL_ERROR "OPENCL_LIBRARY must point to the Khronos OpenCL ICD loader import library")
endif()

find_package(OpenVINO REQUIRED COMPONENTS Runtime)

# Standalone native conversion utility; no capture or output-device dependencies.
add_executable(OpenVinoIRConverter src/onnx_to_ir.cpp)
target_compile_features(OpenVinoIRConverter PRIVATE cxx_std_20)
target_compile_options(OpenVinoIRConverter PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(OpenVinoIRConverter PRIVATE openvino::runtime)


add_executable(WGCMonitorROI
  src/main.cpp
  src/capture_geometry.h
  src/openvino_detector.h
  src/gpu_preprocess.h
  src/gpu_remote_diagnostics.h
  src/crosshair_detector.h
  src/pid_udp.h
  src/runtime_config.h
  src/resource_governor.h
  src/makcu_serial.h
  src/latency_stats.h
  src/yolo_detector.h
  src/preprocess.h
  src/preprocess.cpp
  src/preprocess_avx2.cpp
)
target_compile_features(WGCMonitorROI PRIVATE cxx_std_20)
target_compile_definitions(WGCMonitorROI PRIVATE UNICODE _UNICODE CSASSIST_V3_CONTROL)
target_include_directories(WGCMonitorROI PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/v3_upstream")
target_compile_options(WGCMonitorROI PRIVATE /W4 /EHsc /utf-8)
# Keep AVX2 instructions isolated in one translation unit. The dispatcher
# checks Windows CPU/OS support before calling it; older CPUs use scalar code.
set_source_files_properties(src/preprocess_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")

target_include_directories(WGCMonitorROI PRIVATE "${ORT_INCLUDE_DIR}" "${DML_INCLUDE_DIR}" "${OPENCL_HEADERS_DIR}" "${OPENCL_CPP_INCLUDE_DIR}")
target_link_libraries(WGCMonitorROI PRIVATE d3d11 d3dcompiler d3d12 dxgi windowsapp user32 gdi32 ole32 advapi32 ws2_32 "${ORT_LIBRARY}" "${DML_LIBRARY}" "${OPENCL_LIBRARY}" openvino::runtime)

add_custom_command(TARGET WGCMonitorROI POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${ORT_RUNTIME_DIR}" "$<TARGET_FILE_DIR:WGCMonitorROI>")
add_custom_command(TARGET WGCMonitorROI POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy
    "${DML_RUNTIME_DLL}" "$<TARGET_FILE_DIR:WGCMonitorROI>/DirectML.dll")

# V1.25 regression tests for adaptive PID, crosshair-relative origin, and CSCTRL2 UDP sender.
add_executable(pid_udp_tests tests/pid_udp_tests.cpp src/pid_udp.h src/runtime_config.h)
target_compile_features(pid_udp_tests PRIVATE cxx_std_20)
target_compile_options(pid_udp_tests PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(pid_udp_tests PRIVATE ws2_32)
enable_testing()
add_test(NAME pid_udp_zero_suppression COMMAND pid_udp_tests)
add_executable(v3_adapter_tests tests/v3_adapter_tests.cpp)
target_compile_features(v3_adapter_tests PRIVATE cxx_std_20)
target_compile_definitions(v3_adapter_tests PRIVATE CSASSIST_V3_CONTROL)
target_include_directories(v3_adapter_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/v3_upstream")
target_compile_options(v3_adapter_tests PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(v3_adapter_tests PRIVATE ws2_32)
add_test(NAME v3_original_adapter COMMAND v3_adapter_tests)

add_executable(latency_stats_tests tests/latency_stats_tests.cpp src/latency_stats.h)
target_compile_features(latency_stats_tests PRIVATE cxx_std_20)
add_test(NAME latency_timing_window_statistics COMMAND latency_stats_tests)

# V1.25 synthetic HSV/connected-component reticle regression test.
add_executable(crosshair_tracker_tests tests/crosshair_tracker_tests.cpp src/crosshair_detector.h)
target_compile_features(crosshair_tracker_tests PRIVATE cxx_std_20)
target_compile_options(crosshair_tracker_tests PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(crosshair_tracker_tests PRIVATE user32)
add_test(NAME crosshair_tracker_detection_and_coast COMMAND crosshair_tracker_tests)

add_executable(resource_governor_tests tests/resource_governor_tests.cpp src/resource_governor.h)
target_compile_features(resource_governor_tests PRIVATE cxx_std_20)
add_test(NAME resource_governor_and_pacing COMMAND resource_governor_tests)

add_executable(preprocess_tests tests/preprocess_tests.cpp src/preprocess.cpp src/preprocess_avx2.cpp)
target_compile_features(preprocess_tests PRIVATE cxx_std_20)
add_test(NAME preprocess_scalar_simd_equivalence COMMAND preprocess_tests)

# WARP checks D3D shader output without requiring an Intel physical GPU.
add_executable(gpu_preprocess_tests tests/gpu_preprocess_tests.cpp src/gpu_preprocess.h)
add_executable(gpu_remote_diagnostics_tests tests/gpu_remote_diagnostics_tests.cpp src/gpu_remote_diagnostics.h)
target_compile_features(gpu_remote_diagnostics_tests PRIVATE cxx_std_20)
add_test(NAME gpu_remote_diagnostics_math COMMAND gpu_remote_diagnostics_tests)
target_compile_features(gpu_preprocess_tests PRIVATE cxx_std_20)
target_compile_definitions(gpu_preprocess_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(gpu_preprocess_tests PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(gpu_preprocess_tests PRIVATE d3d11 d3dcompiler windowsapp)
add_test(NAME gpu_preprocess_warp COMMAND gpu_preprocess_tests)

set_tests_properties(gpu_preprocess_warp PROPERTIES SKIP_RETURN_CODE 77)
add_executable(ov_callback_tests tests/ov_callback_tests.cpp)
target_compile_features(ov_callback_tests PRIVATE cxx_std_20)
target_compile_definitions(ov_callback_tests PRIVATE NOMINMAX)
target_link_libraries(ov_callback_tests PRIVATE openvino::runtime)
add_test(NAME openvino_callback_lifecycle COMMAND ov_callback_tests)
set_tests_properties(openvino_callback_lifecycle PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)

# Device-free observation gap diagnostic regression.
add_executable(observation_gap_tests tests/observation_gap_tests.cpp src/observation_gap.h src/output_cancel_gate.h)
target_compile_features(observation_gap_tests PRIVATE cxx_std_20)
add_test(NAME observation_gap_diagnostics COMMAND observation_gap_tests)
set_tests_properties(observation_gap_diagnostics PROPERTIES TIMEOUT 20)

# Backend-independent ROI geometry regression.
add_executable(capture_geometry_tests tests/capture_geometry_tests.cpp)
target_compile_features(capture_geometry_tests PRIVATE cxx_std_20)
add_test(NAME capture_geometry COMMAND capture_geometry_tests)

# Device-free physical motion state-machine regression.
add_executable(physical_motion_mask_tests tests/physical_motion_mask_tests.cpp)
target_compile_features(physical_motion_mask_tests PRIVATE cxx_std_20)
add_test(NAME physical_motion_mask_gate COMMAND physical_motion_mask_tests)

# Portable split/shared async notification regression.
find_package(Threads REQUIRED)
add_executable(async_wake_channels_tests tests/async_wake_channels_tests.cpp)
target_compile_features(async_wake_channels_tests PRIVATE cxx_std_20)
target_link_libraries(async_wake_channels_tests PRIVATE Threads::Threads)
add_test(NAME async_wake_lifecycle COMMAND async_wake_channels_tests)
set_tests_properties(async_wake_lifecycle PROPERTIES TIMEOUT 20)

# Offline asynchronous model diagnostics, bundled with the desktop application.
add_executable(OpenVinoAsyncLab Tools/AsyncLab/main.cpp)
target_compile_features(OpenVinoAsyncLab PRIVATE cxx_std_20)
target_compile_options(OpenVinoAsyncLab PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(OpenVinoAsyncLab PRIVATE openvino::runtime)
add_test(NAME offline_async_pool_fp32_fp16 COMMAND OpenVinoAsyncLab --self-test)
set_tests_properties(offline_async_pool_fp32_fp16 PROPERTIES TIMEOUT 120)
