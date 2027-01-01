#!/usr/bin/env bash
# Build a static ONNX Runtime (CPU only) for Android arm64-v8a, so it can be
# linked into the single-file `maia` executable (no libonnxruntime.so needed).
#
# On Android a static ORT build produces a set of component archives
# (libonnxruntime_session.a, libonnxruntime_providers.a, ...) plus third-party
# archives (onnx, protobuf, abseil, ...). They are all staged under
# <prefix>/lib and linked together by CMakeLists.txt.
#
# Usage: scripts/build_ort_android_static.sh [version] [ort-source-dir] [install-prefix]
set -euo pipefail

VERSION="${1:-1.32.0}"
SRC="${2:-/opt/onnxruntime-src}"
PREFIX="${3:-/opt/ort-static-android-arm64-v8a}"
NDK="${ANDROID_NDK_ROOT:-/opt/android-ndk}"

if [[ ! -f "$SRC/tools/ci_build/build.py" ]]; then
  rm -rf "$SRC"
  git clone --depth 1 --branch "v$VERSION" https://github.com/microsoft/onnxruntime.git "$SRC"
fi

mkdir -p /opt/android-sdk  # build.py insists on an SDK path; tests are skipped
BUILD_DIR="/opt/ort-build-android-${VERSION}"

# Notes on the flags:
#   --build_shared_lib is OFF by default -> static component archives
#   contrib ops MUST stay enabled: fp16_conv.cc references
#     GetFusedActivationAttr from contrib_ops/cpu/fused_activation.cc
#   unit tests must be turned off explicitly (--skip_tests only skips running)
#   graph optimizations (Conv+Activation -> FusedConv) also rely on contrib ops
EXTRA_DEFINES="onnxruntime_BUILD_UNIT_TESTS=OFF"
EXTRA_FLAGS=()
if [[ "$(id -u)" == "0" ]]; then
  EXTRA_FLAGS+=(--allow_running_as_root)
fi

python3 "$SRC/tools/ci_build/build.py" \
  --build_dir "$BUILD_DIR" \
  --android --android_abi arm64-v8a --android_api 24 \
  --android_ndk_path "$NDK" --android_sdk_path /opt/android-sdk \
  --config Release --skip_tests --parallel "${JOBS:-4}" \
  --cmake_generator Ninja --skip_submodule_sync "${EXTRA_FLAGS[@]}" \
  --disable_ml_ops --disable_generation_ops \
  --cmake_extra_defines "$EXTRA_DEFINES"

REL_DIR="$BUILD_DIR/Release"
if [[ ! -d "$REL_DIR" ]]; then
  echo "build output not found: $REL_DIR" >&2
  exit 1
fi

rm -rf "$PREFIX/lib" "$PREFIX/include"
mkdir -p "$PREFIX/lib" "$PREFIX/include"
(cd "$REL_DIR" && find . -name '*.a' | grep -vE 'test|unittest|gmock' | while read -r f; do
  cp "$f" "$PREFIX/lib/$(basename "$f")"
done)
# Public headers from the matching official release archive (same version).
if [[ -d /opt/ort/include ]]; then
  cp -r /opt/ort/include/. "$PREFIX/include/"
else
  cp -r "$SRC/include/." "$PREFIX/include/"
fi
echo "static ONNX Runtime $VERSION staged in $PREFIX/lib ($(ls "$PREFIX/lib" | wc -l) archives)"
