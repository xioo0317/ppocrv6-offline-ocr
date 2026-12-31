#!/usr/bin/env bash
# Cross-compile the offline OCR toolkit for Android (CLI + static/shared library).
#
# Requirements:
#   ANDROID_NDK_ROOT      NDK r26+                         (default /opt/android-ndk)
#   OPENCV_ANDROID_DIR    OpenCV install prefix for ABI    (default /opt/opencv-android-<abi>)
#                         -> scripts/build_opencv_android.sh
#   ORT_ANDROID_DIR       ORT Android stage dir for ABI    (default /opt/ort-android/<abi>)
#                         -> scripts/fetch_ort_android.sh
#
# Usage: scripts/build_android.sh [abi] [extra cmake args...]
# Example: scripts/build_android.sh arm64-v8a
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ABI="${1:-arm64-v8a}"
shift || true
BUILD_DIR="$ROOT/build-android-${ABI}"
NDK="${ANDROID_NDK_ROOT:-/opt/android-ndk}"
OPENCV_ANDROID_DIR="${OPENCV_ANDROID_DIR:-/opt/opencv-android-${ABI}}"
ORT_ANDROID_DIR="${ORT_ANDROID_DIR:-/opt/ort-android/${ABI}}"

# PPOCRV6_ANDROID_SHARED=1 builds libppocrv6_ocr.so (OpenCV linked in) into
# build-android-<abi>-shared instead of the default static library + CLI.
if [[ "${PPOCRV6_ANDROID_SHARED:-0}" == "1" ]]; then
  BUILD_DIR="$ROOT/build-android-${ABI}-shared"
  set -- -DPPOCRV6_BUILD_SHARED=ON -DPPOCRV6_BUILD_CLI=OFF -DPPOCRV6_BUILD_TESTS=OFF "$@"
fi

[[ -f "$OPENCV_ANDROID_DIR/sdk/native/jni/OpenCVConfig.cmake" ]] || {
  echo "OpenCV for Android not found in $OPENCV_ANDROID_DIR (run scripts/build_opencv_android.sh $ABI)" >&2
  exit 1
}
[[ -f "$ORT_ANDROID_DIR/lib/libonnxruntime.so" ]] || {
  echo "ONNX Runtime for Android not found in $ORT_ANDROID_DIR (run scripts/fetch_ort_android.sh $ABI)" >&2
  exit 1
}

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM="${ANDROID_PLATFORM:-android-24}" \
  -DANDROID_STL=c++_shared \
  -DCMAKE_BUILD_TYPE=Release \
  -DOpenCV_DIR="$OPENCV_ANDROID_DIR/sdk/native/jni" \
  -DONNXRUNTIME_ROOT="$ORT_ANDROID_DIR" \
  -DPPOCRV6_BUILD_CLI=ON -DPPOCRV6_BUILD_TESTS=OFF \
  -DCMAKE_EXE_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" \
  "$@"
cmake --build "$BUILD_DIR" -j"$(nproc)"
echo "built -> $BUILD_DIR"
