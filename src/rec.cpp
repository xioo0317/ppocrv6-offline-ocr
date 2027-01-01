#include "rec.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <numeric>
#include <stdexcept>

#include <opencv2/imgproc.hpp>

#include "ort_util.h"

namespace ppocrv6 {
namespace {

std::vector<std::string> parseCharacters(const char* data, size_t size) {
  std::vector<std::string> chars;
  chars.emplace_back("blank");  // CTC blank token at index 0
  std::string line;
  for (size_t i = 0; i < size; ++i) {
    const char c = data[i];
    if (c == '\n') {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      chars.push_back(line);
      line.clear();
    } else {
      line.push_back(c);
    }
  }
  if (!line.empty()) {
    if (line.back() == '\r') line.pop_back();
    chars.push_back(line);
  }
  chars.emplace_back(" ");  // trailing space token (use_space_char = true)
  return chars;
}

std::vector<std::string> loadCharacters(const std::string& dict_path) {
  std::ifstream file(dict_path, std::ios::binary);
  if (!file) {
    throw std::runtime_error("cannot open character dictionary: " + dict_path);
  }
  const std::string data((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
  return parseCharacters(data.data(), data.size());
}

}  // namespace

Recognizer::Recognizer(const std::string& model_path, const std::string& dict_path,
                       const OcrOptions& options)
    : options_(options),
      characters_(loadCharacters(dict_path)),
      env_(ORT_LOGGING_LEVEL_WARNING, "ppocrv6_rec"),
      session_(env_, model_path.c_str(), makeSessionOptions(options.intra_op_threads)) {
  readTensorNames(session_, input_name_, output_name_);
  input_names_[0] = input_name_.c_str();
  output_names_[0] = output_name_.c_str();
}

Recognizer::Recognizer(const unsigned char* model_data, std::size_t model_size,
                       const char* dict_data, std::size_t dict_size, const OcrOptions& options)
    : options_(options),
      characters_(parseCharacters(dict_data, dict_size)),
      env_(ORT_LOGGING_LEVEL_WARNING, "ppocrv6_rec"),
      session_(env_, model_data, model_size, makeSessionOptions(options.intra_op_threads)) {
  readTensorNames(session_, input_name_, output_name_);
  input_names_[0] = input_name_.c_str();
  output_names_[0] = output_name_.c_str();
}

cv::Mat Recognizer::cropTextRegion(const cv::Mat& image,
                                   const std::array<cv::Point2f, 4>& quad) {
  const auto dist = [](const cv::Point2f& a, const cv::Point2f& b) {
    return std::hypot(a.x - b.x, a.y - b.y);
  };
  const int crop_w = static_cast<int>(std::max(dist(quad[0], quad[1]), dist(quad[2], quad[3])));
  const int crop_h = static_cast<int>(std::max(dist(quad[0], quad[3]), dist(quad[1], quad[2])));
  if (crop_w <= 0 || crop_h <= 0) return {};

  std::vector<cv::Point2f> src(quad.begin(), quad.end());
  const std::vector<cv::Point2f> dst = {{0.f, 0.f},
                                        {static_cast<float>(crop_w), 0.f},
                                        {static_cast<float>(crop_w), static_cast<float>(crop_h)},
                                        {0.f, static_cast<float>(crop_h)}};
  cv::Mat transform = cv::getPerspectiveTransform(src, dst);
  cv::Mat crop;
  cv::warpPerspective(image, crop, transform, cv::Size(crop_w, crop_h), cv::INTER_CUBIC,
                      cv::BORDER_REPLICATE);
  if (crop.rows * 1.0 / crop.cols >= 1.5) {
    cv::rotate(crop, crop, cv::ROTATE_90_COUNTERCLOCKWISE);
  }
  return crop;
}

cv::Mat Recognizer::resizeNorm(const cv::Mat& crop, int target_width) const {
  const int img_h = options_.rec_img_height;
  const double ratio = crop.cols / static_cast<double>(crop.rows);
  int resized_w = static_cast<int>(std::ceil(img_h * ratio));
  if (resized_w > target_width) resized_w = target_width;
  if (resized_w < 1) resized_w = 1;

  cv::Mat resized;
  cv::resize(crop, resized, cv::Size(resized_w, img_h), 0, 0, cv::INTER_LINEAR);

  cv::Mat normalized;
  resized.convertTo(normalized, CV_32FC3, 1.0 / 127.5, -1.0);  // (x/255 - 0.5) / 0.5

  cv::Mat canvas = cv::Mat::zeros(img_h, target_width, CV_32FC3);
  normalized.copyTo(canvas(cv::Rect(0, 0, resized_w, img_h)));
  return canvas;
}

std::vector<RecResult> Recognizer::recognize(const std::vector<cv::Mat>& crops) {
  const int num = static_cast<int>(crops.size());
  std::vector<RecResult> results(num);
  if (num == 0) return results;

  // Sort by aspect ratio so similar crops are batched together (PaddleOCR trick).
  std::vector<int> order(num);
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
    return crops[a].cols / static_cast<double>(crops[a].rows) <
           crops[b].cols / static_cast<double>(crops[b].rows);
  });

  const int img_h = options_.rec_img_height;
  const int batch_num = std::max(1, options_.rec_batch_num);
  const double base_ratio = static_cast<double>(options_.rec_img_width) / img_h;

  for (int begin = 0; begin < num; begin += batch_num) {
    const int end = std::min(num, begin + batch_num);
    const int batch_size = end - begin;

    double max_wh_ratio = base_ratio;
    for (int i = begin; i < end; ++i) {
      const cv::Mat& crop = crops[order[i]];
      const double wh_ratio = crop.cols / static_cast<double>(crop.rows);
      max_wh_ratio = std::max(max_wh_ratio, wh_ratio);
    }
    const int target_w = static_cast<int>(img_h * max_wh_ratio);

    // Build the NCHW batch.
    const size_t plane = static_cast<size_t>(img_h) * target_w;
    std::vector<float> batch(static_cast<size_t>(batch_size) * 3 * plane, 0.f);
    for (int i = 0; i < batch_size; ++i) {
      const cv::Mat canvas = resizeNorm(crops[order[begin + i]], target_w);
      float* dst = batch.data() + static_cast<size_t>(i) * 3 * plane;
      for (int y = 0; y < img_h; ++y) {
        const cv::Vec3f* row = canvas.ptr<cv::Vec3f>(y);
        for (int x = 0; x < target_w; ++x) {
          const size_t offset = static_cast<size_t>(y) * target_w + x;
          dst[offset] = row[x][0];
          dst[plane + offset] = row[x][1];
          dst[2 * plane + offset] = row[x][2];
        }
      }
    }

    const std::array<int64_t, 4> input_shape{batch_size, 3, img_h, target_w};
    Ort::MemoryInfo memory_info =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
        memory_info, batch.data(), batch.size(), input_shape.data(), input_shape.size());
    std::vector<Ort::Value> outputs =
        session_.Run(Ort::RunOptions{nullptr}, input_names_, &input_tensor, 1, output_names_, 1);

    const std::vector<int64_t> out_shape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
    if (out_shape.size() != 3) {
      throw std::runtime_error("unexpected REC output shape");
    }
    const int steps = static_cast<int>(out_shape[1]);
    const int vocab = static_cast<int>(out_shape[2]);
    if (vocab != static_cast<int>(characters_.size())) {
      throw std::runtime_error("character dictionary size (" +
                               std::to_string(characters_.size()) +
                               ") does not match model vocabulary (" + std::to_string(vocab) + ")");
    }
    const float* probs = outputs[0].GetTensorData<float>();
    for (int i = 0; i < batch_size; ++i) {
      const auto [text, score] = decode(probs + static_cast<size_t>(i) * steps * vocab, steps, vocab);
      results[order[begin + i]] = RecResult{text, score};
    }
  }
  return results;
}

std::pair<std::string, float> Recognizer::decode(const float* probs, int steps, int vocab) const {
  std::string text;
  double confidence_sum = 0.0;
  int confidence_count = 0;
  int prev_index = -1;
  for (int t = 0; t < steps; ++t) {
    const float* row = probs + static_cast<size_t>(t) * vocab;
    int best_index = 0;
    float best_prob = row[0];
    for (int v = 1; v < vocab; ++v) {
      if (row[v] > best_prob) {
        best_prob = row[v];
        best_index = v;
      }
    }
    if (best_index != 0 && best_index != prev_index) {  // skip blank and repeats
      text += characters_[best_index];
      const double rounded = std::nearbyint(static_cast<double>(best_prob) * 1e5) / 1e5;
      confidence_sum += rounded;
      ++confidence_count;
    }
    prev_index = best_index;
  }
  float score = 0.f;
  if (confidence_count > 0) {
    const double mean = confidence_sum / confidence_count;
    score = static_cast<float>(std::nearbyint(mean * 1e5) / 1e5);
  }
  return {text, score};
}

}  // namespace ppocrv6
