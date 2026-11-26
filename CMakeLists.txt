cmake_minimum_required(VERSION 3.24)
project(WGCMonitorROI LANGUAGES CXX)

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

find_package(OpenVINO REQUIRED COMPONENTS Runtime)

add_executable(WGCMonitorROI
  src/main.cpp
  src/openvino_detector.h
  src/crosshair_detector.h
  src/pid_udp.h
  src/runtime_config.h
  src/resource_governor.h
  src/makcu_serial.h
  src/yolo_detector.h
  src/preprocess.h
  src/preprocess.cpp
  src/preprocess_avx2.cpp
)
target_compile_features(WGCMonitorROI PRIVATE cxx_std_20)
target_compile_definitions(WGCMonitorROI PRIVATE UNICODE _UNICODE)
target_compile_options(WGCMonitorROI PRIVATE /W4 /EHsc /utf-8)
# Keep AVX2 instructions isolated in one translation unit. The dispatcher
# checks Windows CPU/OS support before calling it; older CPUs use scalar code.
set_source_files_properties(src/preprocess_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")

target_include_directories(WGCMonitorROI PRIVATE "${ORT_INCLUDE_DIR}" "${DML_INCLUDE_DIR}")
target_link_libraries(WGCMonitorROI PRIVATE d3d11 d3d12 dxgi windowsapp user32 gdi32 ole32 advapi32 ws2_32 "${ORT_LIBRARY}" "${DML_LIBRARY}" openvino::runtime)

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
