#!/usr/bin/env bash
# Build `maia`: a single self-contained arm64-v8a executable with ONNX Runtime,
# OpenCV, libc++, both PP-OCRv6 weights and the dictionary all linked/embedded.
#
# Requirements:
#   ANDROID_NDK_ROOT     Android NDK r26+ (default /opt/android-ndk)
#   OPENCV_ANDROID_DIR   OpenCV static build for the ABI (scripts/build_opencv_android.sh)
#   ORT_ANDROID_DIR      ONNX Runtime *static* build for the ABI (scripts/build_ort_android_static.sh)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ABI="${1:-arm64-v8a}"
BUILD_DIR="${2:-$ROOT/build-maia-android-${ABI}}"
NDK="${ANDROID_NDK_ROOT:-/opt/android-ndk}"
OPENCV_ANDROID_DIR="${OPENCV_ANDROID_DIR:-/opt/opencv-android-${ABI}}"
ORT_ANDROID_DIR="${ORT_ANDROID_DIR:-/opt/ort-static-android-${ABI}}"
API="${ANDROID_API:-24}"

if [[ ! -f "$OPENCV_ANDROID_DIR/sdk/native/jni/OpenCVConfig.cmake" ]]; then
  echo "OpenCV for Android not found at $OPENCV_ANDROID_DIR" >&2
  exit 1
fi
if [[ -z "$(ls "$ORT_ANDROID_DIR"/lib/*.a 2>/dev/null)" ]]; then
  echo "Static ONNX Runtime archives not found in $ORT_ANDROID_DIR/lib" >&2
  exit 1
fi

rm -rf "$BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" \
  -DANDROID_PLATFORM="android-$API" \
  -DANDROID_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release \
  -DOpenCV_DIR="$OPENCV_ANDROID_DIR/sdk/native/jni" \
  -DONNXRUNTIME_ROOT="$ORT_ANDROID_DIR" \
  -DPPOCRV6_BUILD_CLI=OFF \
  -DPPOCRV6_BUILD_TESTS=OFF \
  -DPPOCRV6_BUILD_SHARED=OFF \
  -DPPOCRV6_BUILD_MAIA=ON \
  -DCMAKE_EXE_LINKER_FLAGS="-Wl,-z,max-page-size=16384"
cmake --build "$BUILD_DIR" --target maia -j"${JOBS:-4}"

STRIP="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
[[ -x "$STRIP" ]] && "$STRIP" --strip-unneeded "$BUILD_DIR/maia"
ls -lh "$BUILD_DIR/maia"
file "$BUILD_DIR/maia" || true
