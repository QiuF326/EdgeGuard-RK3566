#pragma once
#include <algorithm>
#include <cstdint>

struct RegionConfig {
  int exit_margin_px = 0;
  int left = 320, top = 144, right = 960, bottom = 719;
  unsigned confirm_hits = 3, clear_misses = 5;
  uint64_t cooldown_us = 10000000, max_gap_us = 500000, result_ttl_us = 200000;
  uint64_t exit_hold_us = 1500000;
};
struct AlarmDecision {
  bool inside = false, latched = false, event = false, fresh = false, cooldown = false;
  unsigned hits = 0, misses = 0;
  uint64_t event_number = 0;
};
inline bool foot_in_region(const RegionConfig& c, int left, int top, int right, int bottom,
                           bool occupied = false) {
  if (left >= right || top >= bottom) return false;
  int x = std::clamp(left + (right - left) / 2, 0, 1279);
  int y = std::clamp(bottom, 0, 719);
  const int m = occupied ? c.exit_margin_px : 0;
  return x >= c.left - m && x <= c.right + m && y >= c.top - m && y <= c.bottom + m;
}
// One occupancy episode per region. Only distinct, timely inference results count;
// no person tracking is implied. A continuous stay never repeats an alarm.
class RegionAlarm {
  RegionConfig config;
  bool sampled = false, has_event = false, latched = false;
  uint64_t last_id = 0, last_sample = 0, last_event = 0, event_number = 0;
  uint64_t missed_since = 0;
  unsigned hits = 0, misses = 0;

 public:
  explicit RegionAlarm(RegionConfig c) : config(c) {}
  bool occupied() const { return latched; }
  void reset_confirmation() {
    sampled = false;
    hits = 0;
    misses = 0;
    missed_since = 0;
  }
  AlarmDecision update(uint64_t id, uint64_t captured, uint64_t done, bool inside) {
    AlarmDecision d;
    d.latched = latched;
    d.hits = hits;
    d.misses = misses;
    d.event_number = event_number;
    if (sampled && id <= last_id) return d;
    bool gap = sampled && (captured <= last_sample || captured - last_sample > config.max_gap_us);
    sampled = true;
    last_id = id;
    last_sample = captured;
    if (gap) {
      hits = 0;
      misses = 0;
      missed_since = 0;
    }
    d.fresh = done >= captured && done - captured <= config.result_ttl_us;
    d.inside = d.fresh && inside;
    if (!d.fresh) {
      hits = 0;
      misses = 0;
      missed_since = 0;
    } else if (inside) {
      hits = std::min(hits + 1, config.confirm_hits);
      misses = 0;
      missed_since = 0;
      bool cooled =
          !has_event || (captured >= last_event && captured - last_event >= config.cooldown_us);
      d.cooldown = !latched && !cooled;
      if (!latched && hits >= config.confirm_hits && cooled) {
        latched = true;
        has_event = true;
        last_event = captured;
        ++event_number;
        d.event = true;
      }
    } else {
      hits = 0;
      if (latched) {
        if (!misses) missed_since = captured;
        misses = std::min(misses + 1, config.clear_misses);
        if (misses >= config.clear_misses && captured >= missed_since &&
            captured - missed_since >= config.exit_hold_us) {
          latched = false;
          misses = 0;
          missed_since = 0;
        }
      } else
        misses = 0;
    }
    d.latched = latched;
    d.hits = hits;
    d.misses = misses;
    d.event_number = event_number;
    return d;
  }
};
