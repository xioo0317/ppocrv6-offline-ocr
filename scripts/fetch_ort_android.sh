#!/usr/bin/env bash
# Fetch ONNX Runtime for Android from the official Maven Central AAR and stage
# headers + libonnxruntime.so in a layout the CMake build understands.
# Usage: scripts/fetch_ort_android.sh [abi] [version] [dest_dir]
#   abi     arm64-v8a (default) | armeabi-v7a | x86_64 | x86
#   dest    default /opt/ort-android/<abi>   (contains include/ and lib/)
set -euo pipefail

ABI="${1:-arm64-v8a}"
VERSION="${2:-1.32.0}"
DEST="${3:-/opt/ort-android/${ABI}}"
AAR="https://repo1.maven.org/maven2/com/microsoft/onnxruntime/onnxruntime-android/${VERSION}/onnxruntime-android-${VERSION}.aar"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo ">> $AAR"
curl -L --fail -o "$TMP/ort.aar" "$AAR"
unzip -q "$TMP/ort.aar" -d "$TMP/aar"
mkdir -p "$DEST/include" "$DEST/lib"
cp "$TMP"/aar/headers/* "$DEST/include/"
cp "$TMP/aar/jni/${ABI}/libonnxruntime.so" "$DEST/lib/libonnxruntime.so"
ls -la "$DEST/lib"
echo "ONNX Runtime ${VERSION} for Android ${ABI} staged in $DEST"
