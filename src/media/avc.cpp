#include "avc.h"
#include <stdexcept>
#include <string>
namespace {
constexpr int width = 1280, height = 720;
constexpr size_t limit = width * height * 2;
void ok(MPP_RET rc, const char* stage) {
  if (rc != MPP_OK)
    throw std::runtime_error(std::string("MPP ") + stage + " rc=" + std::to_string(rc));
}
struct Settings {
  MppEncCfg handle = nullptr;
  ~Settings() {
    if (handle) mpp_enc_cfg_deinit(handle);
  }
  void set(const char* name, int v) { ok(mpp_enc_cfg_set_s32(handle, name, v), name); }
};
struct Input {
  MppFrame frame = nullptr;
  ~Input() {
    if (frame) mpp_frame_deinit(&frame);
  }
};
struct Output {
  MppPacket packet = nullptr;
  ~Output() {
    if (packet) mpp_packet_deinit(&packet);
  }
};
}  // namespace
Avc::~Avc() {
  if (ctx) mpp_destroy(ctx);
  if (surface) mpp_buffer_put(surface);
  if (group) mpp_buffer_group_put(group);
}
void Avc::open(int fps) {
  ok(mpp_create(&ctx, &api), "create");
  RK_S64 timeout_ms = 2000;
  ok(api->control(ctx, MPP_SET_OUTPUT_TIMEOUT, &timeout_ms), "output timeout");
  ok(api->control(ctx, MPP_SET_INPUT_TIMEOUT, &timeout_ms), "input timeout");
  ok(mpp_init(ctx, MPP_CTX_ENC, MPP_VIDEO_CodingAVC), "init AVC");
  Settings cfg;
  ok(mpp_enc_cfg_init(&cfg.handle), "config init");
  ok(api->control(ctx, MPP_ENC_GET_CFG, cfg.handle), "defaults");
  cfg.set("prep:width", width);
  cfg.set("prep:height", height);
  cfg.set("prep:hor_stride", width);
  cfg.set("prep:ver_stride", height);
  cfg.set("prep:format", MPP_FMT_YUV420SP);
  cfg.set("rc:mode", MPP_ENC_RC_MODE_CBR);
  cfg.set("rc:bps_min", 1875000);
  cfg.set("rc:bps_target", 2000000);
  cfg.set("rc:bps_max", 2125000);
  cfg.set("rc:gop", fps);
  for (auto name : {"rc:fps_in_num", "rc:fps_out_num"}) cfg.set(name, fps);
  for (auto name : {"rc:fps_in_denorm", "rc:fps_out_denorm"}) cfg.set(name, 1);
  for (auto name : {"rc:fps_in_flex", "rc:fps_out_flex"}) cfg.set(name, 0);
  cfg.set("h264:profile", 100);
  cfg.set("h264:level", 40);
  ok(api->control(ctx, MPP_ENC_SET_CFG, cfg.handle), "apply");
  MppEncHeaderMode mode = MPP_ENC_HEADER_MODE_EACH_IDR;
  ok(api->control(ctx, MPP_ENC_SET_HEADER_MODE, &mode), "repeat SPS/PPS");
  ok(mpp_buffer_group_get_internal(&group, MPP_BUFFER_TYPE_DRM), "DRM allocator");
  ok(mpp_buffer_get(group, &surface, width * 736 * 3 / 2), "NV12 buffer");
  access_unit.reserve(256 * 1024);
}
uint8_t* Avc::pixels() {
  auto data = static_cast<uint8_t*>(mpp_buffer_get_ptr(surface));
  if (!data) throw std::runtime_error("MPP input mapping failed");
  return data;
}
const std::vector<char>& Avc::encode() {
  Input in;
  ok(mpp_frame_init(&in.frame), "frame init");
  mpp_frame_set_width(in.frame, width);
  mpp_frame_set_height(in.frame, height);
  mpp_frame_set_hor_stride(in.frame, width);
  mpp_frame_set_ver_stride(in.frame, height);
  mpp_frame_set_fmt(in.frame, MPP_FMT_YUV420SP);
  mpp_frame_set_buffer(in.frame, surface);
  ok(api->encode_put_frame(ctx, in.frame), "submit frame");
  access_unit.clear();
  for (int part = 0; part < 64; ++part) {
    Output out;
    ok(api->encode_get_packet(ctx, &out.packet), "receive packet");
    if (!out.packet) throw std::runtime_error("MPP empty output or timeout");
    auto n = mpp_packet_get_length(out.packet);
    auto ptr = static_cast<const char*>(mpp_packet_get_pos(out.packet));
    if (!ptr || !n || n > limit - access_unit.size())
      throw std::runtime_error("invalid AVC packet");
    access_unit.insert(access_unit.end(), ptr, ptr + n);
    if (!mpp_packet_is_partition(out.packet) || mpp_packet_is_eoi(out.packet)) return access_unit;
  }
  throw std::runtime_error("too many AVC fragments");
}
