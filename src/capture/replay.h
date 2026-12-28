#pragma once
#include "camera.h"
#include <string>
#include <vector>

class Replay {
  struct Segment {
    uint64_t end_us;
    std::shared_ptr<Frame> image;
  };
  std::vector<Segment> segments;
  std::vector<std::shared_ptr<Frame>> pool;
  uint64_t began = 0, next_due = 0, sequence = 0, period;
  size_t cursor = 0;
  bool eof = false;

 public:
  Replay(const std::string& script, int fps);
  std::shared_ptr<Frame> next();
  bool finished() const { return eof; }
};
