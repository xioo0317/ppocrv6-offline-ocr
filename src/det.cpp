#include "det.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <vector>

#include <opencv2/imgproc.hpp>

#include "ort_util.h"

namespace ppocrv6 {
namespace {

struct MiniBox {
  std::array<cv::Point2f, 4> pts;  // TL, TR, BR, BL
  float sside = 0.f;
};

// Mirrors DBPostProcess::get_mini_boxes:
//   minAreaRect -> boxPoints -> order the 4 vertices as TL, TR, BR, BL.
MiniBox getMiniBoxes(const std::vector<cv::Point2f>& contour) {
  cv::RotatedRect rect = cv::minAreaRect(contour);
  cv::Point2f raw[4];
  rect.points(raw);
  std::array<cv::Point2f, 4> points = {raw[0], raw[1], raw[2], raw[3]};
  std::stable_sort(points.begin(), points.end(),
                   [](const cv::Point2f& a, const cv::Point2f& b) { return a.x < b.x; });

  int i1, i4;
  if (points[1].y > points[0].y) {
    i1 = 0;
    i4 = 1;
  } else {
    i1 = 1;
    i4 = 0;
  }
  int i2, i3;
  if (points[3].y > points[2].y) {
    i2 = 2;
    i3 = 3;
  } else {
    i2 = 3;
    i3 = 2;
  }

  MiniBox box;
  box.pts = {points[i1], points[i2], points[i3], points[i4]};
  box.sside = std::min(rect.size.width, rect.size.height);
  return box;
}

// Mean probability inside the polygon (score_mode = "fast").
float boxScoreFast(const cv::Mat& prob, const std::array<cv::Point2f, 4>& box) {
  const int h = prob.rows;
  const int w = prob.cols;
  float min_x = box[0].x, max_x = box[0].x, min_y = box[0].y, max_y = box[0].y;
  for (int i = 1; i < 4; ++i) {
    min_x = std::min(min_x, box[i].x);
    max_x = std::max(max_x, box[i].x);
    min_y = std::min(min_y, box[i].y);
    max_y = std::max(max_y, box[i].y);
  }
  const int xmin = std::min(std::max(static_cast<int>(std::floor(min_x)), 0), w - 1);
  const int xmax = std::min(std::max(static_cast<int>(std::ceil(max_x)), 0), w - 1);
  const int ymin = std::min(std::max(static_cast<int>(std::floor(min_y)), 0), h - 1);
  const int ymax = std::min(std::max(static_cast<int>(std::ceil(max_y)), 0), h - 1);

  cv::Mat mask = cv::Mat::zeros(ymax - ymin + 1, xmax - xmin + 1, CV_8U);
  cv::Point poly[4];
  for (int i = 0; i < 4; ++i) {
    poly[i] = cv::Point(static_cast<int>(box[i].x - xmin), static_cast<int>(box[i].y - ymin));
  }
  const cv::Point* poly_ptr[1] = {poly};
  int npts[1] = {4};
  cv::fillPoly(mask, poly_ptr, npts, 1, cv::Scalar(1));

  cv::Mat roi = prob(cv::Rect(xmin, ymin, xmax - xmin + 1, ymax - ymin + 1));
  return static_cast<float>(cv::mean(roi, mask)[0]);
}

// Mirrors DBPostProcess::unclip followed by get_mini_boxes.
// The input is always the 4-point rotated rectangle returned by minAreaRect, so
// expanding the polygon with a round join (pyclipper JT_ROUND / ET_CLOSEDPOLYGON)
// and taking its minAreaRect equals growing the rectangle by `distance` on every
// side. That keeps the C++ code dependency-free while producing identical boxes.
MiniBox unclipBox(const std::array<cv::Point2f, 4>& box, double unclip_ratio) {
  double area2 = 0.0;
  double perimeter = 0.0;
  for (int i = 0; i < 4; ++i) {
    const cv::Point2f& a = box[i];
    const cv::Point2f& b = box[(i + 1) % 4];
    area2 += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
    perimeter += std::hypot(b.x - a.x, b.y - a.y);
  }
  const double area = std::fabs(area2) * 0.5;
  const double distance = area * unclip_ratio / perimeter;

  std::vector<cv::Point2f> pts(box.begin(), box.end());
  cv::RotatedRect rect = cv::minAreaRect(pts);
  cv::RotatedRect expanded(rect.center,
                           cv::Size2f(rect.size.width + static_cast<float>(2 * distance),
                                      rect.size.height + static_cast<float>(2 * distance)),
                           rect.angle);
  cv::Point2f grown[4];
  expanded.points(grown);
  return getMiniBoxes(std::vector<cv::Point2f>(grown, grown + 4));
}

// Mirrors DBPostProcess::order_points_clockwise (imutils style).
std::array<cv::Point2f, 4> orderPointsClockwise(const std::array<cv::Point2f, 4>& pts) {
  std::array<cv::Point2f, 4> sorted_x = pts;
  std::stable_sort(sorted_x.begin(), sorted_x.end(),
                   [](const cv::Point2f& a, const cv::Point2f& b) { return a.x < b.x; });

  cv::Point2f left[2] = {sorted_x[0], sorted_x[1]};
  cv::Point2f right[2] = {sorted_x[2], sorted_x[3]};
  if (left[1].y < left[0].y) std::swap(left[0], left[1]);
  if (right[1].y < right[0].y) std::swap(right[0], right[1]);
  return {left[0], right[0], right[1], left[1]};  // TL, TR, BR, BL
}

// Mirrors TextDetector::sorted_boxes: rows are grouped by a 10 px y-gap, then
// sorted left-to-right inside each row.
void sortBoxesReadingOrder(std::vector<DetBox>& boxes) {
  if (boxes.empty()) return;
  std::stable_sort(boxes.begin(), boxes.end(), [](const DetBox& a, const DetBox& b) {
    return a.pts[0].y < b.pts[0].y;
  });
  // Group boxes into text lines.
  std::vector<int> line_id(boxes.size(), 0);
  for (size_t i = 1; i < boxes.size(); ++i) {
    const bool new_line = (boxes[i].pts[0].y - boxes[i - 1].pts[0].y) >= 10.f;
    line_id[i] = line_id[i - 1] + (new_line ? 1 : 0);
  }
  std::vector<size_t> order(boxes.size());
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    if (line_id[a] != line_id[b]) return line_id[a] < line_id[b];
    return boxes[a].pts[0].x < boxes[b].pts[0].x;
  });
  std::vector<DetBox> sorted;
  sorted.reserve(boxes.size());
  for (size_t idx : order) sorted.push_back(boxes[idx]);
  boxes.swap(sorted);
}

}  // namespace

Detector::Detector(const std::string& model_path, const OcrOptions& options)
    : options_(options),
      env_(ORT_LOGGING_LEVEL_WARNING, "ppocrv6_det"),
      session_(env_, model_path.c_str(), makeSessionOptions(options.intra_op_threads)) {
  readTensorNames(session_, input_name_, output_name_);
  input_names_[0] = input_name_.c_str();
  output_names_[0] = output_name_.c_str();
}

Detector::Detector(const unsigned char* model_data, std::size_t model_size,
                   const OcrOptions& options)
    : options_(options),
      env_(ORT_LOGGING_LEVEL_WARNING, "ppocrv6_det"),
      session_(env_, model_data, model_size, makeSessionOptions(options.intra_op_threads)) {
  readTensorNames(session_, input_name_, output_name_);
  input_names_[0] = input_name_.c_str();
  output_names_[0] = output_name_.c_str();
}

std::vector<DetBox> Detector::detect(const cv::Mat& bgr_image) {
  cv::Mat img = bgr_image;
  const int src_h = img.rows;
  const int src_w = img.cols;

  // ---- preprocess: resize so that min side >= limit_side_len, multiple of 32 ----
  double ratio = 1.0;
  if (std::min(src_h, src_w) < options_.det_limit_side_len) {
    ratio = static_cast<double>(options_.det_limit_side_len) /
            static_cast<double>(std::min(src_h, src_w));
  }
  int resize_h = static_cast<int>(src_h * ratio);
  int resize_w = static_cast<int>(src_w * ratio);
  resize_h = static_cast<int>(std::nearbyint(resize_h / 32.0) * 32);
  resize_w = static_cast<int>(std::nearbyint(resize_w / 32.0) * 32);
  if (resize_h <= 0 || resize_w <= 0) return {};

  cv::Mat resized;
  cv::resize(img, resized, cv::Size(resize_w, resize_h));

  // normalize: (pixel / 255 - 0.5) / 0.5, BGR planar NCHW
  const int plane = resize_h * resize_w;
  std::vector<float> input(static_cast<size_t>(3) * plane);
  for (int y = 0; y < resize_h; ++y) {
    const cv::Vec3b* row = resized.ptr<cv::Vec3b>(y);
    for (int x = 0; x < resize_w; ++x) {
      const int offset = y * resize_w + x;
      input[offset] = (row[x][0] / 255.0f - 0.5f) / 0.5f;
      input[plane + offset] = (row[x][1] / 255.0f - 0.5f) / 0.5f;
      input[2 * plane + offset] = (row[x][2] / 255.0f - 0.5f) / 0.5f;
    }
  }

  // ---- inference ----
  const std::array<int64_t, 4> input_shape{1, 3, resize_h, resize_w};
  Ort::MemoryInfo memory_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
      memory_info, input.data(), input.size(), input_shape.data(), input_shape.size());
  std::vector<Ort::Value> outputs =
      session_.Run(Ort::RunOptions{nullptr}, input_names_, &input_tensor, 1, output_names_, 1);

  const std::vector<int64_t> out_shape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
  if (out_shape.size() != 4) {
    throw std::runtime_error("unexpected DET output shape");
  }
  const int pred_h = static_cast<int>(out_shape[2]);
  const int pred_w = static_cast<int>(out_shape[3]);
  const float* pred = outputs[0].GetTensorData<float>();

  // ---- postprocess ----
  std::vector<DetBox> boxes = postprocess(pred, pred_h, pred_w, src_w, src_h);
  sortBoxesReadingOrder(boxes);
  return boxes;
}

std::vector<DetBox> Detector::postprocess(const float* pred, int pred_h, int pred_w,
                                          int dest_width, int dest_height) const {
  cv::Mat prob(pred_h, pred_w, CV_32F, const_cast<float*>(pred));

  // binarization + optional 2x2 dilation
  cv::Mat mask;
  cv::compare(prob, options_.det_thresh, mask, cv::CMP_GT);  // 255 / 0
  if (options_.use_dilation) {
    const cv::Mat kernel = cv::Mat::ones(2, 2, CV_8U);
    cv::dilate(mask, mask, kernel);
  }

  std::vector<std::vector<cv::Point>> contours;
  cv::findContours(mask.clone(), contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);

  const int num_contours = std::min(static_cast<int>(contours.size()), options_.max_candidates);
  const float min_size = 3.f;

  std::vector<DetBox> results;
  results.reserve(num_contours);
  for (int index = 0; index < num_contours; ++index) {
    std::vector<cv::Point2f> contour_f(contours[index].begin(), contours[index].end());
    if (contour_f.size() < 3) continue;

    MiniBox mini = getMiniBoxes(contour_f);
    if (mini.sside < min_size) continue;

    const float score = boxScoreFast(prob, mini.pts);
    if (score < options_.box_thresh) continue;

    MiniBox box = unclipBox(mini.pts, options_.unclip_ratio);
    if (box.sside < min_size + 2) continue;

    // Map from the probability map back to original image coordinates.
    std::array<cv::Point2f, 4> pts;
    for (int i = 0; i < 4; ++i) {
      const float x = static_cast<float>(std::nearbyint(box.pts[i].x / pred_w * dest_width));
      const float y = static_cast<float>(std::nearbyint(box.pts[i].y / pred_h * dest_height));
      pts[i].x = std::min(std::max(x, 0.f), static_cast<float>(dest_width));
      pts[i].y = std::min(std::max(y, 0.f), static_cast<float>(dest_height));
    }

    // filter_det_res: clockwise ordering, clipping, tiny box removal
    std::array<cv::Point2f, 4> ordered = orderPointsClockwise(pts);
    for (int i = 0; i < 4; ++i) {
      ordered[i].x = static_cast<float>(std::min(
          std::max(static_cast<int>(ordered[i].x), 0), dest_width - 1));
      ordered[i].y = static_cast<float>(std::min(
          std::max(static_cast<int>(ordered[i].y), 0), dest_height - 1));
    }
    const int rect_width = static_cast<int>(std::hypot(ordered[0].x - ordered[1].x,
                                                       ordered[0].y - ordered[1].y));
    const int rect_height = static_cast<int>(std::hypot(ordered[0].x - ordered[3].x,
                                                        ordered[0].y - ordered[3].y));
    if (rect_width <= 3 || rect_height <= 3) continue;

    DetBox det_box;
    det_box.pts = ordered;
    det_box.score = score;
    results.push_back(det_box);
  }
  return results;
}

}  // namespace ppocrv6
