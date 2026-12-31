// Internal types shared by det.cpp / rec.cpp / ocr.cpp.
#pragma once

#include <array>
#include <string>

#include <opencv2/core.hpp>

namespace ppocrv6 {

/// Text region produced by the detector: 4 points ordered TL, TR, BR, BL.
struct DetBox {
  std::array<cv::Point2f, 4> pts;
  float score = 0.f;
};

/// Result of the recognizer for one crop.
struct RecResult {
  std::string text;
  float score = 0.f;
};

}  // namespace ppocrv6
