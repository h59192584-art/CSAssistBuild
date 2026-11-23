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

add_executable(WGCMonitorROI src/main.cpp src/yolo_detector.h)
target_compile_features(WGCMonitorROI PRIVATE cxx_std_20)
target_compile_definitions(WGCMonitorROI PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(WGCMonitorROI PRIVATE /W4 /EHsc /utf-8)
target_include_directories(WGCMonitorROI PRIVATE "${ORT_INCLUDE_DIR}")
target_link_libraries(WGCMonitorROI PRIVATE d3d11 dxgi windowsapp user32 gdi32 ole32 "${ORT_LIBRARY}")

add_custom_command(TARGET WGCMonitorROI POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${ORT_RUNTIME_DIR}" "$<TARGET_FILE_DIR:WGCMonitorROI>")
