#!/usr/bin/env bash
# Package an Android release for one ABI from existing build trees.
# Produces release/ppocrv6-ocr-android-<abi>-v<version>.tar.gz (+ .sha256).
#
# Usage: scripts/package_android.sh <abi> <version> [out_dir]
# Env:
#   ANDROID_NDK_ROOT            NDK r26+                    default /opt/android-ndk
#   ORT_ANDROID_DIR             ORT stage dir for the ABI   default /opt/ort-android/<abi>
#   ANDROID_BUILD_DIR           static + CLI build          default build-android-<abi>
#   ANDROID_SHARED_BUILD_DIR    shared build                default build-android-<abi>-shared
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ABI="${1:?usage: package_android.sh <abi> <version> [out_dir]}"
VERSION="${2:?usage: package_android.sh <abi> <version> [out_dir]}"
VERSION="${VERSION#v}"
OUT_DIR="${3:-$ROOT/release}"
BUILD="${ANDROID_BUILD_DIR:-$ROOT/build-android-${ABI}}"
SHARED_BUILD="${ANDROID_SHARED_BUILD_DIR:-$ROOT/build-android-${ABI}-shared}"
NDK="${ANDROID_NDK_ROOT:-/opt/android-ndk}"
ORT_ANDROID_DIR="${ORT_ANDROID_DIR:-/opt/ort-android/${ABI}}"

HOST_TAG="linux-x86_64"
if [[ "$(uname -s)" == "Darwin" ]]; then
  HOST_TAG="darwin-x86_64"
fi
TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin"
STRIP="$TOOLCHAIN/llvm-strip"
READELF="$TOOLCHAIN/llvm-readelf"

case "$ABI" in
  arm64-v8a)   TRIPLE="aarch64-linux-android" ;;
  armeabi-v7a) TRIPLE="arm-linux-androideabi" ;;
  x86_64)      TRIPLE="x86_64-linux-android" ;;
  x86)         TRIPLE="i686-linux-android" ;;
  *) echo "unsupported ABI: $ABI" >&2; exit 1 ;;
esac
LIBCXX="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/sysroot/usr/lib/$TRIPLE/libc++_shared.so"

for f in "$BUILD/ppocrv6_ocr" "$BUILD/libppocrv6_ocr.a" \
         "$SHARED_BUILD/libppocrv6_ocr.so" "$ORT_ANDROID_DIR/lib/libonnxruntime.so" "$LIBCXX"; do
  [[ -f "$f" ]] || { echo "missing build artifact: $f" >&2; exit 1; }
done

NAME="ppocrv6-ocr-android-${ABI}-v${VERSION}"
STAGE="$OUT_DIR/$NAME"
rm -rf "$STAGE"
mkdir -p "$STAGE"/{bin,lib,include/ppocrv6,models,tests}

cp "$BUILD/ppocrv6_ocr" "$STAGE/bin/"
cp "$BUILD/libppocrv6_ocr.a" "$STAGE/lib/"
cp "$SHARED_BUILD/libppocrv6_ocr.so" "$STAGE/lib/"
cp "$ORT_ANDROID_DIR/lib/libonnxruntime.so" "$STAGE/lib/libonnxruntime.so"
cp "$LIBCXX" "$STAGE/lib/libc++_shared.so"
cp "$ROOT/include/ppocrv6/ocr.h" "$STAGE/include/ppocrv6/"
cp "$ROOT/models/PP-OCRv6_det_small.onnx" "$ROOT/models/PP-OCRv6_rec_small.onnx" \
   "$ROOT/models/ppocrv6_dict.txt" "$ROOT/models/MODEL_SOURCES.md" "$STAGE/models/"
cp "$ROOT/tests/sample_zh.png" "$STAGE/tests/"
cp "$ROOT/LICENSE" "$ROOT/README.md" "$STAGE/"

if [[ -x "$STRIP" ]]; then
  "$STRIP" --strip-unneeded "$STAGE/bin/ppocrv6_ocr"
  "$STRIP" --strip-unneeded "$STAGE/lib/libppocrv6_ocr.so"
fi

# Sanity checks on the staged binaries: correct ELF machine, 16 KB page
# alignment for the executable and shared library.
if [[ -x "$READELF" ]]; then
  case "$ABI" in
    arm64-v8a)   EXPECT="AArch64" ;;
    armeabi-v7a) EXPECT="ARM" ;;
    x86_64)      EXPECT="Advanced Micro Devices X86-64" ;;
    x86)         EXPECT="Intel 80386" ;;
  esac
  HEADER="$("$READELF" -h "$STAGE/bin/ppocrv6_ocr")"
  if [[ "$HEADER" != *"$EXPECT"* ]]; then
    echo "unexpected ELF machine in $STAGE/bin/ppocrv6_ocr (expected $EXPECT)" >&2
    exit 1
  fi
  for bin in "$STAGE/bin/ppocrv6_ocr" "$STAGE/lib/libppocrv6_ocr.so"; do
    LOADS="$("$READELF" -l "$bin")"
    if ! awk '/LOAD/ { if ($NF != "0x4000") bad=1 } END { exit bad }' <<< "$LOADS"; then
      echo "warning: $bin is not 16 KB page aligned" >&2
    fi
  done
fi

tar -C "$OUT_DIR" -czf "$OUT_DIR/$NAME.tar.gz" "$NAME"
( cd "$OUT_DIR" && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256" )
echo "packaged: $OUT_DIR/$NAME.tar.gz"
cat "$OUT_DIR/$NAME.tar.gz.sha256"
