#pragma once
#include <array>
struct Box {
  int left, right, top, bottom;
};
struct Person {
  Box box{};
  float prop = 0;
};
struct People {
  static constexpr int capacity = 64;
  int count = 0;
  std::array<Person, capacity> results{};
};
