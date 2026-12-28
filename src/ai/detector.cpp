#include "score_gate.h"
#include "detector.h"
#include "im2d.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <stdexcept>
#include <time.h>

namespace {
uint64_t stamp() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}
void check(bool ok, const std::string& message) {
  if (!ok) throw std::runtime_error(message);
}
}  // namespace
Detector::~Detector() {
  if (ctx) rknn_destroy(ctx);
}
void Detector::init(const DetectorOptions& value) {
  options = value;
  check(options.confidence > 0 && options.confidence < 1, "invalid confidence threshold");
  std::ifstream file(options.model, std::ios::binary);
  check(bool(file), "model missing: " + options.model);
  std::vector<char> model((std::istreambuf_iterator<char>(file)), {});
  check(!model.empty() && rknn_init(&ctx, model.data(), model.size(), 0, nullptr) == 0,
        "rknn_init failed");
  rknn_sdk_version version{};
  check(rknn_query(ctx, RKNN_QUERY_SDK_VERSION, &version, sizeof(version)) == 0,
        "RKNN version query failed");
  std::cout << "RKNN api=" << version.api_version << " driver=" << version.drv_version
            << " decoder=yolo11" << std::endl;
  rknn_input_output_num num{};
  check(rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &num, sizeof(num)) == 0 && num.n_input == 1,
        "invalid model IO");
  check(num.n_output == 6 || num.n_output == 9, "model heads do not match decoder");
  rknn_tensor_attr input{};
  check(rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &input, sizeof(input)) == 0,
        "input attr query failed");
  bool nchw = input.fmt == RKNN_TENSOR_NCHW;
  check((nchw || input.fmt == RKNN_TENSOR_NHWC) && input.n_dims == 4 && input.dims[0] == 1 &&
            input.dims[nchw ? 1 : 3] == 3 && input.dims[nchw ? 2 : 1] == 640 &&
            input.dims[nchw ? 3 : 2] == 640,
        "expected 640x640 model");
  attrs.resize(num.n_output);
  outputs.resize(num.n_output);
  for (unsigned i = 0; i < num.n_output; ++i) {
    auto& a = attrs[i];
    a.index = i;
    check(rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &a, sizeof(a)) == 0 &&
              a.type == RKNN_TENSOR_INT8 && a.qnt_type == RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC,
          "expected affine INT8 outputs");
    check(a.n_dims == 4 && a.fmt == RKNN_TENSOR_NCHW, "expected NCHW output tensors");
    check(a.dims[0] == 1, "expected single batch");
    thresholds.push_back(first_passing_code(options.confidence, a.zp, a.scale));
    outputs[i].index = i;
    std::cout << "TENSOR index=" << i << " dims=" << a.dims[0] << "," << a.dims[1] << ","
              << a.dims[2] << "," << a.dims[3] << " zp=" << a.zp << " scale=" << a.scale
              << std::endl;
  }
  {
    unsigned group = num.n_output / 3;
    for (unsigned head = 0; head < 3; ++head) {
      unsigned k = head * group;
      int grid = 80 >> head;
      check(attrs[k].dims[1] == 64 && attrs[k + 1].dims[1] == 80 &&
                attrs[k].dims[2] == unsigned(grid) && attrs[k].dims[3] == unsigned(grid) &&
                attrs[k + 1].dims[2] == unsigned(grid) && attrs[k + 1].dims[3] == unsigned(grid),
            "unsupported YOLO11 output layout");
      if (group == 3)
        check(attrs[k + 2].dims[1] == 1 && attrs[k + 2].dims[2] == unsigned(grid) &&
                  attrs[k + 2].dims[3] == unsigned(grid),
              "invalid score-sum head");
    }
  }
  rgb.assign(640 * 640 * 3, 114);
  candidates.reserve(8400);
}
void Detector::prepare(void* address, int width, int height, int stride, int format) {
  if (width != src_width || height != src_height) std::fill(rgb.begin(), rgb.end(), 114);
  src_width = width;
  src_height = height;
  int rw = 640, rh = 640;
  pad_left = 0;
  pad_top = 0;
  if (options.letterbox) {
    float ratio = std::min(640.f / width, 640.f / height);
    rw = int(std::round(width * ratio));
    rh = int(std::round(height * ratio));
    pad_left = (640 - rw) / 2;
    pad_top = (640 - rh) / 2;
  }
  scale_x = float(rw) / width;
  scale_y = float(rh) / height;
  auto src = wrapbuffer_virtualaddr(address, width, height, format, stride, height);
  auto dst = wrapbuffer_virtualaddr(rgb.data() + (pad_top * 640 + pad_left) * 3, rw, rh,
                                    RK_FORMAT_RGB_888, 640, rh);
  IM_STATUS status = imresize(src, dst);
  check(status == IM_STATUS_SUCCESS, std::string("RGA model preprocessing: ") + imStrError(status));
}
People Detector::run(const Frame& f, DetectionTimes* times) {
  uint64_t begin = stamp();
  prepare(const_cast<uint8_t*>(f.nv12.data()), 1280, 720, f.stride, RK_FORMAT_YCbCr_420_SP);
  return infer_prepared(begin, stamp(), times);
}
People Detector::run_bgr(const cv::Mat& image, DetectionTimes* times) {
  check(image.isContinuous() && image.type() == CV_8UC3, "expected contiguous BGR image");
  uint64_t begin = stamp();
  prepare(const_cast<uint8_t*>(image.data), image.cols, image.rows, image.cols, RK_FORMAT_BGR_888);
  return infer_prepared(begin, stamp(), times);
}
People Detector::infer_prepared(uint64_t begin, uint64_t pre_end, DetectionTimes* times) {
  rknn_input input{};
  input.index = 0;
  input.buf = rgb.data();
  input.size = rgb.size();
  input.type = RKNN_TENSOR_UINT8;
  input.fmt = RKNN_TENSOR_NHWC;
  check(rknn_inputs_set(ctx, 1, &input) == 0, "rknn_inputs_set failed");
  check(rknn_run(ctx, nullptr) == 0, "rknn_run failed");
  for (auto& out : outputs) {
    out.buf = nullptr;
    out.size = 0;
    out.want_float = 0;
    out.is_prealloc = 0;
  }
  check(rknn_outputs_get(ctx, outputs.size(), outputs.data(), nullptr) == 0,
        "rknn_outputs_get failed");
  struct Release {
    rknn_context ctx;
    std::vector<rknn_output>& out;
    ~Release() { rknn_outputs_release(ctx, out.size(), out.data()); }
  } release{ctx, outputs};
  uint64_t nn_end = stamp();
  People result{};
  for (size_t i = 0; i < outputs.size(); ++i)
    check(outputs[i].buf && outputs[i].size >= attrs[i].n_elems, "short RKNN output");
  if (options.dump_outputs && !dumped) {
    std::ofstream metadata("tensor-metadata.json");
    metadata << std::setprecision(10) << "{\"source_width\":" << src_width
             << ",\"source_height\":" << src_height << ",\"pad_left\":" << pad_left
             << ",\"pad_top\":" << pad_top << ",\"scale_x\":" << scale_x
             << ",\"scale_y\":" << scale_y << ",\"confidence\":" << options.confidence
             << ",\"outputs\":[";
    for (size_t i = 0; i < outputs.size(); ++i) {
      std::string file = "tensor-" + std::to_string(i) + ".bin";
      std::ofstream binary(file, std::ios::binary);
      binary.write(static_cast<char*>(outputs[i].buf), outputs[i].size);
      binary.close();
      check(bool(binary), "tensor dump failed");
      auto& a = attrs[i];
      if (i) metadata << ",";
      metadata << "{\"file\":" << std::quoted(file) << ",\"shape\":[" << a.dims[0] << ","
               << a.dims[1] << "," << a.dims[2] << "," << a.dims[3] << "],\"zp\":" << a.zp
               << ",\"scale\":" << a.scale << ",\"bytes\":" << outputs[i].size << "}";
    }
    metadata << "]}\n";
    metadata.close();
    check(bool(metadata), "tensor metadata write failed");
    dumped = true;
  }
  result = decode_yolo11();
  int retained = 0;
  for (int i = 0; i < result.count; ++i) {
    auto& b = result.results[i].box;
    b.left = std::clamp(b.left, 0, src_width - 1);
    b.right = std::clamp(b.right, 0, src_width - 1);
    b.top = std::clamp(b.top, 0, src_height - 1);
    b.bottom = std::clamp(b.bottom, 0, src_height - 1);
    if (b.left < b.right && b.top < b.bottom) result.results[retained++] = result.results[i];
  }
  result.count = retained;
  if (times) {
    uint64_t end = stamp();
    *times = {pre_end - begin, nn_end - pre_end, end - nn_end, end - begin};
  }
  return result;
}
People Detector::decode_yolo11() {
  candidates.clear();
  unsigned group = outputs.size() / 3;
  auto value = [&](unsigned k, int index) {
    return (int(static_cast<int8_t*>(outputs[k].buf)[index]) - attrs[k].zp) * attrs[k].scale;
  };
  for (unsigned head = 0; head < 3; ++head) {
    unsigned k = head * group;
    int grid = attrs[k].dims[2], length = grid * grid;
    float stride = 640.f / grid;
    const auto* classes = static_cast<const int8_t*>(outputs[k + 1].buf);
    const int gate = thresholds[k + 1];
    for (int p = 0; p < length; ++p) {
      // Affine scale is positive and shared by all 80 classes. Filter in INT8.
      const int raw = classes[p];
      if (raw < gate) continue;
      if (group == 3 && static_cast<const int8_t*>(outputs[k + 2].buf)[p] < thresholds[k + 2])
        continue;
      // Preserve standard single-label COCO selection, retaining only class 0.
      bool person = true;
      for (int cls = 1; cls < 80; ++cls)
        if (classes[cls * length + p] > raw) {
          person = false;
          break;
        }
      if (!person) continue;
      float score = value(k + 1, p);
      float distances[4];
      for (int side = 0; side < 4; ++side) {
        float logits[16], max_value = -1e30f;
        for (int bin = 0; bin < 16; ++bin) {
          logits[bin] = value(k, (side * 16 + bin) * length + p);
          max_value = std::max(max_value, logits[bin]);
        }
        float sum = 0, weighted = 0;
        for (int bin = 0; bin < 16; ++bin) {
          float e = std::exp(logits[bin] - max_value);
          sum += e;
          weighted += e * bin;
        }
        distances[side] = weighted / sum;
      }
      float x = (p % grid + .5f) * stride, y = (p / grid + .5f) * stride;
      candidates.push_back({(x - distances[0] * stride - pad_left) / scale_x,
                            (y - distances[1] * stride - pad_top) / scale_y,
                            (x + distances[2] * stride - pad_left) / scale_x,
                            (y + distances[3] * stride - pad_top) / scale_y,
                            std::clamp(score, 0.f, 1.f)});
    }
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  People out{};
  std::array<Candidate, People::capacity> kept{};
  for (auto& c : candidates) {
    bool keep = c.right > c.left && c.bottom > c.top;
    for (int i = 0; keep && i < out.count; ++i) {
      auto& b = kept[i];
      float intersect = std::max(0.f, std::min(c.right, b.right) - std::max(c.left, b.left)) *
                        std::max(0.f, std::min(c.bottom, b.bottom) - std::max(c.top, b.top));
      float area = (c.right - c.left) * (c.bottom - c.top) +
                   (b.right - b.left) * (b.bottom - b.top) - intersect;
      if (area > 0 && intersect / area > .45f) keep = false;
    }
    if (keep) {
      kept[out.count] = c;
      auto& d = out.results[out.count++];
      d.prop = c.score;
      d.box = {int(c.left), int(c.right), int(c.top), int(c.bottom)};
      if (out.count == People::capacity) break;
    }
  }
  return out;
}
