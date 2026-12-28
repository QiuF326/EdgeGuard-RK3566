#include "policy_comparison.h"
#include <sstream>
#include "region_alarm.h"
#include <iostream>
#include <stdexcept>

void check(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
int main() {
  RegionConfig c;
  c.exit_hold_us = 0;
  check(foot_in_region(c, 300, 20, 500, 300), "inside footpoint");
  check(!foot_in_region(c, 300, 20, 500, 100), "overlap alone must not count");
  check(foot_in_region(c, 300, 20, 340, 720), "inclusive/clipped boundary");
  check(!foot_in_region(c, 0, 0, 100, 700), "outside");
  check(!foot_in_region(c, 20, 20, 10, 30), "reject invalid box");
  RegionAlarm a(c);
  uint64_t id = 0, t = 1000000;
  auto sample = [&](bool inside, uint64_t delay = 70000, uint64_t step = 70000) {
    t += step;
    return a.update(++id, t, t + delay, inside);
  };
  check(!sample(true).event, "first hit");
  check(!a.update(id, t, t + 70000, true).event, "duplicate does not trigger");
  check(sample(true).hits == 2, "duplicate did not count");
  check(sample(false).hits == 0, "miss resets confirmation");
  sample(true);
  sample(true);
  check(sample(true, 250000).hits == 0, "stale result resets confirmation");
  sample(true);
  sample(true);
  check(sample(true, 70000, 600000).hits == 1, "large sample gap resets confirmation");
  sample(true);
  auto first = sample(true);
  check(first.event && first.latched && first.event_number == 1, "three hits confirm one event");
  for (int i = 0; i < 200; ++i)
    check(!sample(true).event, "continuous stay never repeats after cooldown");
  for (int i = 0; i < 4; ++i) check(sample(false).latched, "exit requires five fresh misses");
  check(sample(false, 250000).latched, "stale miss does not clear occupancy");
  for (int i = 0; i < 4; ++i) check(sample(false).latched, "stale result reset exit counter");
  check(!sample(false).latched, "five misses rearm");
  sample(true);
  sample(true);
  auto second = sample(true);
  check(second.event && second.event_number == 2, "reentry after cooldown");
  for (int i = 0; i < 5; ++i) sample(false);
  sample(true);
  sample(true);
  auto suppressed = sample(true);
  check(!suppressed.event && suppressed.cooldown, "quick reentry is cooled down");
  for (int i = 0; i < 100; ++i) check(!sample(true).event, "cooldown suppression");
  bool retrigger = false;
  for (int i = 0; i < 60; ++i) retrigger = sample(true).event || retrigger;
  check(retrigger, "continued reentry confirms after cooldown expires");
  check(!a.update(1, t, t + 10000, true).event, "old result does not retrigger");
  RegionConfig held;
  held.confirm_hits = 1;
  held.clear_misses = 2;
  held.exit_hold_us = 1000000;
  RegionAlarm h(held);
  check(h.update(1, 1000000, 1050000, true).event, "hold test entry");
  for (unsigned i = 2; i < 12; ++i)
    check(h.update(i, 1000000 + (i - 1) * 100000, 1050000 + (i - 1) * 100000, false).latched,
          "brief misses do not rearm");
  check(!h.update(12, 2100000, 2150000, false).latched, "continuous exit duration rearms");
  RegionConfig base;
  base.exit_margin_px = 32;
  PolicyComparison policies(base);
  int live = 0;
  People people;
  people.count = 1;
  for (uint64_t i = 1; i <= 290; ++i) {
    int x = i <= 110 ? 950 : i <= 135 ? 983 : i <= 245 ? 950 : i <= 270 ? 1001 : 950;
    people.results[0].box = {x - 20, x + 20, 100, 500};
    live += policies.update(i, i * 100000, i * 100000 + 60000, people).event;
  }
  std::ostringstream report;
  policies.report(report);
  check(live == 2 && report.str().find("events_0=3 exits_0=2 events_16=3 exits_16=2 events_32=2 "
                                       "exits_32=1 events_48=1 exits_48=0") != std::string::npos,
        "side-by-side margins");
  auto replay = [](int margin) {
    RegionConfig rule;
    rule.exit_margin_px = margin;
    RegionAlarm alarm(rule);
    uint64_t seq = 0;
    int events = 0;
    auto stay = [&](int x, int frames) {
      for (int i = 0; i < frames; ++i) {
        ++seq;
        bool in = foot_in_region(rule, x - 50, 100, x + 50, 500, alarm.occupied());
        if (alarm.update(seq, seq * 100000, seq * 100000 + 60000, in).event) ++events;
      }
    };
    stay(975, 15);
    check(events == 0, "margin alone cannot arm entry");
    stay(950, 110);
    stay(982, 25);
    stay(950, 110);
    int after_jitter = events;
    stay(993, 22);
    stay(950, 4);
    check(events == after_jitter + 1, "true exit and return must still trigger");
    return after_jitter;
  };
  check(replay(0) == 2 && replay(32) == 1, "border jitter A/B");
  std::cout << "simulated boundary: events 2 -> 1, reentry retained\n";
  std::cout << "PASS region geometry, distinct confirmation, stale/gap handling, occupancy "
               "debounce, cooldown, rearm\n";
}
