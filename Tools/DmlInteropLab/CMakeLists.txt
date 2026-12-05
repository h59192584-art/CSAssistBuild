cmake_minimum_required(VERSION 3.20)
project(DmlInteropLab LANGUAGES CXX)
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Windows x64 required")
endif()
foreach(v ORT_INCLUDE_DIR ORT_LIBRARY ORT_RUNTIME_DIR DML_INCLUDE_DIR DML_LIBRARY DML_RUNTIME_DLL)
  if(NOT EXISTS "${${v}}")
    message(FATAL_ERROR "Missing dependency: ${v}")
  endif()
endforeach()
add_executable(dml_interop_lab main.cpp)
target_compile_features(dml_interop_lab PRIVATE cxx_std_17)
target_include_directories(dml_interop_lab PRIVATE "${ORT_INCLUDE_DIR}" "${DML_INCLUDE_DIR}")
target_link_libraries(dml_interop_lab PRIVATE d3d12 dxgi "${ORT_LIBRARY}" "${DML_LIBRARY}")
add_custom_command(TARGET dml_interop_lab POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${ORT_RUNTIME_DIR}" "$<TARGET_FILE_DIR:dml_interop_lab>"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DML_RUNTIME_DLL}" "$<TARGET_FILE_DIR:dml_interop_lab>/DirectML.dll"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/synthetic.onnx" "$<TARGET_FILE_DIR:dml_interop_lab>/synthetic.onnx")
