// CSI/V4L2 MPLANE adaptation and bounded three-thread preview pipeline.
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <sstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include "im2d.h"
#include "rknn_api.h"
#include "people.h"
#include "avc.h"
#include "version.h"
#include "mk_mediakit.h"
#include "region_alarm_io.h"
#include "policy_comparison.h"
#include "camera.h"
#include "detector.h"
#include "replay.h"

namespace {
constexpr int W = 1280, H = 720;
volatile sig_atomic_t interrupted = 0;
void signal_stop(int) { interrupted = 1; }
uint64_t now_us() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}
void require(bool ok, const std::string& message) {
  if (!ok) throw std::runtime_error(message);
}
void rga_ok(IM_STATUS status, const char* stage) {
  require(status == IM_STATUS_SUCCESS, std::string(stage) + ": " + imStrError(status));
}
struct Result {
  uint64_t id = 0, timestamp = 0, done = 0;
  People people{};
  AlarmDecision alarm;
};
struct AlarmJob {
  std::shared_ptr<Frame> frame;
  Result result;
  int64_t wall_us = 0;
};
struct Shared {
  std::mutex frame_mutex, result_mutex, error_mutex, alarm_mutex;
  std::condition_variable changed, alarm_changed;
  std::deque<AlarmJob> alarm_jobs;  // At most two pending source frames.
  bool alarm_closed = false;
  std::shared_ptr<Frame> latest;
  Result result;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> captured{0}, inferred{0}, skipped{0}, person_results{0};
  std::atomic<uint64_t> events_queued{0}, events_written{0};
  std::atomic<uint64_t> recoveries{0}, preprocess_us{0}, rknn_us{0}, postprocess_us{0};
  std::array<uint64_t, 4096> latency_hist{};  // Bounded 1ms buckets, last bucket is overflow.
  std::string error;
  void fail(const std::string& message) {
    {
      std::lock_guard<std::mutex> lock(error_mutex);
      if (error.empty()) error = message;
    }
    stop = true;
    changed.notify_all();
    alarm_changed.notify_all();
  }
  std::shared_ptr<Frame> wait_new(uint64_t id) {
    std::unique_lock<std::mutex> lock(frame_mutex);
    changed.wait_for(lock, std::chrono::milliseconds(300),
                     [&] { return stop || (latest && latest->id != id); });
    return !stop && latest && latest->id != id ? latest : nullptr;
  }
};
struct Media {
  mk_media handle = nullptr;
  ~Media() {
    if (handle) mk_media_release(handle);
    mk_stop_all_server();
  }
  void init(int fps) {
    mk_config cfg{};
    cfg.thread_num = 2;
    cfg.log_level = 2;
    cfg.log_mask = LOG_CONSOLE;
    mk_env_init(&cfg);
    mk_set_option("protocol.enable_audio", "0");
    require(mk_rtsp_server_start(8554, 0) == 8554, "RTSP port 8554 unavailable");
    handle = mk_media_create("__defaultVhost__", "live", "camera", 0, 0, 0);
    require(handle && mk_media_init_video(handle, 0, W, H, fps, 2000000), "RTSP video init failed");
    mk_media_init_complete(handle);
  }
  void feed(const char* data, int size, uint64_t pts) {
    require(mk_media_input_h264(handle, data, size, pts, pts) != 0, "RTSP input rejected");
  }
};
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--version") {
    std::cout << EDGE_VERSION << "\n";
    return 0;
  }
  int seconds = 0, benchmark = 0, camera_cycles = 0, fps = 25, fault_after = 0;
  std::string config_path, image_path, replay_path, overlay = "nv12";
  RegionSettings settings;
  DetectorOptions detector_options;
  detector_options.model = "models/yolo11n-int8-rk3566.rknn";
  try {
    for (int i = 1; i < argc; ++i) {
      std::string arg = argv[i];
      require(i + 1 < argc, "option requires a value");
      std::string value = argv[++i];
      auto integer = [&] {
        size_t n = 0;
        int v = std::stoi(value, &n);
        require(n == value.size() && v >= 0, "invalid nonnegative integer");
        return v;
      };
      if (arg == "--seconds") {
        seconds = integer();
        require(seconds > 0, "seconds must be positive");
      } else if (arg == "--config")
        config_path = value;
      else if (arg == "--model")
        detector_options.model = value;

      else if (arg == "--confidence") {
        size_t n = 0;
        detector_options.confidence = std::stof(value, &n);
        require(n == value.size() && std::isfinite(detector_options.confidence),
                "invalid confidence");
      } else if (arg == "--letterbox") {
        int v = integer();
        require(v <= 1, "letterbox requires 0 or 1");
        detector_options.letterbox = v;
      } else if (arg == "--dump-outputs") {
        int v = integer();
        require(v <= 1, "dump-outputs requires 0 or 1");
        detector_options.dump_outputs = v;
      } else if (arg == "--overlay") {
        overlay = value;
        require(value == "nv12" || value == "bgr", "overlay must be nv12 or bgr");
      } else if (arg == "--fps") {
        fps = integer();
        require(fps >= 1 && fps <= 60, "invalid output fps");
      } else if (arg == "--benchmark") {
        benchmark = integer();
        require(benchmark >= 1 && benchmark <= 10000, "invalid benchmark count");
      } else if (arg == "--camera-test") {
        camera_cycles = integer();
        require(camera_cycles >= 1 && camera_cycles <= 1000, "invalid start-stop count");
      } else if (arg == "--fault-after")
        fault_after = integer();
      else if (arg == "--check-image")
        image_path = value;
      else if (arg == "--replay-script")
        replay_path = value;
      else
        throw std::runtime_error("unknown option: " + arg);
    }
    settings = load_region_settings(config_path);
    if (!replay_path.empty()) {
      require(fault_after == 0, "capture recovery injection requires real camera input");
      settings.event_source = "replay";
    }
  } catch (const std::exception& e) {
    std::cerr << e.what()
              << "\nUsage: rk3566_ai_preview [--seconds N] [--config FILE] [--model FILE] [--fps "
                 "N] [--overlay nv12|bgr] [--letterbox 0|1] [--confidence P] [--check-image FILE] "
                 "[--benchmark N] [--camera-test N] [--fault-after FRAME]\n";
    return 2;
  }
  signal(SIGINT, signal_stop);
  signal(SIGTERM, signal_stop);
  cv::setNumThreads(1);
  if (camera_cycles) {
    uint64_t begin = now_us();
    int passed = 0;
    try {
      Camera camera;
      for (int cycle = 0; cycle < camera_cycles && !interrupted; ++cycle) {
        camera.start("/dev/video-camera0");
        int frames = 0;
        uint64_t deadline = now_us() + 5000000;
        while (frames < 3 && now_us() < deadline && !interrupted)
          if (camera.next()) ++frames;
        require(frames == 3, "start-stop cycle produced fewer than 3 frames");
        camera.close();
        ++passed;
        std::cout << "STARTSTOP cycle=" << passed << " frames=" << frames << std::endl;
      }
    } catch (const std::exception& e) {
      std::cerr << "ERROR " << e.what() << std::endl;
      return 1;
    }
    std::cout << "STARTSTOP_FINAL requested=" << camera_cycles << " passed=" << passed
              << " elapsed_ms=" << (now_us() - begin) / 1000 << std::endl;
    return passed == camera_cycles ? 0 : 1;
  }
  if (benchmark || !image_path.empty()) {
    try {
      cv::Mat image =
          cv::imread(image_path.empty() ? "/opt/rknn_yolov5_demo/model/bus.jpg" : image_path);
      require(!image.empty(), "check image missing");
      Detector detector;
      detector.init(detector_options);
      DetectionTimes times{};
      auto result = detector.run_bgr(image, &times);
      for (int i = 0; i < result.count; ++i) {
        auto& d = result.results[i];
        require(d.prop >= 0 && d.prop <= 1, "invalid probability");
        std::cout << "PERSON confidence=" << d.prop << " box=" << d.box.left << "," << d.box.top
                  << "," << d.box.right << "," << d.box.bottom << std::endl;
        cv::rectangle(image, cv::Point(d.box.left, d.box.top), cv::Point(d.box.right, d.box.bottom),
                      cv::Scalar(0, 255, 0), 2);
      }
      require(cv::imwrite("model-check.jpg", image), "model check image write failed");
      std::cout << "CHECK persons=" << result.count << std::endl;
      if (benchmark) {
        // Timed path is identical to live NV12 preprocessing/inference/postprocess.
        cv::Mat clean =
            cv::imread(image_path.empty() ? "/opt/rknn_yolov5_demo/model/bus.jpg" : image_path);
        cv::resize(clean, clean, cv::Size(W, H));
        Frame frame;
        frame.stride = W;
        frame.nv12.resize(W * H * 3 / 2);
        auto src = wrapbuffer_virtualaddr(clean.data, W, H, RK_FORMAT_BGR_888);
        auto dst = wrapbuffer_virtualaddr(frame.nv12.data(), W, H, RK_FORMAT_YCbCr_420_SP);
        rga_ok(imcvtcolor(src, dst, RK_FORMAT_BGR_888, RK_FORMAT_YCbCr_420_SP),
               "benchmark NV12 setup");
        for (int i = 0; i < 20; ++i) detector.run(frame);
        uint64_t pre = 0, nn = 0, post = 0, begin = now_us();
        int completed = 0;
        for (int i = 0; i < benchmark && !interrupted; ++i) {
          detector.run(frame, &times);
          pre += times.preprocess_us;
          nn += times.rknn_us;
          post += times.postprocess_us;
          ++completed;
        }
        double elapsed = (now_us() - begin) / 1e6;
        std::cout << "BENCH iterations=" << completed << " elapsed_seconds=" << elapsed
                  << " fps=" << completed / elapsed
                  << " preprocess_ms=" << (completed ? pre / 1000.0 / completed : 0)
                  << " rknn_ms=" << (completed ? nn / 1000.0 / completed : 0)
                  << " postprocess_ms=" << (completed ? post / 1000.0 / completed : 0) << std::endl;
      }
      return interrupted ? 1 : 0;
    } catch (const std::exception& e) {
      std::cerr << "ERROR " << e.what() << std::endl;
      return 1;
    }
  }

  PolicyComparison region_alarm(settings.rule);
  Shared shared;
  std::thread capture, infer, alarm_writer;
  uint64_t encoded = 0, annotated = 0, expired = 0, encode_skipped = 0, rate_skipped = 0,
           encode_work_us = 0;
  uint64_t start = now_us();
  try {
    // These resources outlive the worker threads, including on exceptions.
    Camera camera;
    Detector detector;
    Avc encoder;
    Media media;
    std::unique_ptr<Replay> replay;

    detector.init(detector_options);
    encoder.open(fps);
    auto* enc_addr = encoder.pixels();
    cv::Mat bgr(H, W, CV_8UC3);
    media.init(fps);
    if (replay_path.empty())
      camera.start("/dev/video-camera0");
    else
      replay = std::make_unique<Replay>(replay_path, fps);
    start = now_us();
    // Joining occurs before camera/detector destructors on every exit path.
    struct Join {
      Shared& s;
      std::thread& a;
      std::thread& b;
      std::thread& writer;
      ~Join() {
        s.stop = true;
        s.changed.notify_all();
        if (a.joinable()) a.join();
        if (b.joinable()) b.join();
        {
          std::lock_guard<std::mutex> lock(s.alarm_mutex);
          s.alarm_closed = true;
        }
        s.alarm_changed.notify_all();
        if (writer.joinable()) writer.join();
      }
    } join{shared, capture, infer, alarm_writer};
    capture = std::thread([&] {
      try {
        uint64_t last = now_us();
        unsigned failures = 0, good_since_recovery = 0;
        bool injected = false;
        while (!shared.stop) {
          try {
            if (fault_after && !injected && shared.captured >= uint64_t(fault_after)) {
              injected = true;
              throw std::runtime_error("injected capture fault");
            }
            auto frame = replay ? replay->next() : camera.next();
            if (replay && replay->finished()) {
              shared.stop = true;
              shared.changed.notify_all();
              break;
            }
            if (!frame) {
              require(now_us() - last < 3000000, "camera stalled for 3 seconds");
              continue;
            }
            last = now_us();
            if (++good_since_recovery >= 100) failures = 0;
            {
              std::lock_guard<std::mutex> lock(shared.frame_mutex);
              shared.latest = frame;
            }
            ++shared.captured;
            shared.changed.notify_all();
          } catch (const std::exception& e) {
            if (replay) throw;
            std::cerr << "CAPTURE_RECOVERY reason=" << e.what() << std::endl;
            {
              std::lock_guard<std::mutex> lock(shared.frame_mutex);
              shared.latest.reset();
            }
            {
              std::lock_guard<std::mutex> lock(shared.result_mutex);
              shared.result = Result{};
            }
            camera.close();
            bool opened = false;
            while (!shared.stop && failures < 3) {
              ++failures;
              {
                std::unique_lock<std::mutex> lock(shared.frame_mutex);
                shared.changed.wait_for(lock, std::chrono::milliseconds(250),
                                        [&] { return shared.stop.load(); });
              }
              if (shared.stop) break;
              try {
                camera.start("/dev/video-camera0");
                opened = true;
                ++shared.recoveries;
                good_since_recovery = 0;
                last = now_us();
                break;
              } catch (const std::exception& retry) {
                std::cerr << "CAPTURE_RETRY attempt=" << failures << " reason=" << retry.what()
                          << std::endl;
              }
            }
            if (!shared.stop) require(opened, "capture reopen failed after three attempts");
          }
        }
      } catch (const std::exception& e) {
        shared.fail(e.what());
      }
    });
    alarm_writer = std::thread([&] {
      try {
        cv::Mat image(H, W, CV_8UC3);
        while (true) {
          AlarmJob job;
          {
            std::unique_lock<std::mutex> lock(shared.alarm_mutex);
            shared.alarm_changed.wait(
                lock, [&] { return shared.alarm_closed || !shared.alarm_jobs.empty(); });
            if (shared.alarm_jobs.empty() && shared.alarm_closed) break;
            job = std::move(shared.alarm_jobs.front());
            shared.alarm_jobs.pop_front();
          }
          auto& f = *job.frame;
          auto& r = job.result;
          auto src =
              wrapbuffer_virtualaddr(f.nv12.data(), W, H, RK_FORMAT_YCbCr_420_SP, f.stride, H);
          auto dst = wrapbuffer_virtualaddr(image.data, W, H, RK_FORMAT_BGR_888);
          rga_ok(imcvtcolor(src, dst, RK_FORMAT_YCbCr_420_SP, RK_FORMAT_BGR_888),
                 "RGA event snapshot");
          draw_region_overlay(image, settings, r.people, r.alarm, true, r.id);
          cv::putText(image,
                      "INTRUSION " + settings.event_source + " event:" +
                          std::to_string(r.alarm.event_number) + " frame:" + std::to_string(r.id),
                      cv::Point(10, 28), cv::FONT_HERSHEY_SIMPLEX, .7, cv::Scalar(0, 0, 255), 2);
          save_alarm_event(image, settings, r.people, r.alarm, r.id, r.timestamp, r.done,
                           job.wall_us);
          ++shared.events_written;
          std::cout << "ALARM_SAVED event=" << r.alarm.event_number << " frame=" << r.id
                    << std::endl;
        }
      } catch (const std::exception& e) {
        shared.fail(std::string("alarm writer: ") + e.what());
      }
    });
    infer = std::thread([&] {
      try {
        uint64_t previous = UINT64_MAX, next_report = 0;
        while (!shared.stop) {
          auto frame = shared.wait_new(previous);
          if (!frame) continue;
          if (previous != UINT64_MAX && (previous >> 32) == (frame->id >> 32) &&
              frame->id > previous + 1)
            shared.skipped += frame->id - previous - 1;
          if (previous != UINT64_MAX && (previous >> 32) != (frame->id >> 32))
            region_alarm.reset_confirmation();
          previous = frame->id;
          Result r;
          r.id = frame->id;
          r.timestamp = frame->timestamp;
          DetectionTimes timing;
          r.people = detector.run(*frame, &timing);
          r.done = now_us();
          shared.preprocess_us += timing.preprocess_us;
          shared.rknn_us += timing.rknn_us;
          shared.postprocess_us += timing.postprocess_us;
          require(r.done >= r.timestamp, "camera timestamp is in the future");
          size_t bucket =
              std::min<uint64_t>((r.done - r.timestamp) / 1000, shared.latency_hist.size() - 1);
          ++shared.latency_hist[bucket];
          if (r.people.count) ++shared.person_results;
          r.alarm = region_alarm.update(r.id, r.timestamp, r.done, r.people);
          // Trial counters belong to the inference thread, including live reports.
          if (r.done >= next_report || r.alarm.event) {
            std::ostringstream line;
            region_alarm.report(line);
            std::cout << line.str() << std::flush;
            next_report = r.done + 2000000;
          }
          if (r.alarm.event) {
            AlarmJob job;
            job.frame = frame;
            job.result = r;
            job.wall_us = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
            {
              std::lock_guard<std::mutex> lock(shared.alarm_mutex);
              require(shared.alarm_jobs.size() < 2,
                      "alarm queue full; cannot retain event evidence");
              shared.alarm_jobs.push_back(std::move(job));
            }
            ++shared.events_queued;
            shared.alarm_changed.notify_one();
            std::cout << "ALARM_CONFIRMED event=" << r.alarm.event_number << " frame=" << r.id
                      << " hits=" << r.alarm.hits << std::endl;
          }
          {
            std::lock_guard<std::mutex> lock(shared.result_mutex);
            shared.result = r;
          }
          ++shared.inferred;
        }
      } catch (const std::exception& e) {
        shared.fail(e.what());
      }
    });
    std::cout << "READY version=" << EDGE_VERSION
              << " rtsp_port=8554 path=/live/camera input=640x640 ttl_ms="
              << settings.rule.result_ttl_us / 1000 << " model=" << detector_options.model
              << " fps=" << fps << " overlay=" << overlay << " region=" << settings.region_id
              << " confirm_hits=" << settings.rule.confirm_hits
              << " clear_misses=" << settings.rule.clear_misses
              << " cooldown_ms=" << settings.rule.cooldown_us / 1000 << std::endl;
    std::cout << "SOURCE " << settings.event_source << std::endl;
    uint64_t previous = UINT64_MAX, last_stats = start, last_pts = 0, next_video = 0;
    while (!shared.stop && !interrupted &&
           (!seconds || now_us() - start < uint64_t(seconds) * 1000000)) {
      auto frame = shared.wait_new(previous);
      if (!frame) continue;
      if (previous != UINT64_MAX && (previous >> 32) == (frame->id >> 32) &&
          frame->id > previous + 1)
        encode_skipped += frame->id - previous - 1;
      previous = frame->id;
      if (frame->timestamp < next_video) {
        ++rate_skipped;
        continue;
      }
      if (!next_video) next_video = frame->timestamp;
      do {
        next_video += 1000000 / fps;
      } while (next_video <= frame->timestamp);
      uint64_t work_begin = now_us();
      Result r;
      {
        std::lock_guard<std::mutex> lock(shared.result_mutex);
        r = shared.result;
      }
      uint64_t now = now_us();
      bool valid = r.done && (r.id >> 32) == (frame->id >> 32) && r.id <= frame->id &&
                   now >= r.timestamp && now - r.timestamp <= settings.rule.result_ttl_us;
      if (valid && r.people.count)
        ++annotated;
      else if (!valid && r.done)
        ++expired;
      char status[192];
      snprintf(status, sizeof(status), "%s frame:%llu detect:%llu persons:%d %s",
               settings.event_source.c_str(), (unsigned long long)frame->id,
               (unsigned long long)r.id, valid ? r.people.count : 0,
               valid ? "fresh" : "waiting/expired");
      if (overlay == "bgr") {
        auto src = wrapbuffer_virtualaddr(frame->nv12.data(), W, H, RK_FORMAT_YCbCr_420_SP,
                                          frame->stride, H);
        auto rgb = wrapbuffer_virtualaddr(bgr.data, W, H, RK_FORMAT_BGR_888);
        rga_ok(imcvtcolor(src, rgb, RK_FORMAT_YCbCr_420_SP, RK_FORMAT_BGR_888), "RGA NV12 to BGR");
        draw_region_overlay(bgr, settings, r.people, r.alarm, valid, r.id);
        cv::putText(bgr, status, cv::Point(10, 28), cv::FONT_HERSHEY_SIMPLEX, .65,
                    cv::Scalar(0, 255, 255), 2);
        auto dst = wrapbuffer_virtualaddr(enc_addr, W, H, RK_FORMAT_YCbCr_420_SP, W, H);
        rga_ok(imcvtcolor(rgb, dst, RK_FORMAT_BGR_888, RK_FORMAT_YCbCr_420_SP),
               "RGA BGR to encoder NV12");
      } else {
        auto* target = static_cast<uint8_t*>(enc_addr);
        if (frame->stride == W)
          std::memcpy(target, frame->nv12.data(), W * H * 3 / 2);
        else
          for (int row = 0; row < H * 3 / 2; ++row)
            std::memcpy(target + row * W, frame->nv12.data() + row * frame->stride, W);
        draw_region_nv12(target, W, settings, r.people, r.alarm, valid, r.id);
        cv::Mat y(H, W, CV_8UC1, target, W);
        cv::putText(y, status, cv::Point(10, 28), cv::FONT_HERSHEY_SIMPLEX, .65, cv::Scalar(255),
                    2);
      }
      const auto& packet = encoder.encode();
      uint64_t pts =
          std::max(last_pts + 1, (frame->timestamp >= start ? frame->timestamp - start : 0) / 1000);
      media.feed(packet.data(), packet.size(), pts);
      last_pts = pts;
      ++encoded;
      encode_work_us += now_us() - work_begin;
      if (encoded == 30 || (valid && r.people.count && annotated == 1)) {
        if (overlay == "nv12") {
          auto src = wrapbuffer_virtualaddr(enc_addr, W, H, RK_FORMAT_YCbCr_420_SP);
          auto dst = wrapbuffer_virtualaddr(bgr.data, W, H, RK_FORMAT_BGR_888);
          rga_ok(imcvtcolor(src, dst, RK_FORMAT_YCbCr_420_SP, RK_FORMAT_BGR_888),
                 "preview snapshot conversion");
        }
        require(cv::imwrite("preview-latest.jpg", bgr), "snapshot write failed");
      }
      if (now_us() - last_stats >= 2000000) {
        std::cout << "STATS elapsed_ms=" << (now_us() - start) / 1000
                  << " captured=" << shared.captured << " inferred=" << shared.inferred
                  << " encoded=" << encoded << " inference_skipped=" << shared.skipped
                  << " encode_skipped=" << encode_skipped
                  << " person_results=" << shared.person_results << " annotated=" << annotated
                  << " expired=" << expired << " rate_skipped=" << rate_skipped
                  << " recoveries=" << shared.recoveries
                  << " encode_work_us_avg=" << encode_work_us / encoded << std::endl;
        std::cout << "REGION inside=" << (valid && r.alarm.inside)
                  << " occupied=" << (valid && r.alarm.latched) << " hits=" << r.alarm.hits
                  << " events_queued=" << shared.events_queued
                  << " events_saved=" << shared.events_written << std::endl;
        last_stats = now_us();
      }
    }
    // join guard runs while all resource owners still exist.
  } catch (const std::exception& e) {
    shared.fail(e.what());
  }
  // Workers have joined; histogram and error are stable here.
  uint64_t samples = shared.inferred.load(), cumulative = 0, p95 = 0;
  for (size_t i = 0; i < shared.latency_hist.size(); ++i) {
    cumulative += shared.latency_hist[i];
    if (samples && cumulative >= (samples * 95 + 99) / 100) {
      p95 = i == shared.latency_hist.size() - 1 ? UINT64_MAX : i + 1;
      break;
    }
  }
  region_alarm.report(std::cout);
  std::cout << "FINAL elapsed_ms=" << (now_us() - start) / 1000 << " captured=" << shared.captured
            << " inferred=" << samples << " encoded=" << encoded
            << " inference_skipped=" << shared.skipped << " encode_skipped=" << encode_skipped
            << " person_results=" << shared.person_results << " annotated=" << annotated
            << " expired=" << expired << " events_queued=" << shared.events_queued
            << " events_saved=" << shared.events_written << " recoveries=" << shared.recoveries
            << " rate_skipped=" << rate_skipped
            << " encode_work_us_avg=" << (encoded ? encode_work_us / encoded : 0)
            << " preprocess_us_avg=" << (samples ? shared.preprocess_us / samples : 0)
            << " rknn_us_avg=" << (samples ? shared.rknn_us / samples : 0)
            << " postprocess_us_avg=" << (samples ? shared.postprocess_us / samples : 0)
            << " capture_to_result_p95_ms_upper=" << p95 << " interrupted=" << interrupted
            << std::endl;
  if (!shared.error.empty()) {
    std::cerr << "ERROR " << shared.error << std::endl;
    return 1;
  }
  return encoded && samples ? 0 : 1;
}
