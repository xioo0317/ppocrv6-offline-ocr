// maia - single-file offline OCR runner.
//
// Default behaviour (no arguments):
//   1. captures the current screen with `screencap -p`
//   2. runs the embedded PP-OCRv6 pipeline: DET -> crop -> REC -> merge
//   3. writes the JSON result (text, 4-point box, confidence) to
//      /sdcard/ocr_result.json
//
// Optional positional arguments (for debugging, no help text is printed):
//   maia [screenshot.png] [output.json]
//
// Everything (ONNX Runtime, OpenCV, the two ONNX weights and the dictionary)
// is linked into this single executable; no external files are required.
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include "ppocrv6/ocr.h"

extern "C" {
extern const unsigned char g_maia_det_onnx[];
extern const unsigned char g_maia_det_onnx_end[];
extern const unsigned char g_maia_rec_onnx[];
extern const unsigned char g_maia_rec_onnx_end[];
extern const unsigned char g_maia_dict_txt[];
extern const unsigned char g_maia_dict_txt_end[];
}

namespace {

constexpr const char* kDefaultOutput = "/sdcard/ocr_result.json";

std::vector<unsigned char> captureScreen() {
  const char* command = nullptr;
  if (::access("/system/bin/screencap", X_OK) == 0) {
    command = "/system/bin/screencap -p";
  } else if (::access("/vendor/bin/screencap", X_OK) == 0) {
    command = "/vendor/bin/screencap -p";
  } else {
    command = "screencap -p";
  }

  FILE* pipe = ::popen(command, "r");
  if (pipe == nullptr) {
    throw std::runtime_error("cannot start screencap");
  }
  std::vector<unsigned char> png;
  unsigned char buffer[65536];
  size_t got = 0;
  while ((got = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
    png.insert(png.end(), buffer, buffer + got);
  }
  const int status = ::pclose(pipe);
  if (status != 0) {
    throw std::runtime_error("screencap failed with status " + std::to_string(status));
  }
  if (png.empty()) {
    throw std::runtime_error("screencap produced no data");
  }
  return png;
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

std::string buildResultJson(const std::string& image_label, int width, int height,
                            double elapse_ms, const std::vector<ppocrv6::OcrItem>& items) {
  std::ostringstream out;
  out.precision(1);
  out << std::fixed;
  out << "{\n  \"image\": \"" << jsonEscape(image_label) << "\",\n  ";
  out << "\"width\": " << width << ",\n  ";
  out << "\"height\": " << height << ",\n  ";
  out << "\"elapse_ms\": " << elapse_ms << ",\n  ";
  out << "\"count\": " << items.size() << ",\n  ";
  // toJson() returns its own object; splice its "results" member in.
  const std::string body = ppocrv6::OcrEngine::toJson(items, true);
  const size_t pos = body.find("\"results\"");
  if (pos == std::string::npos) {
    throw std::runtime_error("unexpected JSON layout");
  }
  out << body.substr(pos);
  return out.str();
}

}  // namespace

int main(int argc, char** argv) {
  std::string input_path;
  std::string output_path = kDefaultOutput;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = (argv[i] != nullptr) ? argv[i] : "";
    if (arg.empty() || arg[0] == '-') continue;  // no help/usage output
    if (input_path.empty()) {
      input_path = arg;
    } else if (output_path == kDefaultOutput) {
      output_path = arg;
    }
  }

  try {
    std::vector<unsigned char> png;
    std::string image_label;
    if (input_path.empty()) {
      png = captureScreen();
      image_label = "screencap";
    } else {
      std::ifstream file(input_path, std::ios::binary);
      if (!file) throw std::runtime_error("cannot open image: " + input_path);
      png.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
      image_label = input_path;
    }

    const cv::Mat image = cv::imdecode(png, cv::IMREAD_COLOR);
    if (image.empty()) throw std::runtime_error("cannot decode screenshot");
    png.clear();
    png.shrink_to_fit();

    ppocrv6::OcrOptions options;
    options.det_model_data = g_maia_det_onnx;
    options.det_model_size = static_cast<size_t>(g_maia_det_onnx_end - g_maia_det_onnx);
    options.rec_model_data = g_maia_rec_onnx;
    options.rec_model_size = static_cast<size_t>(g_maia_rec_onnx_end - g_maia_rec_onnx);
    options.dict_data = reinterpret_cast<const char*>(g_maia_dict_txt);
    options.dict_size = static_cast<size_t>(g_maia_dict_txt_end - g_maia_dict_txt);

    const auto start = std::chrono::steady_clock::now();
    ppocrv6::OcrEngine engine(options);
    const std::vector<ppocrv6::OcrItem> items = engine.run(image);
    const double elapse_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count();

    const std::string json = buildResultJson(image_label, image.cols, image.rows, elapse_ms, items);
    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write result: " + output_path);
    out.write(json.data(), static_cast<std::streamsize>(json.size()));
    out.flush();
    if (!out.good()) throw std::runtime_error("cannot write result: " + output_path);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "maia: %s\n", error.what());
    return 1;
  }
}
