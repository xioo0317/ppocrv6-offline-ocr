#!/usr/bin/env bash
# Build a minimal static OpenCV (core, imgproc, imgcodecs) for Linux.
# Used by the release pipeline so the published Linux package only depends on
# libonnxruntime.so + the C++ runtime (no system OpenCV required).
#
# Usage: scripts/build_opencv_linux.sh [prefix] [opencv_src]
#   prefix install prefix, default /opt/opencv-linux-static
#   src    OpenCV 4.x source tree, default ${OPENCV_SRC_CACHE:-/opt}/opencv-4.10.0
#          (downloaded there if missing)
set -euo pipefail

PREFIX="${1:-/opt/opencv-linux-static}"
CACHE_DIR="${OPENCV_SRC_CACHE:-/opt}"
SRC="${2:-$CACHE_DIR/opencv-4.10.0}"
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

BUILD="$SRC/build_linux_static"
cmake -S "$SRC" -B "$BUILD" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_LIST=core,imgproc,imgcodecs \
  -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_EXAMPLES=OFF \
  -DBUILD_opencv_apps=OFF -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF \
  -DBUILD_ZLIB=ON -DBUILD_PNG=ON -DBUILD_JPEG=ON \
  -DBUILD_WEBP=ON -DWITH_TIFF=OFF -DBUILD_TIFF=OFF -DWITH_JASPER=OFF -DBUILD_JASPER=OFF \
  -DWITH_IPP=OFF -DWITH_ITT=OFF -DWITH_OPENEXR=OFF -DWITH_GDAL=OFF -DWITH_GDCM=OFF \
  -DWITH_FFMPEG=OFF -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_OPENCL=OFF -DWITH_TBB=OFF \
  -DWITH_EIGEN=OFF -DWITH_LAPACK=OFF -DWITH_PROTOBUF=OFF -DWITH_OPENJPEG=OFF \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
cmake --build "$BUILD" -j"$(nproc)"
cmake --install "$BUILD"
# OpenCVModules.cmake always declares the "ade" imported target (used by gapi),
# even when gapi is not part of BUILD_LIST. Provide an empty archive so that
# find_package(OpenCV) does not abort on the missing file.
THIRDPARTY_LIBS="$PREFIX/lib/opencv4/3rdparty"
if [[ ! -f "$THIRDPARTY_LIBS/libade.a" ]]; then
  mkdir -p "$THIRDPARTY_LIBS"
  ar rcs "$THIRDPARTY_LIBS/libade.a"
fi
echo "OpenCV for Linux (static) installed to $PREFIX"
