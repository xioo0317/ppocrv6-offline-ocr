// ppocrv6_ocr - offline OCR CLI
//   ppocrv6_ocr --input screenshot.png [--output result.json] [options]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

#include <opencv2/imgcodecs.hpp>

#include "ppocrv6/ocr.h"

namespace {

void printUsage(const char* prog) {
  std::cout
      << "Usage:\n  " << prog << " --input <image> [--output <result.json>] [options]\n\n"
      << "Options:\n"
      << "  --input, -i <path>        input screenshot (png/jpg/bmp/webp), required\n"
      << "  --output, -o <path>       write JSON to file; omit or '-' to print to stdout\n"
      << "  --det-model <path>        PP-OCRv6 det ONNX  (default: $PPOCRV6_MODEL_DIR or models/...)\n"
      << "  --rec-model <path>        PP-OCRv6 rec ONNX  (default: $PPOCRV6_MODEL_DIR or models/...)\n"
      << "  --dict <path>             character dictionary (default: $PPOCRV6_MODEL_DIR or models/...)\n"
      << "  --limit-side-len <int>    DET min side length (default 736)\n"
      << "  --det-thresh <float>      DET binarization threshold (default 0.3)\n"
      << "  --box-thresh <float>      DET box score threshold (default 0.5)\n"
      << "  --unclip-ratio <float>    DET polygon expansion ratio (default 1.6)\n"
      << "  --text-score <float>      drop results below this confidence (default 0.5)\n"
      << "  --batch-num <int>         REC batch size (default 6)\n"
      << "  --threads <int>           ONNX Runtime intra-op threads (default 0 = auto)\n"
      << "  --no-dilation             disable 2x2 dilation of the DET mask\n"
      << "  --pretty                  pretty-print JSON\n"
      << "  --help, -h                show this help\n\n"
      << "Environment:\n"
      << "  PPOCRV6_MODEL_DIR         directory holding the two .onnx files and the dict\n";
}

std::filesystem::path executableDir(const std::string& argv0) {
#if defined(__linux__) || defined(__ANDROID__)
  std::error_code ec;
  const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !self.empty()) return self.parent_path();
#endif
  return std::filesystem::absolute(argv0).parent_path();
}

std::string defaultModelPath(const char* file_name, const std::string& argv0) {
  const char* dir = std::getenv("PPOCRV6_MODEL_DIR");
  if (dir != nullptr && dir[0] != '\0') {
    return std::string(dir) + "/" + file_name;
  }
  // 1) models/ relative to the current working directory
  const std::string cwd_relative = std::string("models/") + file_name;
  if (std::filesystem::exists(cwd_relative)) return cwd_relative;
  // 2) models/ next to the executable, or one level above it for the release
  //    layout <root>/bin/ppocrv6_ocr + <root>/models/
  const std::filesystem::path exe_dir = executableDir(argv0);
  for (const auto& candidate :
       {exe_dir / "models" / file_name, exe_dir.parent_path() / "models" / file_name}) {
    std::error_code ec;
    if (std::filesystem::exists(candidate, ec)) return candidate.string();
  }
  return cwd_relative;
}

double parseDouble(const char* value, const char* name) {
  char* end = nullptr;
  const double result = std::strtod(value, &end);
  if (end == value || *end != '\0') {
    throw std::runtime_error(std::string("invalid value for ") + name + ": " + value);
  }
  return result;
}

int parseInt(const char* value, const char* name) {
  char* end = nullptr;
  const long result = std::strtol(value, &end, 10);
  if (end == value || *end != '\0') {
    throw std::runtime_error(std::string("invalid value for ") + name + ": " + value);
  }
  return static_cast<int>(result);
}

std::string jsonEscape(const std::string& input) {
  std::string out;
  out.reserve(input.size() + 4);
  for (unsigned char c : input) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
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

int main(int argc, char** argv) {
  std::string input_path;
  std::string output_path;
  bool pretty = false;
  ppocrv6::OcrOptions options;
  const std::string argv0 = (argc > 0 && argv[0] != nullptr) ? argv[0] : "ppocrv6_ocr";
  options.det_model_path = defaultModelPath("PP-OCRv6_det_small.onnx", argv0);
  options.rec_model_path = defaultModelPath("PP-OCRv6_rec_small.onnx", argv0);
  options.dict_path = defaultModelPath("ppocrv6_dict.txt", argv0);

  try {
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      const bool has_value = (i + 1 < argc);
      if (arg == "--help" || arg == "-h") {
        printUsage(argv[0]);
        return 0;
      } else if (arg == "--input" || arg == "-i") {
        if (!has_value) throw std::runtime_error("--input requires a value");
        input_path = argv[++i];
      } else if (arg == "--output" || arg == "-o") {
        if (!has_value) throw std::runtime_error("--output requires a value");
        output_path = argv[++i];
      } else if (arg == "--det-model") {
        if (!has_value) throw std::runtime_error("--det-model requires a value");
        options.det_model_path = argv[++i];
      } else if (arg == "--rec-model") {
        if (!has_value) throw std::runtime_error("--rec-model requires a value");
        options.rec_model_path = argv[++i];
      } else if (arg == "--dict") {
        if (!has_value) throw std::runtime_error("--dict requires a value");
        options.dict_path = argv[++i];
      } else if (arg == "--limit-side-len") {
        if (!has_value) throw std::runtime_error("--limit-side-len requires a value");
        options.det_limit_side_len = parseInt(argv[++i], "--limit-side-len");
      } else if (arg == "--det-thresh") {
        if (!has_value) throw std::runtime_error("--det-thresh requires a value");
        options.det_thresh = parseDouble(argv[++i], "--det-thresh");
      } else if (arg == "--box-thresh") {
        if (!has_value) throw std::runtime_error("--box-thresh requires a value");
        options.box_thresh = parseDouble(argv[++i], "--box-thresh");
      } else if (arg == "--unclip-ratio") {
        if (!has_value) throw std::runtime_error("--unclip-ratio requires a value");
        options.unclip_ratio = parseDouble(argv[++i], "--unclip-ratio");
      } else if (arg == "--text-score") {
        if (!has_value) throw std::runtime_error("--text-score requires a value");
        options.text_score = parseDouble(argv[++i], "--text-score");
      } else if (arg == "--batch-num") {
        if (!has_value) throw std::runtime_error("--batch-num requires a value");
        options.rec_batch_num = parseInt(argv[++i], "--batch-num");
      } else if (arg == "--threads") {
        if (!has_value) throw std::runtime_error("--threads requires a value");
        options.intra_op_threads = parseInt(argv[++i], "--threads");
      } else if (arg == "--no-dilation") {
        options.use_dilation = false;
      } else if (arg == "--pretty") {
        pretty = true;
      } else {
        throw std::runtime_error("unknown argument: " + arg);
      }
    }

    if (input_path.empty()) {
      printUsage(argv[0]);
      return 2;
    }

    const cv::Mat image = cv::imread(input_path, cv::IMREAD_COLOR);
    if (image.empty()) {
      throw std::runtime_error("cannot read image: " + input_path);
    }

    const auto start = std::chrono::steady_clock::now();
    ppocrv6::OcrEngine engine(options);
    const std::vector<ppocrv6::OcrItem> items = engine.run(image);
    const double elapse_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

    // Prepend image metadata into the JSON object produced by toJson().
    const std::string body = ppocrv6::OcrEngine::toJson(items, pretty);
    std::string json = "{\n  ";
    {
      std::ostringstream fields;
      fields.precision(1);
      fields << std::fixed;
      json += "\"image\": \"" + jsonEscape(input_path) + "\",\n  ";
      json += "\"width\": " + std::to_string(image.cols) + ",\n  ";
      json += "\"height\": " + std::to_string(image.rows) + ",\n  ";
      json += "\"elapse_ms\": " + [&] {
        std::ostringstream s;
        s.precision(1);
        s << std::fixed << elapse_ms;
        return s.str();
      }() + ",\n  ";
      json += "\"count\": " + std::to_string(items.size()) + ",\n  ";
    }
    const size_t body_start = body.find_first_not_of(" \n", body.find('{') + 1);
    json += body.substr(body_start);  // "\"results\": [...]\n}\n"

    if (output_path.empty() || output_path == "-") {
      std::cout << json;
    } else {
      std::ofstream file(output_path, std::ios::binary);
      if (!file) throw std::runtime_error("cannot write output: " + output_path);
      file << json;
      std::cerr << "[ppocrv6_ocr] " << items.size() << " text items, " << elapse_ms
                << " ms (including model load) -> " << output_path << "\n";
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "[ppocrv6_ocr] error: " << error.what() << "\n";
    return 1;
  }
}
