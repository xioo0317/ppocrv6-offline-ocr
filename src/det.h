// DBNet text detector (PP-OCRv6_small_det, ONNX Runtime).
#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include <onnxruntime_cxx_api.h>
#include <opencv2/core.hpp>

#include "ppocrv6/ocr.h"
#include "types.h"

namespace ppocrv6 {

class Detector {
 public:
  Detector(const std::string& model_path, const OcrOptions& options);
  Detector(const unsigned char* model_data, std::size_t model_size, const OcrOptions& options);

  /// Detects text regions. Returns quads in original image pixels, sorted in
  /// reading order (line by line, left to right).
  std::vector<DetBox> detect(const cv::Mat& bgr_image);

 private:
  std::vector<DetBox> postprocess(const float* pred, int pred_h, int pred_w,
                                  int dest_width, int dest_height) const;

  OcrOptions options_;
  Ort::Env env_;
  Ort::Session session_;
  std::string input_name_;
  std::string output_name_;
  const char* input_names_[1];
  const char* output_names_[1];
};

}  // namespace ppocrv6
