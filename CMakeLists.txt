cmake_minimum_required(VERSION 3.16)
project(ppocrv6_offline_ocr VERSION 1.5.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(PPOCRV6_BUILD_CLI "Build the ppocrv6_ocr command line tool" ON)
option(PPOCRV6_BUILD_TESTS "Build the CTest smoke test" ON)
option(PPOCRV6_BUILD_SHARED "Build libppocrv6_ocr as a shared library" OFF)
option(PPOCRV6_BUILD_OCR "Build the single-file ocr executable with embedded weights" OFF)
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
# A static ONNX Runtime build on Android produces a set of component archives
# (libonnxruntime_session.a, libonnxruntime_providers.a, ...) instead of a
# single libonnxruntime.a. Allow pointing at that directory explicitly.
set(ORT_STATIC_ARCHIVES "")
if(NOT ONNXRUNTIME_LIBRARY AND ONNXRUNTIME_INCLUDE_DIR)
  file(GLOB _ort_archives "${ONNXRUNTIME_ROOT}/lib/*.a")
  if(_ort_archives)
    set(ORT_STATIC_ARCHIVES ${_ort_archives})
  endif()
endif()
if(NOT ONNXRUNTIME_INCLUDE_DIR OR (NOT ONNXRUNTIME_LIBRARY AND NOT ORT_STATIC_ARCHIVES))
  message(FATAL_ERROR
    "ONNX Runtime C++ was not found. Download the official archive and pass "
    "-DONNXRUNTIME_ROOT=<extracted dir> (or set env ONNXRUNTIME_ROOT). "
    "See scripts/fetch_onnxruntime.sh.")
endif()
message(STATUS "ONNX Runtime include: ${ONNXRUNTIME_INCLUDE_DIR}")
if(ORT_STATIC_ARCHIVES)
  list(LENGTH ORT_STATIC_ARCHIVES _ort_archive_count)
  message(STATUS "ONNX Runtime static archives: ${_ort_archive_count} files in ${ONNXRUNTIME_ROOT}/lib")
else()
  message(STATUS "ONNX Runtime library: ${ONNXRUNTIME_LIBRARY}")
endif()

if(ORT_STATIC_ARCHIVES)
  add_library(onnxruntime::onnxruntime INTERFACE IMPORTED)
  set_target_properties(onnxruntime::onnxruntime PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}")
else()
  add_library(onnxruntime::onnxruntime UNKNOWN IMPORTED)
  set_target_properties(onnxruntime::onnxruntime PROPERTIES
    IMPORTED_LOCATION "${ONNXRUNTIME_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}")
endif()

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
# Single-file executable: ocr (static ORT + static OpenCV + embedded models)
# ---------------------------------------------------------------------------
if(PPOCRV6_BUILD_OCR)
  enable_language(ASM)
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/cmake/embedded_models.S.in
                 ${CMAKE_CURRENT_BINARY_DIR}/embedded_models.S @ONLY)
  add_executable(ocr
    src/ocr_main.cpp
    src/auto_click.cpp
    src/det.cpp
    src/rec.cpp
    src/ocr.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/embedded_models.S)
  target_include_directories(ocr PRIVATE include src ${ONNXRUNTIME_INCLUDE_DIR})
  target_link_libraries(ocr PRIVATE ${OpenCV_LIBS})
  target_compile_options(ocr PRIVATE -Wall -Wextra)
  # Link ONNX Runtime statically: every object must be kept so that its
  # kernel / execution-provider registration tables survive.
  if(ORT_STATIC_ARCHIVES)
    # ONNX Runtime component archives keep kernel registrations in static
    # initializers, so they are linked with --whole-archive. Third-party
    # archives (onnx, protobuf, abseil, ...) are resolved on demand inside a
    # link group to avoid pulling duplicate generated objects.
    set(ORT_CORE_ARCHIVES "")
    set(ORT_DEP_ARCHIVES "")
    foreach(_archive ${ORT_STATIC_ARCHIVES})
      get_filename_component(_name "${_archive}" NAME)
      if(_name MATCHES "^libonnxruntime_" OR _name STREQUAL "libmodel_package.a")
        list(APPEND ORT_CORE_ARCHIVES "${_archive}")
      else()
        list(APPEND ORT_DEP_ARCHIVES "${_archive}")
      endif()
    endforeach()
    target_link_options(ocr PRIVATE
      "-Wl,--whole-archive" ${ORT_CORE_ARCHIVES} "-Wl,--no-whole-archive"
      "-Wl,--start-group" ${ORT_DEP_ARCHIVES} "-Wl,--end-group")
  else()
    get_filename_component(ORT_LIB_NAME "${ONNXRUNTIME_LIBRARY}" NAME)
    if(ORT_LIB_NAME MATCHES "\.a$")
      target_link_options(ocr PRIVATE
        "-Wl,--whole-archive" "${ONNXRUNTIME_LIBRARY}" "-Wl,--no-whole-archive")
    else()
      target_link_libraries(ocr PRIVATE onnxruntime::onnxruntime)
    endif()
  endif()
  if(ANDROID)
    target_link_libraries(ocr PRIVATE log dl m)
    target_link_options(ocr PRIVATE "-Wl,-z,max-page-size=16384")
    set_target_properties(ocr PROPERTIES BUILD_RPATH "")
  endif()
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

  add_executable(ppocrv6_auto_click_test tests/test_auto_click.cpp src/auto_click.cpp)
  target_include_directories(ppocrv6_auto_click_test PRIVATE src)
  target_compile_options(ppocrv6_auto_click_test PRIVATE -Wall -Wextra)
  add_test(NAME auto_click COMMAND ppocrv6_auto_click_test)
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
