#!/usr/bin/env bash
# Build the toolkit for Linux against a static OpenCV (release packaging) or a
# system OpenCV. Defaults to the static OpenCV prefix built by
# scripts/build_opencv_linux.sh.
#
# Usage: scripts/build_linux.sh [build_dir] [extra cmake args...]
# Env:
#   OPENCV_LINUX_DIR   static OpenCV prefix (default /opt/opencv-linux-static)
#   ORT_LINUX_DIR      ONNX Runtime dir     (default /opt/ort)
#   PPOCRV6_LINUX_SHARED=1  build libppocrv6_ocr.so into build-linux-shared
#                           instead of the static library + CLI + tests
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-$ROOT/build-linux}"
shift || true
OPENCV_LINUX_DIR="${OPENCV_LINUX_DIR:-/opt/opencv-linux-static}"
ORT_LINUX_DIR="${ORT_LINUX_DIR:-/opt/ort}"

if [[ "${PPOCRV6_LINUX_SHARED:-0}" == "1" ]]; then
  BUILD_DIR="$ROOT/build-linux-shared"
  set -- -DPPOCRV6_BUILD_SHARED=ON -DPPOCRV6_BUILD_CLI=OFF -DPPOCRV6_BUILD_TESTS=OFF "$@"
fi

OPENCV_CMAKE_DIR=""
for candidate in \
  "$OPENCV_LINUX_DIR/lib/cmake/opencv4" \
  "$OPENCV_LINUX_DIR/lib64/cmake/opencv4" \
  "$OPENCV_LINUX_DIR/lib/x86_64-linux-gnu/cmake/opencv4" \
  "$OPENCV_LINUX_DIR/lib/aarch64-linux-gnu/cmake/opencv4"; do
  if [[ -f "$candidate/OpenCVConfig.cmake" ]]; then
    OPENCV_CMAKE_DIR="$candidate"
    break
  fi
done
if [[ -z "$OPENCV_CMAKE_DIR" ]]; then
  echo "OpenCV not found in $OPENCV_LINUX_DIR (run scripts/build_opencv_linux.sh first)" >&2
  exit 1
fi
[[ -f "$ORT_LINUX_DIR/include/onnxruntime_cxx_api.h" ]] || {
  echo "ONNX Runtime not found in $ORT_LINUX_DIR (run scripts/fetch_onnxruntime.sh)" >&2
  exit 1
}

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DOpenCV_DIR="$OPENCV_CMAKE_DIR" \
  -DONNXRUNTIME_ROOT="$ORT_LINUX_DIR" \
  "$@"
cmake --build "$BUILD_DIR" -j"$(nproc)"
echo "built -> $BUILD_DIR"
