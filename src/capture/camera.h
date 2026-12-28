#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct Frame {
  uint64_t id = 0, timestamp = 0;
  int stride = 1280;
  std::vector<uint8_t> nv12;
};
class Camera {
  struct Mapping {
    void* ptr = nullptr;
    size_t size = 0;
  };
  int fd = -1;
  bool streaming = false, ever_started = false;
  uint64_t epoch = 0;
  size_t cursor = 0;
  std::vector<Mapping> mappings;
  std::vector<std::shared_ptr<Frame>> pool;

 public:
  int stride = 1280;
  size_t size = 0;
  Camera() = default;
  Camera(const Camera&) = delete;
  Camera& operator=(const Camera&) = delete;
  ~Camera();
  void start(const char* path);
  void close();
  std::shared_ptr<Frame> next();
};
