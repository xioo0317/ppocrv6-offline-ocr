cmake_minimum_required(VERSION 3.16)
project(ppocrv6_offline_ocr VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(PPOCRV6_BUILD_CLI "Build the ppocrv6_ocr command line tool" ON)
option(PPOCRV6_BUILD_TESTS "Build the CTest smoke test" ON)
option(PPOCRV6_BUILD_SHARED "Build libppocrv6_ocr as a shared library" OFF)
if(ANDROID)
  set(PPOCRV6_BUILD_TESTS OFF CACHE BOOL "CTest smoke test (not runnable on Android)" FORCE)
endif()

# ---------------------------------------------------------------------------
# OpenCV (image IO, resize, warpPerspective, contours, minAreaRect)
# ---------------------------------------------------------------------------
find_package(OpenCV 4 REQUIRED COMPONENTS core imgproc imgcodecs)

# ---------------------------------------------------------------------------
# ONNX Runtime C++ (headers + lib)
#   Pass -DONNXRUNTIME_ROOT=/path/to/onnxruntime or set the env var, or install
#   the official prebuilt archive to /opt/ort (see scripts/fetch_onnxruntime.sh).
# ---------------------------------------------------------------------------
if(NOT ONNXRUNTIME_ROOT)
  if(DEFINED ENV{ONNXRUNTIME_ROOT})
    set(ONNXRUNTIME_ROOT "$ENV{ONNXRUNTIME_ROOT}")
  elseif(EXISTS "/opt/ort/include/onnxruntime_cxx_api.h")
    set(ONNXRUNTIME_ROOT "/opt/ort")
  endif()
endif()

# NO_CMAKE_FIND_ROOT_PATH: the Android toolchain otherwise restricts the search
# to the NDK sysroot and ignores ONNXRUNTIME_ROOT.
find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime_cxx_api.h
  HINTS ${ONNXRUNTIME_ROOT} /usr/local /usr
  PATH_SUFFIXES include include/onnxruntime include/onnxruntime/core/session
  NO_CMAKE_FIND_ROOT_PATH)
find_library(ONNXRUNTIME_LIBRARY onnxruntime
  HINTS ${ONNXRUNTIME_ROOT} /usr/local /usr
  PATH_SUFFIXES lib lib64
  NO_CMAKE_FIND_ROOT_PATH)
if(NOT ONNXRUNTIME_INCLUDE_DIR OR NOT ONNXRUNTIME_LIBRARY)
  message(FATAL_ERROR
    "ONNX Runtime C++ was not found. Download the official archive and pass "
    "-DONNXRUNTIME_ROOT=<extracted dir> (or set env ONNXRUNTIME_ROOT). "
    "See scripts/fetch_onnxruntime.sh.")
endif()
message(STATUS "ONNX Runtime include: ${ONNXRUNTIME_INCLUDE_DIR}")
message(STATUS "ONNX Runtime library: ${ONNXRUNTIME_LIBRARY}")

add_library(onnxruntime::onnxruntime UNKNOWN IMPORTED)
set_target_properties(onnxruntime::onnxruntime PROPERTIES
  IMPORTED_LOCATION "${ONNXRUNTIME_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}")

# ---------------------------------------------------------------------------
# Core library: DET -> crop -> REC -> merge, fully offline.
# ---------------------------------------------------------------------------
set(PPOCRV6_LIB_TYPE STATIC)
if(PPOCRV6_BUILD_SHARED)
  set(PPOCRV6_LIB_TYPE SHARED)
endif()

add_library(ppocrv6_ocr ${PPOCRV6_LIB_TYPE}
  src/det.cpp
  src/rec.cpp
  src/ocr.cpp
)
add_library(ppocrv6::ocr ALIAS ppocrv6_ocr)

target_include_directories(ppocrv6_ocr
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE src)
target_link_libraries(ppocrv6_ocr
  PUBLIC ${OpenCV_LIBS}
  PUBLIC onnxruntime::onnxruntime)
target_compile_options(ppocrv6_ocr PRIVATE -Wall -Wextra)
if(PPOCRV6_BUILD_SHARED)
  target_compile_definitions(ppocrv6_ocr PRIVATE PPOCRV6_OCR_EXPORTS)
endif()
# Let the built binaries find libonnxruntime.so when ORT is not in the loader path.
get_filename_component(ORT_LIB_DIR "${ONNXRUNTIME_LIBRARY}" DIRECTORY)
# Override when packaging, e.g. -DPPOCRV6_BUILD_RPATH='$ORIGIN'
set(PPOCRV6_BUILD_RPATH "${ORT_LIB_DIR}" CACHE STRING "BUILD_RPATH used for built targets")
set_target_properties(ppocrv6_ocr PROPERTIES
  BUILD_RPATH "${PPOCRV6_BUILD_RPATH}"
  INSTALL_RPATH "$ORIGIN")
# NOTE: official ONNX Runtime releases ship libonnxruntime.so (shared).
# For a fully static internal package, build onnxruntime with
# --build_shared_lib OFF and point -DONNXRUNTIME_ROOT to that build.

# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
if(PPOCRV6_BUILD_CLI)
  add_executable(ppocrv6_ocr_cli src/main.cpp)
  set_target_properties(ppocrv6_ocr_cli PROPERTIES OUTPUT_NAME ppocrv6_ocr)
  target_link_libraries(ppocrv6_ocr_cli PRIVATE ppocrv6_ocr)
  set_target_properties(ppocrv6_ocr_cli PROPERTIES BUILD_RPATH "${PPOCRV6_BUILD_RPATH}")
endif()

# ---------------------------------------------------------------------------
# Test
# ---------------------------------------------------------------------------
if(PPOCRV6_BUILD_TESTS)
  enable_testing()
  add_executable(ppocrv6_ocr_test tests/test_ocr.cpp)
  target_link_libraries(ppocrv6_ocr_test PRIVATE ppocrv6_ocr)
  set_target_properties(ppocrv6_ocr_test PROPERTIES BUILD_RPATH "${PPOCRV6_BUILD_RPATH}")
  add_test(NAME ocr_sample COMMAND ppocrv6_ocr_test
           WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()

# ---------------------------------------------------------------------------
# Install rules
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS ppocrv6_ocr ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
                            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
                            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(PPOCRV6_BUILD_CLI)
  install(TARGETS ppocrv6_ocr_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
