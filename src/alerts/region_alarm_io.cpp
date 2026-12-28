#include "region_alarm_io.h"
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <cmath>
#include <cctype>
#include <stdexcept>

namespace {
void check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
unsigned number(cv::FileStorage& file, const char* key, unsigned low, unsigned high) {
  auto n = file[key];
  check(!n.empty() && (n.isInt() || n.isReal()), "missing numeric region parameter");
  double v = static_cast<double>(n);
  check(std::isfinite(v) && v >= low && v <= high && std::floor(v) == v,
        "region parameter out of range");
  return static_cast<unsigned>(v);
}
std::string quoted(const std::string& value) {
  std::string out = "\"";
  for (unsigned char c : value) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c < 32) {
      char hex[7];
      snprintf(hex, sizeof(hex), "\\u%04x", c);
      out += hex;
    } else
      out += c;
  }
  return out + '"';
}
}  // namespace
RegionSettings load_region_settings(const std::string& path) {
  RegionSettings s;
  if (path.empty()) return s;
  cv::FileStorage file(path, cv::FileStorage::READ | cv::FileStorage::FORMAT_JSON);
  check(file.isOpened(), "cannot open region configuration");
  auto name = file["region_id"];
  check(name.isString(), "missing region_id");
  name >> s.region_id;
  check(!s.region_id.empty() && s.region_id.size() <= 64, "invalid region_id length");
  for (unsigned char c : s.region_id)
    check(std::isalnum(c) || c == '-' || c == '_', "region_id allows letters, digits, - and _");
  auto rect = file["rect"];
  check(rect.isSeq() && rect.size() == 4, "rect must have four normalized coordinates");
  double r[4];
  for (int i = 0; i < 4; ++i) {
    auto n = rect[i];
    check(n.isInt() || n.isReal(), "invalid rect coordinate");
    r[i] = static_cast<double>(n);
    check(std::isfinite(r[i]) && r[i] >= 0 && r[i] <= 1, "rect coordinate outside [0,1]");
  }
  check(r[0] < r[2] && r[1] < r[3], "rect must have positive area");
  s.rule.left = std::clamp(static_cast<int>(std::lround(r[0] * 1280)), 0, 1279);
  s.rule.right = std::clamp(static_cast<int>(std::lround(r[2] * 1280)), 0, 1279);
  s.rule.top = std::clamp(static_cast<int>(std::lround(r[1] * 720)), 0, 719);
  s.rule.bottom = std::clamp(static_cast<int>(std::lround(r[3] * 720)), 0, 719);
  check(s.rule.left < s.rule.right && s.rule.top < s.rule.bottom, "rect rounds to empty area");
  if (!file["exit_margin_px"].empty())
    s.rule.exit_margin_px = number(file, "exit_margin_px", 0, 160);
  s.rule.confirm_hits = number(file, "confirm_hits", 1, 1000);
  s.rule.clear_misses = number(file, "clear_misses", 1, 1000);
  s.rule.cooldown_us = uint64_t(number(file, "cooldown_ms", 0, 86400000)) * 1000;
  s.rule.max_gap_us = uint64_t(number(file, "max_gap_ms", 1, 60000)) * 1000;
  s.rule.result_ttl_us = uint64_t(number(file, "result_ttl_ms", 1, 5000)) * 1000;
  if (!file["exit_hold_ms"].empty())
    s.rule.exit_hold_us = uint64_t(number(file, "exit_hold_ms", 0, 60000)) * 1000;
  return s;
}
bool people_in_region(const RegionConfig& config, const People& people, bool occupied) {
  for (int i = 0; i < people.count; ++i) {
    const auto& b = people.results[i].box;
    if (foot_in_region(config, b.left, b.top, b.right, b.bottom, occupied)) return true;
  }
  return false;
}
void draw_region_overlay(cv::Mat& image, const RegionSettings& settings, const People& people,
                         const AlarmDecision& d, bool valid, uint64_t result_id) {
  auto& c = settings.rule;
  cv::Scalar color = valid && d.latched ? cv::Scalar(0, 0, 255) : cv::Scalar(255, 200, 0);
  cv::rectangle(image, cv::Point(c.left, c.top), cv::Point(c.right, c.bottom), color, 2);
  std::string state = !valid       ? "waiting"
                      : d.latched  ? "OCCUPIED"
                      : d.cooldown ? "cooldown"
                      : d.inside   ? "confirming"
                                   : "armed";
  cv::putText(image,
              "ROI " + settings.region_id + " " + state + " hits:" + std::to_string(d.hits) +
                  " events:" + std::to_string(d.event_number),
              cv::Point(c.left, std::max(48, c.top - 8)), cv::FONT_HERSHEY_SIMPLEX, .65, color, 2);
  if (!valid) return;
  for (int i = 0; i < people.count; ++i) {
    const auto& det = people.results[i];
    const auto& b = det.box;
    bool inside = foot_in_region(c, b.left, b.top, b.right, b.bottom);
    cv::Scalar box_color = inside ? cv::Scalar(0, 0, 255) : cv::Scalar(0, 255, 0);
    cv::rectangle(image, cv::Point(b.left, b.top), cv::Point(b.right, b.bottom), box_color, 2);
    cv::circle(image,
               cv::Point(std::clamp(b.left + (b.right - b.left) / 2, 0, 1279),
                         std::clamp(b.bottom, 0, 719)),
               5, box_color, -1);
    char text[96];
    snprintf(text, sizeof(text), "person %.2f src:%llu %s", det.prop, (unsigned long long)result_id,
             inside ? "IN" : "OUT");
    cv::putText(image, text, cv::Point(b.left, std::max(22, b.top - 6)), cv::FONT_HERSHEY_SIMPLEX,
                .6, box_color, 2);
  }
}
void draw_region_nv12(uint8_t* image, int stride, const RegionSettings& settings,
                      const People& people, const AlarmDecision& d, bool valid,
                      uint64_t result_id) {
  cv::Mat y(720, 1280, CV_8UC1, image, stride), uv(360, 640, CV_8UC2, image + stride * 720, stride);
  auto rectangle = [&](int l, int t, int r, int b, bool red) {
    l = std::clamp(l, 0, 1279);
    r = std::clamp(r, 0, 1279);
    t = std::clamp(t, 0, 719);
    b = std::clamp(b, 0, 719);
    cv::rectangle(y, cv::Point(l, t), cv::Point(r, b), cv::Scalar(red ? 76 : 179), 2);
    cv::rectangle(uv, cv::Point(l / 2, t / 2), cv::Point(r / 2, b / 2),
                  red ? cv::Scalar(85, 255) : cv::Scalar(171, 0), 1);
  };
  auto& c = settings.rule;
  rectangle(c.left, c.top, c.right, c.bottom, valid && d.latched);
  std::string state = !valid       ? "waiting"
                      : d.latched  ? "OCCUPIED"
                      : d.cooldown ? "cooldown"
                      : d.inside   ? "confirming"
                                   : "armed";
  cv::putText(y,
              "ROI " + settings.region_id + " " + state + " hits:" + std::to_string(d.hits) +
                  " events:" + std::to_string(d.event_number),
              cv::Point(c.left, std::max(48, c.top - 8)), cv::FONT_HERSHEY_SIMPLEX, .65,
              cv::Scalar(255), 2);
  if (!valid) return;
  for (int i = 0; i < people.count; ++i) {
    auto& p = people.results[i];
    auto& b = p.box;
    rectangle(b.left, b.top, b.right, b.bottom,
              foot_in_region(c, b.left, b.top, b.right, b.bottom));
    cv::circle(y,
               cv::Point(std::clamp(b.left + (b.right - b.left) / 2, 0, 1279),
                         std::clamp(b.bottom, 0, 719)),
               5, cv::Scalar(255), -1);
    char text[96];
    snprintf(text, sizeof(text), "person %.2f src:%llu", p.prop, (unsigned long long)result_id);
    cv::putText(y, text, cv::Point(b.left, std::max(22, b.top - 6)), cv::FONT_HERSHEY_SIMPLEX, .6,
                cv::Scalar(255), 2);
  }
}
void save_alarm_event(const cv::Mat& bgr, const RegionSettings& settings, const People& people,
                      const AlarmDecision& decision, uint64_t frame_id, uint64_t captured_us,
                      uint64_t result_us, int64_t wall_us) {
  namespace fs = std::filesystem;
  fs::create_directories("events");
  time_t sec = wall_us / 1000000;
  tm utc{};
  gmtime_r(&sec, &utc);
  char stamp[48];
  strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%S", &utc);
  char iso[48];
  strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S", &utc);
  std::ostringstream id;
  id << "event-" << std::setw(6) << std::setfill('0') << decision.event_number << "-" << stamp
     << "-" << frame_id;
  std::string base = id.str(), image_name = base + ".jpg";
  auto& c = settings.rule;
  std::ostringstream record;
  record << "{\"event_id\":" << quoted(base) << ",\"source\":" << quoted(settings.event_source)
         << ",\"event_time_utc\":"
         << quoted(std::string(iso) + "." + std::to_string(1000000 + wall_us % 1000000).substr(1) +
                   "Z")
         << ",\"region_id\":" << quoted(settings.region_id) << ",\"region_rect_px\":[" << c.left
         << "," << c.top << "," << c.right << "," << c.bottom << "]"
         << ",\"frame_seq\":" << frame_id << ",\"capture_monotonic_us\":" << captured_us
         << ",\"result_monotonic_us\":" << result_us
         << ",\"result_age_ms\":" << (result_us - captured_us) / 1000.0
         << ",\"confirm_hits\":" << c.confirm_hits << ",\"clear_misses\":" << c.clear_misses
         << ",\"cooldown_ms\":" << c.cooldown_us / 1000
         << ",\"exit_margin_px\":" << c.exit_margin_px
         << ",\"exit_hold_ms\":" << c.exit_hold_us / 1000
         << ",\"event_number\":" << decision.event_number << ",\"image\":" << quoted(image_name)
         << ",\"people\":[";
  for (int i = 0; i < people.count; ++i) {
    const auto& p = people.results[i];
    auto& b = p.box;
    if (i) record << ",";
    record << "{\"confidence\":" << p.prop << ",\"box\":[" << b.left << "," << b.top << ","
           << b.right << "," << b.bottom << "],\"in_region\":"
           << (foot_in_region(c, b.left, b.top, b.right, b.bottom) ? "true" : "false") << "}";
  }
  record << "]}";
  // Temporary files retain .jpg so OpenCV chooses the JPEG encoder.
  fs::path temp_image = fs::path("events") / (base + ".tmp.jpg"),
           final_image = fs::path("events") / image_name;
  check(cv::imwrite(temp_image.string(), bgr), "alarm image write failed");
  fs::rename(temp_image, final_image);
  fs::path temp_json = fs::path("events") / (base + ".tmp.json"),
           final_json = fs::path("events") / (base + ".json");
  std::ofstream json(temp_json);
  json << record.str() << '\n';
  json.close();
  check(bool(json), "alarm JSON write failed");
  fs::rename(temp_json, final_json);
  std::ofstream index("events/events.jsonl", std::ios::app);
  index << record.str() << '\n';
  index.close();
  check(bool(index), "alarm index write failed");
}
