// Smoke / regression test for the offline OCR pipeline.
// Run from the repository root: ./build/ppocrv6_ocr_test
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

#include <opencv2/imgcodecs.hpp>

#include "ppocrv6/ocr.h"

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "  [FAIL] " << message << "\n";
    ++failures;
  }
}

bool contains(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

}  // namespace

int main() {
  ppocrv6::OcrOptions options;  // defaults: models/PP-OCRv6_*.onnx + models/ppocrv6_dict.txt
  std::cout << "1) loading models from default paths (models/)\n";
  ppocrv6::OcrEngine engine(options);

  const cv::Mat image = cv::imread("tests/sample_zh.png", cv::IMREAD_COLOR);
  if (image.empty()) {
    std::cerr << "cannot read tests/sample_zh.png (run from the repository root)\n";
    return 2;
  }

  std::cout << "2) running DET -> crop -> REC -> merge on tests/sample_zh.png\n";
  const std::vector<ppocrv6::OcrItem> items = engine.run(image);
  for (const auto& item : items) {
    std::cout << "   " << item.score << "  " << item.text << "\n";
  }

  check(items.size() == 19, "expected 19 text items, got " + std::to_string(items.size()));
  if (!items.empty()) {
    check(items.front().text == "离线OCR工具包·内部调用示例界面", "first line text mismatch");
    bool found_total = false;
    bool found_footer = false;
    for (const auto& item : items) {
      if (contains(item.text, "合计金额")) found_total = true;
      if (contains(item.text, "Confidential")) found_footer = true;
    }
    check(found_total, "missing the '合计金额' line");
    check(found_footer, "missing the footer line");
  }

  std::cout << "3) validating geometry and confidence of every item\n";
  for (const auto& item : items) {
    check(!item.text.empty(), "empty text item");
    check(item.score >= 0.5f && item.score <= 1.0f, "score out of range for: " + item.text);
    for (const auto& point : item.box) {
      check(point.x >= 0 && point.x <= image.cols, "box x out of image bounds");
      check(point.y >= 0 && point.y <= image.rows, "box y out of image bounds");
    }
  }

  std::cout << "4) running three times for steady-state latency\n";
  double best_ms = 1e9;
  for (int i = 0; i < 3; ++i) {
    const auto start = std::chrono::steady_clock::now();
    const auto result = engine.run(image);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    best_ms = std::min(best_ms, ms);
    check(result.size() == items.size(), "non-deterministic result count");
  }
  std::cout << "   best run: " << best_ms << " ms\n";

  std::cout << "5) blank image must return zero items\n";
  const cv::Mat blank(480, 640, CV_8UC3, cv::Scalar(255, 255, 255));
  check(engine.run(blank).empty(), "blank image produced text items");

  std::cout << "6) JSON serialization contains text, score and box\n";
  const std::string json = ppocrv6::OcrEngine::toJson(items, false);
  check(contains(json, "\"results\""), "JSON misses results key");
  check(contains(json, "\"score\""), "JSON misses score key");
  check(contains(json, "\"box\""), "JSON misses box key");

  if (failures == 0) {
    std::cout << "ALL CHECKS PASSED\n";
    return 0;
  }
  std::cerr << failures << " CHECK(S) FAILED\n";
  return 1;
}
