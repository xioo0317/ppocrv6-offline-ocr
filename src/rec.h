// CTC text recognizer (PP-OCRv6_small_rec, ONNX Runtime).
#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include <onnxruntime_cxx_api.h>
#include <opencv2/core.hpp>

#include "ppocrv6/ocr.h"
#include "types.h"

namespace ppocrv6 {

class Recognizer {
 public:
  Recognizer(const std::string& model_path, const std::string& dict_path,
             const OcrOptions& options);
  Recognizer(const unsigned char* model_data, std::size_t model_size,
             const char* dict_data, std::size_t dict_size, const OcrOptions& options);

  /// Recognizes a batch of cropped text line images (BGR).
  std::vector<RecResult> recognize(const std::vector<cv::Mat>& crops);

  /// Perspective-crops a quad (TL, TR, BR, BL) out of the image and rotates
  /// portrait crops by 90 degrees, exactly like PaddleOCR's
  /// get_rotate_crop_image. Returns an empty Mat when the quad is degenerate.
  static cv::Mat cropTextRegion(const cv::Mat& image,
                                const std::array<cv::Point2f, 4>& quad);

 private:
  cv::Mat resizeNorm(const cv::Mat& crop, int target_width) const;
  std::pair<std::string, float> decode(const float* probs, int steps, int vocab) const;

  OcrOptions options_;
  std::vector<std::string> characters_;  // index 0 = CTC blank, last = space
  Ort::Env env_;
  Ort::Session session_;
  std::string input_name_;
  std::string output_name_;
  const char* input_names_[1];
  const char* output_names_[1];
};

}  // namespace ppocrv6
