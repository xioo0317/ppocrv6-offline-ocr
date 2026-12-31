# Model files — sources, hashes and conversion notes

| File | Size | SHA-256 | Source |
| --- | --- | --- | --- |
| `PP-OCRv6_det_small.onnx` | 9.5 MB | `090f04abcd9d9a7498bc4ebf677e4cb9bdce1fe4197ddb7e529f1ef44e1ff94f` | `https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/det/PP-OCRv6_det_small.onnx` |
| `PP-OCRv6_rec_small.onnx` | 21 MB | `6f327246b50388f3c176ae304bd95767ea6dc0c9ae92153ef8cbe210b3c14884` | `https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv6/rec/PP-OCRv6_rec_small.onnx` |
| `ppocrv6_dict.txt` | 74 KB (18708 entries) | — | `https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/paddle/PP-OCRv6/rec/PP-OCRv6_rec_small/ppocrv6_dict.txt` |

The two hashes above are the `SHA256` values registered in RapidOCR's
`rapidocr/default_models.yaml` (v3.10.0) for the keys
`multi_PP-OCRv6_det_small` / `multi_PP-OCRv6_rec_small`; the files shipped in
`rapidocr==3.10.1` (wheel directory `rapidocr/models/`) are byte-identical.
`scripts/download_models.sh` downloads from these URLs and re-checks the hashes.

Model inputs / outputs:

| Model | Input | Output |
| --- | --- | --- |
| DET | `x`: float32 `[1, 3, H, W]` (H, W multiples of 32) | `fetch_name_0`: float32 `[1, 1, H, W]` probability map |
| REC | `x`: float32 `[N, 3, 48, W]` | `fetch_name_0`: float32 `[N, T, 18710]` (blank + 18708 dict chars + space) |

## Are official ONNX weights provided?

* **PaddleOCR / PaddlePaddle upstream** publishes PP-OCRv6 as Paddle inference
  models (`.pdmodel` / `.pdiparams` + `inference.yml`) on ModelScope, in the
  collection `PaddlePaddle/PP-OCRv6`. Upstream does **not** ship an `.onnx`
  file directly.
* **RapidOCR** converts those official weights to ONNX and publishes them in
  the `RapidAI/RapidOCR` ModelScope repo under `onnx/PP-OCRv6/...` (the exact
  URLs above). Those are the files used here; no link in this repo is invented.

## Manual conversion (only if you need to rebuild the ONNX yourself)

These steps require a Paddle environment and are **not** automated by this repo:

```bash
pip install "paddlex[ocr]==3.7.1"
paddlex --install paddle2onnx
pip install onnx==1.17.0

# downloads PP-OCRv6_small_det / PP-OCRv6_small_rec into ~/.paddlex/official_models
python - <<'PY'
from paddlex import create_model
for name in ("PP-OCRv6_small_det", "PP-OCRv6_small_rec"):
    create_model(model_name=name)
PY

paddlex --paddle2onnx --paddle_model_dir ~/.paddlex/official_models/PP-OCRv6_small_det \
        --onnx_model_dir models/PP-OCRv6_det_small
paddlex --paddle2onnx --paddle_model_dir ~/.paddlex/official_models/PP-OCRv6_small_rec \
        --onnx_model_dir models/PP-OCRv6_rec_small
```

After conversion, keep the dict file (`ppocrv6_dict.txt`) matching the REC model
and verify the ONNX input/output shapes listed above. The reported process is
documented by the RapidOCR team
(<https://rapidai.github.io/RapidOCRDocs/main/changelog/v3.9.0>).

## License of the weights

The PP-OCRv6 weights are distributed under Apache-2.0 (see
<https://rapidai.github.io/RapidOCRDocs/main/model_licenses/> and the PaddleOCR
repository). Redistributing them requires shipping a copy of the Apache-2.0
license (`LICENSE` in this repository).
