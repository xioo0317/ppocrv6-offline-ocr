#!/usr/bin/env bash
# Fetch the official ONNX Runtime C++ prebuilt archive (headers + libonnxruntime.so).
# Usage: scripts/fetch_onnxruntime.sh [version] [dest_dir]
# Default: version 1.32.0 -> /opt/ort
set -euo pipefail

VERSION="${1:-1.32.0}"
DEST="${2:-/opt/ort}"

ARCH="$(uname -m)"
case "$ARCH" in
  x86_64|amd64) PKG="onnxruntime-linux-x64-${VERSION}.tgz" ;;
  aarch64|arm64) PKG="onnxruntime-linux-aarch64-${VERSION}.tgz" ;;
  *) echo "unsupported architecture: $ARCH" >&2; exit 1 ;;
esac

URL="https://github.com/microsoft/onnxruntime/releases/download/v${VERSION}/${PKG}"
mkdir -p "$DEST"
echo ">> $URL"
curl -L --fail --retry 3 -o "/tmp/${PKG}" "$URL"
tar xzf "/tmp/${PKG}" -C "$DEST" --strip-components=1
ls "$DEST/include/onnxruntime_cxx_api.h" "$DEST/lib/libonnxruntime.so" >/dev/null
echo "ONNX Runtime ${VERSION} extracted to $DEST"
