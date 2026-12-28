#pragma once
#include "region_alarm.h"
#include "people.h"
#include <string>
#include <opencv2/core.hpp>

struct RegionSettings {
  std::string region_id = "demo-center";
  std::string event_source = "camera";
  RegionConfig rule;
};
RegionSettings load_region_settings(const std::string& path);
bool people_in_region(const RegionConfig& config, const People& people, bool occupied);
void draw_region_overlay(cv::Mat& image, const RegionSettings& settings, const People& people,
                         const AlarmDecision& decision, bool valid, uint64_t result_id);
void draw_region_nv12(uint8_t* image, int stride, const RegionSettings& settings,
                      const People& people, const AlarmDecision& decision, bool valid,
                      uint64_t result_id);
// Image and record refer to the exact inference source frame, not a newer video frame.
void save_alarm_event(const cv::Mat& bgr, const RegionSettings& settings, const People& people,
                      const AlarmDecision& decision, uint64_t frame_id, uint64_t captured_us,
                      uint64_t result_us, int64_t wall_us);
