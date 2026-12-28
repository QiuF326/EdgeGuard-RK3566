#pragma once
#include <rockchip/rk_mpi.h>
#include <rockchip/mpp_buffer.h>
#include <cstdint>
#include <vector>

// One NV12 surface in flight. The next write follows receipt of the complete access unit.
class Avc {
 public:
  Avc() = default;
  Avc(const Avc&) = delete;
  Avc& operator=(const Avc&) = delete;
  ~Avc();
  void open(int fps);
  uint8_t* pixels();
  const std::vector<char>& encode();

 private:
  MppCtx ctx = nullptr;
  MppApi* api = nullptr;
  MppBuffer surface = nullptr;
  MppBufferGroup group = nullptr;
  std::vector<char> access_unit;
};
