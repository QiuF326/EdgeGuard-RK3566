#pragma once
#include <cmath>
#include <stdexcept>

// Threshold once per tensor. Using the same float expression during setup
// preserves boundary rounding and permits 128 as a "nothing passes" sentinel.
inline int first_passing_code(float threshold, int zero, float scale) {
  if (!std::isfinite(scale) || scale <= 0 || zero < -128 || zero > 127)
    throw std::invalid_argument("invalid affine INT8 parameters");
  for (int code = -128; code <= 127; ++code)
    if ((code - zero) * scale >= threshold) return code;
  return 128;
}
