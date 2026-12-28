#pragma once
#include "region_alarm.h"
#include "people.h"
#include <array>
#include <ostream>

inline bool people_in_region(const RegionConfig& c, const People& people, bool occupied) {
  for (int i = 0; i < people.count; ++i) {
    const auto& b = people.results[i].box;
    if (foot_in_region(c, b.left, b.top, b.right, b.bottom, occupied)) return true;
  }
  return false;
}

// Evaluate alternative exit margins on exactly the same detector samples.
// Only update()'s primary decision can reach the event queue.
class PolicyComparison {
  struct Trial {
    RegionConfig config;
    RegionAlarm alarm;
    uint64_t events = 0, exits = 0;
    explicit Trial(RegionConfig c) : config(c), alarm(c) {}
    AlarmDecision sample(uint64_t id, uint64_t capture, uint64_t done, const People& people) {
      const bool occupied = alarm.occupied();
      auto d = alarm.update(id, capture, done, people_in_region(config, people, occupied));
      events += d.event;
      exits += occupied && !d.latched;
      return d;
    }
  };
  static Trial trial(RegionConfig c, int margin) {
    c.exit_margin_px = margin;
    return Trial(c);
  }
  Trial primary;
  std::array<Trial, 4> shadow;

 public:
  explicit PolicyComparison(RegionConfig c)
      : primary(c), shadow{trial(c, 0), trial(c, 16), trial(c, 32), trial(c, 48)} {}
  void reset_confirmation() {
    primary.alarm.reset_confirmation();
    for (auto& t : shadow) t.alarm.reset_confirmation();
  }
  AlarmDecision update(uint64_t id, uint64_t capture, uint64_t done, const People& people) {
    auto live = primary.sample(id, capture, done, people);
    for (auto& t : shadow) t.sample(id, capture, done, people);
    return live;
  }
  void report(std::ostream& out) const {
    out << "POLICIES active_margin=" << primary.config.exit_margin_px
        << " active_events=" << primary.events;
    for (const auto& t : shadow)
      out << " events_" << t.config.exit_margin_px << "=" << t.events << " exits_"
          << t.config.exit_margin_px << "=" << t.exits;
    out << std::endl;
  }
};
