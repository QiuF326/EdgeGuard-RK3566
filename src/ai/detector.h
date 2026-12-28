#pragma once
#include "camera.h"
#include "people.h"
#include "rknn_api.h"
#include <opencv2/core.hpp>
#include <string>
#include <vector>

struct DetectorOptions {
  std::string model;
  float confidence = .35f;
  bool letterbox = true;
  bool dump_outputs = false;
};
struct DetectionTimes {
  uint64_t preprocess_us = 0, rknn_us = 0, postprocess_us = 0, total_us = 0;
};
class Detector {
  struct Candidate {
    float left, top, right, bottom, score;
  };
  rknn_context ctx = 0;
  DetectorOptions options;
  std::vector<rknn_tensor_attr> attrs;
  std::vector<rknn_output> outputs;
  std::vector<uint8_t> rgb;
  std::vector<int> thresholds;
  std::vector<Candidate> candidates;
  int src_width = 1280, src_height = 720, pad_left = 0, pad_top = 0;
  float scale_x = 1, scale_y = 1;
  bool dumped = false;
  void prepare(void* address, int width, int height, int stride, int format);
  People infer_prepared(uint64_t begin, uint64_t pre_end, DetectionTimes* times);
  People decode_yolo11();

 public:
  ~Detector();
  void init(const DetectorOptions& value);
  People run(const Frame& frame, DetectionTimes* times = nullptr);
  People run_bgr(const cv::Mat& image, DetectionTimes* times = nullptr);
};
