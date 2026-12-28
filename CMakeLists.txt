cmake_minimum_required(VERSION 3.18)
project(EdgeGuard LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(EDGE_BOARD "Build the RK3566 Linux terminal" OFF)
include(CTest)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(BUILD_TESTING)
  foreach(name region_alarm score_gate)
    add_executable(${name}_test tests/${name}_test.cpp)
    target_include_directories(${name}_test PRIVATE src/alerts src/ai)
    add_test(NAME ${name} COMMAND ${name}_test)
  endforeach()
  add_test(NAME tooling COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_SOURCE_DIR}/tests)
endif()
if(NOT EDGE_BOARD)
  return()
endif()
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)
find_package(Threads REQUIRED)
find_library(RGA rga REQUIRED)
find_library(MPP rockchip_mpp REQUIRED)
set(RKNN_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/third_party/rknn-2.5" CACHE PATH "RKNN headers and runtime")
set(ZLM "${CMAKE_SOURCE_DIR}/third_party/reference/3rdparty/zlmediakit" CACHE PATH "ZLMediaKit C API")
foreach(file "${RKNN_RUNTIME_DIR}/rknn_api.h" "${RKNN_RUNTIME_DIR}/librknnrt.so" "${ZLM}/include/mk_mediakit.h" "${ZLM}/aarch64/libmk_api.so")
  if(NOT EXISTS "${file}")
    message(FATAL_ERROR "Missing ${file}. See docs/setup.md")
  endif()
endforeach()
add_custom_target(build_identity
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/stamp.py ${CMAKE_BINARY_DIR}
  BYPRODUCTS ${CMAKE_BINARY_DIR}/version.h VERBATIM)
add_executable(edge_guard src/main.cpp src/capture/camera.cpp src/capture/replay.cpp
  src/media/avc.cpp src/ai/detector.cpp src/alerts/region_alarm_io.cpp)
add_dependencies(edge_guard build_identity)
target_include_directories(edge_guard PRIVATE src/capture src/ai src/media src/alerts
  ${CMAKE_BINARY_DIR} ${OpenCV_INCLUDE_DIRS} ${RKNN_RUNTIME_DIR} ${ZLM}/include
  /usr/include/rga /usr/include/libdrm /usr/include/rockchip)
target_compile_options(edge_guard PRIVATE -Wall -Wextra)
target_link_libraries(edge_guard PRIVATE ${OpenCV_LIBS} ${RKNN_RUNTIME_DIR}/librknnrt.so
  ${RGA} ${MPP} Threads::Threads ${ZLM}/aarch64/libmk_api.so)
add_custom_command(TARGET edge_guard POST_BUILD
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/archive-build.py $<TARGET_FILE:edge_guard>
  VERBATIM)
