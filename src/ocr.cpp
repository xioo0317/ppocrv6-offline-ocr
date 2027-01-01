#include "ppocrv6/ocr.h"

#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <opencv2/imgproc.hpp>

#include "det.h"
#include "rec.h"

namespace ppocrv6 {
namespace {

void ensureFileExists(const std::string& path, const char* what) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    throw std::runtime_error(std::string(what) + " not found: " + path);
  }
  std::fclose(file);
}

std::string jsonEscape(const std::string& input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (unsigned char c : input) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

}  // namespace

struct OcrEngine::Impl {
  OcrOptions options;
  std::unique_ptr<Detector> detector;
  std::unique_ptr<Recognizer> recognizer;
};

OcrEngine::OcrEngine(const OcrOptions& options) : impl_(std::make_unique<Impl>()) {
  impl_->options = options;
  if (options.det_model_data != nullptr) {
    impl_->detector =
        std::make_unique<Detector>(options.det_model_data, options.det_model_size, options);
  } else {
    ensureFileExists(options.det_model_path, "detection model");
    impl_->detector = std::make_unique<Detector>(options.det_model_path, options);
  }
  if (options.rec_model_data != nullptr && options.dict_data != nullptr) {
    impl_->recognizer = std::make_unique<Recognizer>(
        options.rec_model_data, options.rec_model_size, options.dict_data, options.dict_size,
        options);
  } else {
    ensureFileExists(options.rec_model_path, "recognition model");
    ensureFileExists(options.dict_path, "character dictionary");
    impl_->recognizer =
        std::make_unique<Recognizer>(options.rec_model_path, options.dict_path, options);
  }
}

OcrEngine::~OcrEngine() = default;
OcrEngine::OcrEngine(OcrEngine&&) noexcept = default;
OcrEngine& OcrEngine::operator=(OcrEngine&&) noexcept = default;

std::vector<OcrItem> OcrEngine::run(const cv::Mat& bgr_image) {
  if (bgr_image.empty()) {
    throw std::runtime_error("input image is empty");
  }

  cv::Mat image = bgr_image;
  if (image.channels() == 4) {
    cv::cvtColor(image, image, cv::COLOR_BGRA2BGR);
  } else if (image.channels() == 1) {
    cv::cvtColor(image, image, cv::COLOR_GRAY2BGR);
  } else if (image.channels() != 3) {
    throw std::runtime_error("unsupported channel count");
  }

  // 1) DET: locate text regions.
  const std::vector<DetBox> boxes = impl_->detector->detect(image);
  if (boxes.empty()) return {};

  // 2) Crop each quad (perspective transform, portrait crops rotated).
  std::vector<cv::Mat> crops;
  crops.reserve(boxes.size());
  for (const DetBox& box : boxes) {
    crops.push_back(Recognizer::cropTextRegion(image, box.pts));
  }

  // 3) REC: recognize every crop in aspect-ratio sorted batches.
  const std::vector<RecResult> recognized = impl_->recognizer->recognize(crops);

  // 4) Merge: keep boxes with a text result above the confidence threshold.
  std::vector<OcrItem> items;
  items.reserve(boxes.size());
  for (size_t i = 0; i < boxes.size(); ++i) {
    const RecResult& rec = recognized[i];
    if (rec.text.empty()) continue;
    if (rec.score < static_cast<float>(impl_->options.text_score)) continue;

    OcrItem item;
    item.text = rec.text;
    item.score = rec.score;
    for (size_t j = 0; j < 4; ++j) {
      item.box[j] = cv::Point2i(static_cast<int>(std::lround(boxes[i].pts[j].x)),
                                static_cast<int>(std::lround(boxes[i].pts[j].y)));
    }
    items.push_back(std::move(item));
  }
  return items;
}

std::string OcrEngine::toJson(const std::vector<OcrItem>& items, bool pretty) {
  const char* nl = pretty ? "\n" : "";
  const char* indent = pretty ? "  " : "";
  std::ostringstream out;
  out.precision(5);
  out << "{" << nl << indent << "\"results\": [";
  if (!items.empty()) out << nl;
  for (size_t i = 0; i < items.size(); ++i) {
    const OcrItem& item = items[i];
    out << indent << indent << "{\"text\": \"" << jsonEscape(item.text) << "\", \"score\": "
        << std::fixed << item.score << ", \"box\": [";
    for (size_t j = 0; j < 4; ++j) {
      out << "[" << item.box[j].x << ", " << item.box[j].y << "]";
      if (j < 3) out << ", ";
    }
    out << "]}" << (i + 1 < items.size() ? "," : "") << nl;
  }
  out << (pretty ? "  " : "") << "]" << nl << "}" << nl;
  return out.str();
}

}  // namespace ppocrv6
