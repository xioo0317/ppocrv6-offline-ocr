#!/usr/bin/env bash
# Download the PP-OCRv6 small DET / REC ONNX weights and the character dictionary.
# Sources are the official RapidOCR model registry (v3.10.0), see
#   rapidocr/default_models.yaml  (model_dir + SHA256)
# Files are verified against the SHA-256 recorded there.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-$ROOT/models}"
mkdir -p "$DEST"

BASE="https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0"

DET_URL="$BASE/onnx/PP-OCRv6/det/PP-OCRv6_det_small.onnx"
REC_URL="$BASE/onnx/PP-OCRv6/rec/PP-OCRv6_rec_small.onnx"
DICT_URL="$BASE/paddle/PP-OCRv6/rec/PP-OCRv6_rec_small/ppocrv6_dict.txt"

DET_SHA="090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f"
REC_SHA="6f327246b50388f3c176ae304bd95767ea6dc0c9ae92153ef8cbe210b3c14884"

fetch() {  # fetch <url> <dest>
  echo ">> downloading $2"
  curl -L --fail --retry 3 -o "$2.part" "$1"
  mv "$2.part" "$2"
}

if [[ ! -f "$DEST/PP-OCRv6_det_small.onnx" ]]; then
  fetch "$DET_URL" "$DEST/PP-OCRv6_det_small.onnx"
fi
if [[ ! -f "$DEST/PP-OCRv6_rec_small.onnx" ]]; then
  fetch "$REC_URL" "$DEST/PP-OCRv6_rec_small.onnx"
fi
if [[ ! -f "$DEST/ppocrv6_dict.txt" ]]; then
  fetch "$DICT_URL" "$DEST/ppocrv6_dict.txt"
fi

check_sha() {  # check_sha <file> <expected>
  local actual
  actual="$(sha256sum "$1" | awk '{print $1}')"
  if [[ "$actual" != "$2" ]]; then
    echo "!! SHA-256 mismatch for $1" >&2
    echo "   expected $2" >&2
    echo "   actual   $actual" >&2
    exit 1
  fi
  echo "ok $1 ($actual)"
}

check_sha "$DEST/PP-OCRv6_det_small.onnx" "$DET_SHA"
check_sha "$DEST/PP-OCRv6_rec_small.onnx" "$REC_SHA"
echo "dictionary lines: $(wc -l < "$DEST/ppocrv6_dict.txt")"
echo "done -> $DEST"
