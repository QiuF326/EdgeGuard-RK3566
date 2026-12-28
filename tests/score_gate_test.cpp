#include "score_gate.h"
#include <iostream>
int main() {
  int cases = 0;
  for (auto zero : {-128, -44, 0, 127})
    for (auto scale : {.00392156863f, .0078125f, .1158f})
      for (float threshold : {.25f, .35f, .5f, .99f, scale * 34}) {
        auto first = first_passing_code(threshold, zero, scale);
        for (int q = -128; q <= 127; ++q) {
          if ((q >= first) != ((q - zero) * scale >= threshold)) return 1;
          ++cases;
        }
      }
  try {
    first_passing_code(.35f, 0, 0.f);
    return 2;
  } catch (const std::invalid_argument&) {
  }
  std::cout << cases << " INT8 decisions agree with float reference\n";
}
