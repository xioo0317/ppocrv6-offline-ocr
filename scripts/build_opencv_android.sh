#!/usr/bin/env bash
# Build a minimal static OpenCV (core, imgproc, imgcodecs) for Android with the NDK.
# Usage: scripts/build_opencv_android.sh [abi] [prefix] [opencv_src]
#   abi    arm64-v8a (default) or armeabi-v7a
#   prefix install prefix, default /opt/opencv-android-<abi>
#   src    OpenCV 4.x source tree, default /opt/opencv-4.10.0 (downloaded if missing)
set -euo pipefail

ABI="${1:-arm64-v8a}"
PREFIX="${2:-/opt/opencv-android-${ABI}}"
CACHE_DIR="${OPENCV_SRC_CACHE:-/opt}"
SRC="${3:-$CACHE_DIR/opencv-4.10.0}"
NDK="${ANDROID_NDK_ROOT:-/opt/android-ndk}"
VERSION="4.10.0"

if [[ ! -f "$SRC/CMakeLists.txt" ]]; then
  mkdir -p "$CACHE_DIR"
  if [[ ! -f "$CACHE_DIR/opencv-${VERSION}.tar.gz" ]]; then
    echo ">> downloading OpenCV ${VERSION} source"
    curl -L --fail --retry 3 -o "$CACHE_DIR/opencv-${VERSION}.tar.gz" \
      "https://github.com/opencv/opencv/archive/refs/tags/${VERSION}.tar.gz"
  fi
  echo ">> extracting OpenCV ${VERSION} source"
  tar xzf "$CACHE_DIR/opencv-${VERSION}.tar.gz" -C "$CACHE_DIR"
  SRC="$CACHE_DIR/opencv-${VERSION}"
fi

BUILD="$SRC/build_android_${ABI}"
cmake -S "$SRC" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-24 -DANDROID_STL=c++_shared \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_LIST=core,imgproc,imgcodecs \
  -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_EXAMPLES=OFF \
  -DBUILD_ANDROID_EXAMPLES=OFF -DINSTALL_ANDROID_EXAMPLES=OFF -DBUILD_ANDROID_PROJECTS=OFF \
  -DBUILD_opencv_apps=OFF -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF \
  -DBUILD_ZLIB=ON -DBUILD_PNG=ON -DBUILD_JPEG=ON -DWITH_WEBP=ON -DBUILD_TIFF=OFF \
  -DWITH_IPP=OFF -DWITH_ITT=OFF -DWITH_OPENEXR=OFF -DWITH_GDAL=OFF -DWITH_GDCM=OFF \
  -DWITH_FFMPEG=OFF -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_OPENCL=OFF -DWITH_TBB=OFF \
  -DWITH_EIGEN=OFF -DWITH_LAPACK=OFF -DWITH_PROTOBUF=OFF \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build "$BUILD" -j"$(nproc)"
cmake --install "$BUILD"
# OpenCVModules.cmake always declares the "ade" imported target (used by gapi),
# even when gapi is not part of BUILD_LIST. Provide an empty archive so that
# find_package(OpenCV) does not abort on the missing file.
THIRDPARTY_LIBS="$PREFIX/sdk/native/3rdparty/libs/$ABI"
if [[ ! -f "$THIRDPARTY_LIBS/libade.a" ]]; then
  mkdir -p "$THIRDPARTY_LIBS"
  ar rcs "$THIRDPARTY_LIBS/libade.a"
fi
echo "OpenCV for Android ($ABI) installed to $PREFIX"
