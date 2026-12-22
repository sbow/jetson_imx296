// SPDX-License-Identifier: MIT
#include "jetson_imx296/imx296/camera.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <ctime>

namespace jetson_imx296::imx296 {
namespace {

// Driver control names (nv_imx296 via tegracam, and NVIDIA's VI).
constexpr char kGain[] = "gain";
constexpr char kExposure[] = "exposure";
constexpr char kFrameRate[] = "frame_rate";
constexpr char kGroupHold[] = "group_hold";
constexpr char kPreferredStride[] = "preferred_stride";
constexpr double kFrameRateFactor = 1e6;  // DT framerate_factor.
constexpr uint32_t kStrideAlign = 64;     // VI write granularity (bytes).

int Xioctl(int fd, unsigned long request, void* arg) {
  int r;
  do r = ioctl(fd, request, arg);
  while (r < 0 && errno == EINTR);
  return r;
}

std::string Errno(const std::string& what) {
  return what + ": " + std::strerror(errno);
}

/// v4l2-ctl's control naming: lower case, other characters as "_", no
/// repeated or trailing "_".
std::string CtlName(const char* label) {
  std::string out;
  for (const char* p = label; *p; ++p) {
    const char ch = *p;
    if (std::isalnum(static_cast<unsigned char>(ch))) {
      out += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    } else if (!out.empty() && out.back() != '_') {
      out += '_';
    }
  }
  while (!out.empty() && out.back() == '_') out.pop_back();
  return out;
}

int64_t TimevalNs(const timeval& tv) {
  return int64_t(tv.tv_sec) * 1000000000 + int64_t(tv.tv_usec) * 1000;
}

int64_t MonotonicNs() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

/// CLOCK_MONOTONIC minus system-counter time, in ns. VI timestamps are
/// system-counter (CNTVCT) time; CLOCK_MONOTONIC starts when the kernel
/// does, about 17 s later on this board (bootloader and boot menu), and NTP
/// may slew it, so the offset is measured again for every frame (~100 ns).
int64_t CounterToMonotonicNs() {
#if defined(__aarch64__)
  uint64_t count, freq;
  const int64_t before = MonotonicNs();
  asm volatile("isb; mrs %0, cntvct_el0" : "=r"(count));
  const int64_t after = MonotonicNs();
  asm volatile("mrs %0, cntfrq_el0" : "=r"(freq));
  const int64_t counter_ns = static_cast<int64_t>(
      static_cast<unsigned __int128>(count) * 1000000000u / freq);
  return before + (after - before) / 2 - counter_ns;
#else
  return 0;  // Not a Jetson: assume the driver's CLOCK_MONOTONIC claim.
#endif
}

}  // namespace

std::unique_ptr<Imx296Camera> Imx296Camera::Open(const CameraNodes& nodes,
                                                 std::string* error) {
  std::unique_ptr<Imx296Camera> cam(new Imx296Camera());
  cam->nodes_ = nodes;
  if (!cam->Init(error)) return nullptr;
  return cam;
}

std::unique_ptr<Imx296Camera> Imx296Camera::OpenPort(int port,
                                                     std::string* error) {
  const auto nodes = FindCamera(port);
  if (!nodes) {
    *error = std::string("no IMX296 camera on ") + PortName(port) +
             " (is the imx296 boot entry running? see docs/install.md)";
    return nullptr;
  }
  return Open(*nodes, error);
}

Imx296Camera::~Imx296Camera() {
  StopStreaming();
  if (fd_ >= 0) close(fd_);
}

bool Imx296Camera::Init(std::string* error) {
  fd_ = open(nodes_.video.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
  if (fd_ < 0) {
    *error = Errno("open " + nodes_.video);
    return false;
  }
  // Controls, by name.
  v4l2_query_ext_ctrl q{};
  q.id = V4L2_CTRL_FLAG_NEXT_CTRL | V4L2_CTRL_FLAG_NEXT_COMPOUND;
  while (Xioctl(fd_, VIDIOC_QUERY_EXT_CTRL, &q) == 0) {
    if (!(q.flags & V4L2_CTRL_FLAG_DISABLED) && q.type != V4L2_CTRL_TYPE_CTRL_CLASS) {
      ControlInfo c;
      c.id = q.id;
      c.label = q.name;
      c.name = CtlName(q.name);
      c.minimum = q.minimum;
      c.maximum = q.maximum;
      c.step = static_cast<int64_t>(q.step);
      c.default_value = q.default_value;
      c.is_int64 = q.type == V4L2_CTRL_TYPE_INTEGER64;
      c.read_only = q.flags & V4L2_CTRL_FLAG_READ_ONLY;
      controls_[c.name] = c;
    }
    q.id |= V4L2_CTRL_FLAG_NEXT_CTRL | V4L2_CTRL_FLAG_NEXT_COMPOUND;
  }
  // Stride first: VI uses it when it computes bytesperline in S_FMT.
  const uint32_t want_stride =
      (kWidth * 2 + kStrideAlign - 1) / kStrideAlign * kStrideAlign;
  if (!SetControl(kPreferredStride, want_stride, error)) return false;
  v4l2_format f{};
  f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  f.fmt.pix.width = kWidth;
  f.fmt.pix.height = kHeight;
  f.fmt.pix.pixelformat = V4L2_PIX_FMT_SRGGB10;
  f.fmt.pix.field = V4L2_FIELD_NONE;
  if (Xioctl(fd_, VIDIOC_S_FMT, &f) < 0) {
    *error = Errno("VIDIOC_S_FMT " + nodes_.video);
    return false;
  }
  if (f.fmt.pix.width != kWidth || f.fmt.pix.height != kHeight ||
      f.fmt.pix.pixelformat != V4L2_PIX_FMT_SRGGB10) {
    *error = "driver refused 1456x1088 RG10";
    return false;
  }
  format_ = {static_cast<int>(f.fmt.pix.width), static_cast<int>(f.fmt.pix.height),
             f.fmt.pix.bytesperline, f.fmt.pix.sizeimage};
  if (format_.stride_bytes % kStrideAlign != 0) {
    *error = "VI stride " + std::to_string(format_.stride_bytes) +
             " is not a multiple of 64; rows would lose their last pixels";
    return false;
  }
  return true;
}

std::vector<ControlInfo> Imx296Camera::ListControls() const {
  std::vector<ControlInfo> out;
  for (const auto& [name, c] : controls_) out.push_back(c);
  std::sort(out.begin(), out.end(),
            [](const ControlInfo& a, const ControlInfo& b) { return a.id < b.id; });
  return out;
}

std::optional<ControlInfo> Imx296Camera::FindControl(const std::string& name) const {
  auto it = controls_.find(name);
  if (it == controls_.end()) return std::nullopt;
  return it->second;
}

Result<int64_t> Imx296Camera::GetControl(const std::string& name) const {
  Result<int64_t> r;
  const auto c = FindControl(name);
  if (!c) {
    r.error = "no control '" + name + "'";
    return r;
  }
  v4l2_ext_control ec{};
  ec.id = c->id;
  v4l2_ext_controls ecs{};
  ecs.which = V4L2_CTRL_WHICH_CUR_VAL;
  ecs.count = 1;
  ecs.controls = &ec;
  if (Xioctl(fd_, VIDIOC_G_EXT_CTRLS, &ecs) < 0) {
    r.error = Errno("get " + name);
    return r;
  }
  r.value = c->is_int64 ? ec.value64 : ec.value;
  r.ok = true;
  return r;
}

bool Imx296Camera::SetControl(const std::string& name, int64_t value,
                              std::string* error) {
  const auto c = FindControl(name);
  if (!c) {
    *error = "no control '" + name + "'";
    return false;
  }
  v4l2_ext_control ec{};
  ec.id = c->id;
  if (c->is_int64)
    ec.value64 = value;
  else
    ec.value = static_cast<int32_t>(value);
  v4l2_ext_controls ecs{};
  ecs.which = V4L2_CTRL_WHICH_CUR_VAL;
  ecs.count = 1;
  ecs.controls = &ec;
  if (Xioctl(fd_, VIDIOC_S_EXT_CTRLS, &ecs) < 0) {
    *error = Errno("set " + name + "=" + std::to_string(value));
    return false;
  }
  if (name == kFrameRate && value > 0)
    period_ns_ = std::llround(1e9 * kFrameRateFactor / double(value));
  return true;
}

bool Imx296Camera::SetControls(const Controls& c, std::string* error) {
  // Several controls: write them inside the sensor's register hold so they
  // take effect on the same frame (drivers without group_hold: no hold).
  const int n = int(c.frame_rate.has_value()) + int(c.exposure_us.has_value()) +
                int(c.gain.has_value());
  const bool hold = n > 1 && FindControl(kGroupHold).has_value();
  if (hold && !SetControl(kGroupHold, 1, error)) return false;
  bool ok = true;
  // Frame rate first: it bounds the longest exposure.
  if (ok && c.frame_rate)
    ok = SetControl(kFrameRate, std::llround(*c.frame_rate * kFrameRateFactor), error);
  if (ok && c.exposure_us) ok = SetControl(kExposure, *c.exposure_us, error);
  if (ok && c.gain) ok = SetControl(kGain, *c.gain, error);
  if (hold) {
    std::string release_error;
    if (!SetControl(kGroupHold, 0, &release_error) && ok) {
      *error = release_error;
      ok = false;
    }
  }
  return ok;
}

Result<Controls> Imx296Camera::GetControls() const {
  Result<Controls> r;
  const auto g = GetControl(kGain), e = GetControl(kExposure),
             f = GetControl(kFrameRate);
  for (const auto* x : {&g, &e, &f})
    if (!x->ok) {
      r.error = x->error;
      return r;
    }
  r.value.gain = g.value;
  r.value.exposure_us = e.value;
  r.value.frame_rate = f.value / kFrameRateFactor;
  r.ok = true;
  return r;
}

Result<bool> Imx296Camera::StartStreaming(StreamConfig config) {
  Result<bool> r;
  if (streaming_) {
    r.error = "already streaming";
    return r;
  }
  config_ = std::move(config);
  auto fail = [&](const std::string& e) {
    ReleaseBuffers();
    r.error = e;
    return r;
  };
  if (!SetControls(config_.controls, &r.error)) return r;
  if (const auto fr = GetControl(kFrameRate); fr.ok && fr.value > 0)
    period_ns_ = std::llround(1e9 * kFrameRateFactor / double(fr.value));

  userptr_ = !config_.mmap_buffers;
  if (userptr_ && config_.allocator == nullptr)
    config_.allocator = &DefaultAllocator();
  v4l2_requestbuffers rb{};
  rb.count = static_cast<uint32_t>(config_.buffers);
  rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  rb.memory = userptr_ ? V4L2_MEMORY_USERPTR : V4L2_MEMORY_MMAP;
  if (Xioctl(fd_, VIDIOC_REQBUFS, &rb) < 0) return fail(Errno("VIDIOC_REQBUFS"));
  if (rb.count < 2) return fail("driver gave fewer than 2 buffers");
  const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  buf_len_ = (format_.size_bytes + page - 1) / page * page;
  for (uint32_t i = 0; i < rb.count; ++i) {
    v4l2_buffer b{};
    b.type = rb.type;
    b.memory = rb.memory;
    b.index = i;
    if (userptr_) {
      void* p = config_.allocator->Allocate(buf_len_);
      if (p == nullptr) return fail("allocator returned no memory");
      bufs_.push_back(p);
      b.m.userptr = reinterpret_cast<unsigned long>(p);
      b.length = static_cast<uint32_t>(buf_len_);
    } else {
      if (Xioctl(fd_, VIDIOC_QUERYBUF, &b) < 0) return fail(Errno("VIDIOC_QUERYBUF"));
      buf_len_ = b.length;
      void* p = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_,
                     b.m.offset);
      if (p == MAP_FAILED) return fail(Errno("mmap"));
      bufs_.push_back(p);
    }
    if (Xioctl(fd_, VIDIOC_QBUF, &b) < 0) return fail(Errno("VIDIOC_QBUF"));
  }
  int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (Xioctl(fd_, VIDIOC_STREAMON, &type) < 0) return fail(Errno("VIDIOC_STREAMON"));
  stop_ = false;
  streaming_ = true;
  thread_ = std::thread([this] { Run(); });
  r.ok = r.value = true;
  return r;
}

void Imx296Camera::StopStreaming() {
  if (!streaming_) return;
  stop_ = true;
  if (thread_.joinable()) thread_.join();
  int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  Xioctl(fd_, VIDIOC_STREAMOFF, &type);
  ReleaseBuffers();
  streaming_ = false;
}

void Imx296Camera::ReleaseBuffers() {
  if (!userptr_)
    for (void* p : bufs_) munmap(p, buf_len_);
  v4l2_requestbuffers rb{};
  rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  rb.memory = userptr_ ? V4L2_MEMORY_USERPTR : V4L2_MEMORY_MMAP;
  Xioctl(fd_, VIDIOC_REQBUFS, &rb);  // count 0 frees the driver's side.
  if (userptr_)
    for (void* p : bufs_) config_.allocator->Deallocate(p, buf_len_);
  bufs_.clear();
}

void Imx296Camera::Event(const std::string& message) {
  if (config_.on_event) config_.on_event(nodes_.sensor + ": " + message);
}

void Imx296Camera::Run() {
  std::string err;
  if (!config_.thread_schedule.IsDefault() &&
      !ApplyToCurrentThread(config_.thread_schedule, &err))
    Event("thread schedule: " + err);
  bool have_sequence = false;
  uint32_t last_sequence = 0;
  int64_t last_counter_ns = 0;
  auto last_frame = HostClock::now();
  bool stalled = false;
  while (!stop_) {
    pollfd pf{fd_, POLLIN, 0};
    const int pr = poll(&pf, 1, 100);
    const auto now = HostClock::now();
    if (pr <= 0) {
      const auto quiet =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - last_frame);
      if (!stalled && quiet.count() >= config_.stall_ms) {
        stalled = true;
        ++stats_.stalls;
        Event("no frame for " + std::to_string(quiet.count()) + " ms");
      }
      continue;
    }
    v4l2_buffer b{};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = userptr_ ? V4L2_MEMORY_USERPTR : V4L2_MEMORY_MMAP;
    if (Xioctl(fd_, VIDIOC_DQBUF, &b) < 0) {
      if (errno != EAGAIN) Event(Errno("VIDIOC_DQBUF"));
      continue;
    }
    last_frame = now;
    stalled = false;
    if (have_sequence && b.sequence != last_sequence + 1)
      stats_.dropped += b.sequence - last_sequence - 1;
    have_sequence = true;
    last_sequence = b.sequence;
    const int64_t counter_ns = TimevalNs(b.timestamp);
    const int64_t period = period_ns_;
    if (last_counter_ns > 0 && counter_ns > 0 && period > 0) {
      const int64_t gap = counter_ns - last_counter_ns;
      if (gap * 2 > period * 3) {
        const uint64_t n = static_cast<uint64_t>(std::llround(double(gap) / period)) - 1;
        if (stats_.missed == 0)
          Event("VI skipped " + std::to_string(n) +
                " frame(s) with no sequence gap; is on_frame too slow?");
        stats_.missed += n;
      }
    }
    if (counter_ns > 0) last_counter_ns = counter_ns;
    if (b.flags & V4L2_BUF_FLAG_ERROR) {
      if (stats_.error_frames++ == 0)
        Event("VI flagged a frame as bad (see dmesg 'corr_err' and "
              "tools/imx296_capture_debug.sh)");
    } else if (b.index < bufs_.size()) {
      Frame f;
      f.port = nodes_.port;
      f.sequence = b.sequence;
      f.counter_ns = static_cast<uint64_t>(counter_ns);
      f.timestamp = HostClock::time_point(
          std::chrono::nanoseconds(counter_ns + CounterToMonotonicNs()));
      f.host_time = now;
      f.width = format_.width;
      f.height = format_.height;
      f.stride_bytes = format_.stride_bytes;
      f.data = static_cast<const uint16_t*>(bufs_[b.index]);
      f.size_bytes = b.bytesused;
      ++stats_.frames;
      if (config_.on_frame) config_.on_frame(f);
    }
    if (Xioctl(fd_, VIDIOC_QBUF, &b) < 0) Event(Errno("VIDIOC_QBUF"));
  }
}

}  // namespace jetson_imx296::imx296
