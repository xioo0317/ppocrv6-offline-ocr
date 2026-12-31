// Small helpers around the ONNX Runtime C++ API.
#pragma once

#include <string>

#include <onnxruntime_cxx_api.h>

namespace ppocrv6 {

inline Ort::SessionOptions makeSessionOptions(int intra_op_threads) {
  Ort::SessionOptions options;
  options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  if (intra_op_threads > 0) {
    options.SetIntraOpNumThreads(intra_op_threads);
  }
  options.SetInterOpNumThreads(1);
  return options;
}

/// Reads the single input / output tensor names of a model.
inline void readTensorNames(Ort::Session& session, std::string& input_name,
                            std::string& output_name) {
  Ort::AllocatorWithDefaultOptions allocator;
  auto in = session.GetInputNameAllocated(0, allocator);
  auto out = session.GetOutputNameAllocated(0, allocator);
  input_name = in.get();
  output_name = out.get();
}

}  // namespace ppocrv6
