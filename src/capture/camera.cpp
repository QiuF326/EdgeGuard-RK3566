#include "camera.h"
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
constexpr int W = 1280, H = 720;
void check(bool value, const char* message) {
  if (!value) throw std::runtime_error(std::string(message) + ": " + std::strerror(errno));
}
int ctl(int fd, unsigned long request, void* value) {
  int rc;
  do {
    rc = ioctl(fd, request, value);
  } while (rc < 0 && errno == EINTR);
  return rc;
}
}  // namespace
Camera::~Camera() { close(); }
void Camera::close() {
  if (streaming) {
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    ctl(fd, VIDIOC_STREAMOFF, &type);
    streaming = false;
  }
  for (auto& m : mappings)
    if (m.ptr && m.ptr != MAP_FAILED) munmap(m.ptr, m.size);
  mappings.clear();
  pool.clear();
  cursor = 0;
  if (fd >= 0) {
    ::close(fd);
    fd = -1;
  }
}
void Camera::start(const char* path) {
  close();
  try {
    fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    check(fd >= 0, "open camera");
    v4l2_capability cap{};
    check(ctl(fd, VIDIOC_QUERYCAP, &cap) == 0, "QUERYCAP");
    uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
    check((caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) && (caps & V4L2_CAP_STREAMING),
          "MPLANE streaming unsupported");
    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    auto& p = fmt.fmt.pix_mp;
    p.width = W;
    p.height = H;
    p.pixelformat = V4L2_PIX_FMT_NV12;
    p.field = V4L2_FIELD_NONE;
    check(ctl(fd, VIDIOC_S_FMT, &fmt) == 0, "S_FMT");
    check(p.width == W && p.height == H && p.pixelformat == V4L2_PIX_FMT_NV12 && p.num_planes == 1,
          "unexpected capture format");
    stride = p.plane_fmt[0].bytesperline;
    size = p.plane_fmt[0].sizeimage;
    check(stride >= W && size >= size_t(stride) * H * 3 / 2, "invalid NV12 layout");
    v4l2_requestbuffers req{};
    req.count = 6;
    req.type = fmt.type;
    req.memory = V4L2_MEMORY_MMAP;
    check(ctl(fd, VIDIOC_REQBUFS, &req) == 0 && req.count >= 2, "REQBUFS");
    mappings.resize(req.count);
    for (unsigned i = 0; i < req.count; ++i) {
      v4l2_plane plane{};
      v4l2_buffer b{};
      b.type = fmt.type;
      b.memory = req.memory;
      b.index = i;
      b.length = 1;
      b.m.planes = &plane;
      check(ctl(fd, VIDIOC_QUERYBUF, &b) == 0, "QUERYBUF");
      auto& m = mappings[i];
      m.size = plane.length;
      m.ptr = mmap(nullptr, m.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, plane.m.mem_offset);
      check(m.ptr != MAP_FAILED && m.size >= size, "mmap");
      check(ctl(fd, VIDIOC_QBUF, &b) == 0, "initial QBUF");
    }
    // Fixed storage, reused only when no inference/encoder/snapshot holds a frame.
    for (int i = 0; i < 8; ++i) {
      auto f = std::make_shared<Frame>();
      f->stride = stride;
      f->nv12.resize(size_t(stride) * H * 3 / 2);
      pool.push_back(std::move(f));
    }
    int type = fmt.type;
    check(ctl(fd, VIDIOC_STREAMON, &type) == 0, "STREAMON");
    streaming = true;
    if (ever_started) ++epoch;
    ever_started = true;
    std::cout << "CAMERA width=" << W << " height=" << H << " stride=" << stride << " size=" << size
              << " generation=" << epoch << " pool=8" << std::endl;
  } catch (...) {
    close();
    throw;
  }
}
std::shared_ptr<Frame> Camera::next() {
  pollfd p{fd, POLLIN, 0};
  int rc = poll(&p, 1, 300);
  if (rc == 0 || (rc < 0 && errno == EINTR)) return {};
  check(rc > 0 && !(p.revents & (POLLERR | POLLHUP | POLLNVAL)), "capture poll");
  v4l2_plane plane{};
  v4l2_buffer b{};
  b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
  b.memory = V4L2_MEMORY_MMAP;
  b.length = 1;
  b.m.planes = &plane;
  if (ctl(fd, VIDIOC_DQBUF, &b) < 0) {
    check(errno == EAGAIN, "DQBUF");
    return {};
  }
  check(b.index < mappings.size(), "invalid buffer index");
  std::shared_ptr<Frame> result;
  if (!(b.flags & V4L2_BUF_FLAG_ERROR) && plane.data_offset == 0 &&
      plane.bytesused >= size_t(stride) * H * 3 / 2) {
    check((b.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC,
          "nonmonotonic camera timestamps");
    for (size_t i = 0; i < pool.size(); ++i) {
      auto& slot = pool[(cursor + i) % pool.size()];
      if (slot.use_count() == 1) {
        slot->id = (epoch << 32) | b.sequence;
        slot->timestamp = uint64_t(b.timestamp.tv_sec) * 1000000 + b.timestamp.tv_usec;
        std::memcpy(slot->nv12.data(), mappings[b.index].ptr, slot->nv12.size());
        result = slot;
        cursor = (cursor + i + 1) % pool.size();
        break;
      }
    }
  }
  check(ctl(fd, VIDIOC_QBUF, &b) == 0, "QBUF");
  return result;
}
