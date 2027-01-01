// Copyright 2026. Apache-2.0 license.
//
// Public API of the offline PP-OCRv6 OCR toolkit.
// Pipeline:  DET (PP-OCRv6_small_det) -> crop quad -> REC (PP-OCRv6_small_rec) -> merge
// No network access is ever performed; all model files are loaded from local paths.
#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#if defined(_WIN32) && defined(PPOCRV6_OCR_EXPORTS)
#define PPOCRV6_API __declspec(dllexport)
#else
#define PPOCRV6_API
#endif

namespace ppocrv6 {

/// Runtime configuration. Every path is configurable; nothing is downloaded.
struct OcrOptions {
  // Model files (ONNX) and character dictionary.
  std::string det_model_path = "models/PP-OCRv6_det_small.onnx";
  std::string rec_model_path = "models/PP-OCRv6_rec_small.onnx";
  std::string dict_path = "models/ppocrv6_dict.txt";

  // Optional in-memory resources (used by single-file builds with embedded
  // models). When non-null they take precedence over the matching paths.
  const unsigned char* det_model_data = nullptr;
  std::size_t det_model_size = 0;
  const unsigned char* rec_model_data = nullptr;
  std::size_t rec_model_size = 0;
  const char* dict_data = nullptr;
  std::size_t dict_size = 0;

  // DET pre/post processing (same defaults as PaddleOCR / RapidOCR for PP-OCRv6).
  int det_limit_side_len = 736;  // limit_type = "min"
  double det_thresh = 0.3;       // binarization threshold of the probability map
  double box_thresh = 0.5;       // minimum mean probability of a text box
  double unclip_ratio = 1.6;     // polygon expansion ratio (area * ratio / perimeter)
  int max_candidates = 1000;
  bool use_dilation = true;

  // REC pre/post processing.
  int rec_batch_num = 6;
  int rec_img_height = 48;
  int rec_img_width = 320;  // defines the minimum aspect ratio 320/48

  // Drop results whose recognition confidence is below this value.
  double text_score = 0.5;

  // ONNX Runtime threads; 0 = library default.
  int intra_op_threads = 0;
};

/// One recognized text line.
struct OcrItem {
  std::string text;                              ///< recognized UTF-8 text
  float score = 0.f;                             ///< recognition confidence (0..1)
  std::array<cv::Point2i, 4> box;                ///< quad: TL, TR, BR, BL in pixels
};

/// Thread-safe for concurrent run() calls is NOT guaranteed: create one engine
/// per thread, or serialize access.
class PPOCRV6_API OcrEngine {
 public:
  /// Builds the engine and loads both ONNX models + dictionary.
  /// Throws std::runtime_error when a file is missing or a model fails to load.
  explicit OcrEngine(const OcrOptions& options = OcrOptions{});
  ~OcrEngine();

  OcrEngine(OcrEngine&&) noexcept;
  OcrEngine& operator=(OcrEngine&&) noexcept;
  OcrEngine(const OcrEngine&) = delete;
  OcrEngine& operator=(const OcrEngine&) = delete;

  /// Runs the full pipeline on one BGR (or BGRA / gray) image.
  /// \return items in reading order (top-to-bottom, left-to-right).
  std::vector<OcrItem> run(const cv::Mat& bgr_image);

  /// Serializes results to JSON: {"results":[{"text","score","box":[[x,y]x4]}]}
  static std::string toJson(const std::vector<OcrItem>& items, bool pretty = false);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ppocrv6
