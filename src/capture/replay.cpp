#include "replay.h"
#include "im2d.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <map>
#include <thread>
#include <cstring>
#include <stdexcept>
#include <time.h>
namespace {
uint64_t stamp() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}
}  // namespace
Replay::Replay(const std::string& script, int fps) : period(1000000 / fps) {
  namespace fs = std::filesystem;
  std::ifstream input(script);
  if (!input) throw std::runtime_error("cannot open replay script");
  std::map<std::string, std::shared_ptr<Frame>> cache;
  std::string line;
  uint64_t end = 0;
  while (std::getline(input, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream stream(line);
    uint64_t ms = 0;
    std::string file;
    if (!(stream >> ms) || ms == 0 || ms > 60000)
      throw std::runtime_error("invalid replay segment duration");
    std::getline(stream, file);
    file.erase(0, file.find_first_not_of(" \t"));
    fs::path path = file;
    if (path.is_relative()) path = fs::path(script).parent_path() / path;
    auto key = path.lexically_normal().string();
    auto& frame = cache[key];
    if (!frame) {
      cv::Mat image = cv::imread(key);
      if (image.empty()) throw std::runtime_error("replay image missing: " + key);
      cv::resize(image, image, cv::Size(1280, 720));
      frame = std::make_shared<Frame>();
      frame->nv12.resize(1280 * 720 * 3 / 2);
      auto src = wrapbuffer_virtualaddr(image.data, 1280, 720, RK_FORMAT_BGR_888);
      auto dst = wrapbuffer_virtualaddr(frame->nv12.data(), 1280, 720, RK_FORMAT_YCbCr_420_SP);
      auto status = imcvtcolor(src, dst, RK_FORMAT_BGR_888, RK_FORMAT_YCbCr_420_SP);
      if (status != IM_STATUS_SUCCESS) throw std::runtime_error("RGA replay preparation failed");
    }
    end += ms * 1000;
    segments.push_back({end, frame});
    if (segments.size() > 32) throw std::runtime_error("too many replay segments");
  }
  if (segments.empty()) throw std::runtime_error("empty replay script");
  for (int i = 0; i < 8; ++i) {
    auto frame = std::make_shared<Frame>();
    frame->nv12.resize(1280 * 720 * 3 / 2);
    pool.push_back(frame);
  }
}
std::shared_ptr<Frame> Replay::next() {
  if (eof) return {};
  uint64_t now = stamp();
  if (!began) {
    began = now;
    next_due = now;
  }
  if (now < next_due) {
    std::this_thread::sleep_for(std::chrono::microseconds(next_due - now));
    now = stamp();
  }
  next_due = now + period;
  uint64_t elapsed = now - began;
  const Segment* selected = nullptr;
  for (auto& segment : segments)
    if (elapsed < segment.end_us) {
      selected = &segment;
      break;
    }
  if (!selected) {
    eof = true;
    return {};
  }
  for (size_t i = 0; i < pool.size(); ++i) {
    auto& slot = pool[(cursor + i) % pool.size()];
    if (slot.use_count() == 1) {
      std::memcpy(slot->nv12.data(), selected->image->nv12.data(), slot->nv12.size());
      slot->id = sequence++;
      slot->timestamp = now;
      cursor = (cursor + i + 1) % pool.size();
      return slot;
    }
  }
  return {};
}
