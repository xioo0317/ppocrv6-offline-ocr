#!/usr/bin/env bash
# Package a Linux release from an existing build tree.
# Produces release/ppocrv6-ocr-linux-<arch>-v<version>.tar.gz (+ .sha256).
#
# Usage: scripts/package_linux.sh <version> [out_dir]
#   version  e.g. 1.0.0 or v1.0.0
#   out_dir  default <repo>/release
# Env:
#   LINUX_BUILD_DIR         static build (libppocrv6_ocr.a + CLI)  default build-linux
#   LINUX_SHARED_BUILD_DIR  shared build (libppocrv6_ocr.so)       default build-linux-shared
#   ORT_LINUX_DIR           ONNX Runtime dir                        default /opt/ort
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${1:?usage: package_linux.sh <version> [out_dir]}"
VERSION="${VERSION#v}"
OUT_DIR="${2:-$ROOT/release}"
BUILD="${LINUX_BUILD_DIR:-$ROOT/build-linux}"
SHARED_BUILD="${LINUX_SHARED_BUILD_DIR:-$ROOT/build-linux-shared}"
ORT="${ORT_LINUX_DIR:-/opt/ort}"

ARCH="$(uname -m)"
case "$ARCH" in
  x86_64|amd64) ARCH="x86_64" ;;
  aarch64|arm64) ARCH="aarch64" ;;
  *) echo "unsupported architecture: $ARCH" >&2; exit 1 ;;
esac

for f in "$BUILD/ppocrv6_ocr" "$BUILD/libppocrv6_ocr.a" \
         "$SHARED_BUILD/libppocrv6_ocr.so" "$ORT/lib/libonnxruntime.so"; do
  [[ -f "$f" ]] || { echo "missing build artifact: $f" >&2; exit 1; }
done

NAME="ppocrv6-ocr-linux-${ARCH}-v${VERSION}"
STAGE="$OUT_DIR/$NAME"
rm -rf "$STAGE"
mkdir -p "$STAGE"/{bin,lib,include/ppocrv6,models,tests}

cp "$BUILD/ppocrv6_ocr" "$STAGE/bin/"
cp "$BUILD/libppocrv6_ocr.a" "$STAGE/lib/"
cp "$SHARED_BUILD/libppocrv6_ocr.so" "$STAGE/lib/"

# ONNX Runtime: ship the real file plus soname links (CLI NEEDs libonnxruntime.so.1).
ORT_REAL="$(readlink -f "$ORT/lib/libonnxruntime.so")"
cp "$ORT_REAL" "$STAGE/lib/$(basename "$ORT_REAL")"
ln -sf "$(basename "$ORT_REAL")" "$STAGE/lib/libonnxruntime.so.1"
ln -sf "$(basename "$ORT_REAL")" "$STAGE/lib/libonnxruntime.so"
if [[ -f "$ORT/lib/libonnxruntime_providers_shared.so" ]]; then
  cp "$ORT/lib/libonnxruntime_providers_shared.so" "$STAGE/lib/"
fi

cp "$ROOT/include/ppocrv6/ocr.h" "$STAGE/include/ppocrv6/"
cp "$ROOT/models/PP-OCRv6_det_small.onnx" "$ROOT/models/PP-OCRv6_rec_small.onnx" \
   "$ROOT/models/ppocrv6_dict.txt" "$ROOT/models/MODEL_SOURCES.md" "$STAGE/models/"
cp "$ROOT/tests/sample_zh.png" "$STAGE/tests/"
cp "$ROOT/LICENSE" "$ROOT/README.md" "$STAGE/"

if command -v patchelf >/dev/null 2>&1; then
  # Make the package relocatable: bin -> ../lib, shared lib -> its own dir.
  patchelf --set-rpath '$ORIGIN/../lib' "$STAGE/bin/ppocrv6_ocr"
  patchelf --set-rpath '$ORIGIN' "$STAGE/lib/libppocrv6_ocr.so"
  if [[ -f "$STAGE/lib/libonnxruntime_providers_shared.so" ]]; then
    patchelf --set-rpath '$ORIGIN' "$STAGE/lib/libonnxruntime_providers_shared.so"
  fi
else
  echo "warning: patchelf not found, keeping original RPATH (package may not relocate)" >&2
fi
strip --strip-unneeded "$STAGE/bin/ppocrv6_ocr" 2>/dev/null || true
strip --strip-unneeded "$STAGE/lib/libppocrv6_ocr.so" 2>/dev/null || true

tar -C "$OUT_DIR" -czf "$OUT_DIR/$NAME.tar.gz" "$NAME"
( cd "$OUT_DIR" && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256" )
echo "packaged: $OUT_DIR/$NAME.tar.gz"
cat "$OUT_DIR/$NAME.tar.gz.sha256"
