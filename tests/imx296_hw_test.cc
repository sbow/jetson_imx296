// SPDX-License-Identifier: MIT
// Hardware smoke test (ctest label "hw"). Skips (exit 77) when no IMX296 is
// present, e.g. when booted from the "primary" entry. For each camera, then
// both at once: frames at the requested rate with no drops or VI errors,
// correct pixel layout, complete rows, and a control round trip.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "imx296/camera.h"
#include "imx296/pixel.h"

namespace im = gscam::imx296;
using gscam::HostClock;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++failures;
}

struct Capture {
  std::mutex mu;
  std::vector<int64_t> stamps_ns;
  std::vector<double> latency_ms;  ///< Dequeue minus timestamp.
  size_t layout_bad = 0;
  size_t zero_words = 0;
  size_t checked_frames = 0;
  std::vector<std::string> events;
};

/// Streams @p seconds and fills @p cap. Checks the content of every 10th
/// frame (a full-frame scan costs about 1 ms).
bool Stream(im::Imx296Camera& cam, Capture& cap, double seconds,
            const im::Controls& controls) {
  im::StreamConfig cfg;
  cfg.controls = controls;
  cfg.on_event = [&](const std::string& e) {
    std::lock_guard<std::mutex> l(cap.mu);
    cap.events.push_back(e);
  };
  cfg.on_frame = [&](const im::Frame& f) {
    std::lock_guard<std::mutex> l(cap.mu);
    cap.stamps_ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                f.timestamp.time_since_epoch()).count());
    cap.latency_ms.push_back(
        std::chrono::duration<double, std::milli>(f.host_time - f.timestamp).count());
    if (cap.stamps_ns.size() % 10 == 1) {
      cap.layout_bad +=
          im::CountLayoutViolations(f.data, f.width, f.height, f.stride_bytes);
      for (int y = 0; y < f.height; ++y) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(
            reinterpret_cast<const uint8_t*>(f.data) + size_t(y) * f.stride_bytes);
        cap.zero_words += std::count(row, row + f.width, uint16_t{0});
      }
      ++cap.checked_frames;
    }
  };
  const auto r = cam.StartStreaming(cfg);
  if (!r.ok) {
    std::printf("    start: %s\n", r.error.c_str());
    return false;
  }
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  cam.StopStreaming();
  return true;
}

double MeanFps(const std::vector<int64_t>& ns, size_t skip) {
  if (ns.size() < skip + 2) return 0;
  return double(ns.size() - skip - 1) * 1e9 / double(ns.back() - ns[skip]);
}

void CheckCapture(const char* label, im::Imx296Camera& cam, Capture& cap,
                  double fps_want, size_t min_frames) {
  const std::string p = std::string(label) + ": ";
  const auto& s = cam.stats();
  const double fps = MeanFps(cap.stamps_ns, 2);
  std::printf("    %s%zu frames, %.3f fps, dropped %llu, missed %llu, VI errors "
              "%llu\n",
              p.c_str(), cap.stamps_ns.size(), fps, (unsigned long long)s.dropped,
              (unsigned long long)s.missed, (unsigned long long)s.error_frames);
  for (const auto& e : cap.events) std::printf("    event: %s\n", e.c_str());
  Check(cap.stamps_ns.size() >= min_frames,
        p + "at least " + std::to_string(min_frames) + " frames");
  Check(std::fabs(fps - fps_want) < fps_want * 0.005,
        p + "frame rate within 0.5% of " + std::to_string(fps_want));
  Check(s.dropped == 0 && s.missed == 0 && s.error_frames == 0 && s.stalls == 0,
        p + "no dropped, missed or VI-error frames, no stalls");
  Check(cap.layout_bad == 0, p + "pixel layout (v << 6 | v >> 4) holds");
  // Timestamp = start of frame on CLOCK_MONOTONIC, so a frame is dequeued
  // one readout (~16.1 ms) later. Checks the counter-to-monotonic conversion.
  std::vector<double> lat = cap.latency_ms;
  std::sort(lat.begin(), lat.end());
  const double lat50 = lat.empty() ? 0 : lat[lat.size() / 2];
  std::printf("    %smedian latency (dequeue - timestamp) %.2f ms\n", p.c_str(), lat50);
  Check(lat50 > 15.0 && lat50 < 25.0,
        p + "timestamp is start of frame on CLOCK_MONOTONIC (latency 15-25 ms)");
  // An unaligned stride zeroes 16 pixels per odd row (0.55% of the frame);
  // the black level (~60) keeps real pixels above 0.
  const double zero_frac =
      cap.checked_frames ? double(cap.zero_words) /
                               (double(cap.checked_frames) * cam.format().width *
                                cam.format().height)
                         : 1;
  Check(zero_frac < 1e-4, p + "no zeroed pixels (complete rows)");
}

}  // namespace

int main() {
  const auto nodes = im::FindCameras();
  if (nodes.empty()) {
    std::printf("SKIP: no IMX296 camera (boot the imx296 entry; see "
                "docs/install.md)\n");
    return 77;
  }
  std::vector<std::unique_ptr<im::Imx296Camera>> cams;
  for (const auto& n : nodes) {
    std::string err;
    auto cam = im::Imx296Camera::Open(n, &err);
    Check(cam != nullptr, std::string(im::PortName(n.port)) + " " + n.video +
                              " opens" + (cam ? "" : ": " + err));
    if (!cam) continue;
    Check(cam->format().stride_bytes % 64 == 0 &&
              cam->format().width == im::kWidth &&
              cam->format().height == im::kHeight,
          "  format 1456x1088, stride " +
              std::to_string(cam->format().stride_bytes) + " (64-byte aligned)");
    cams.push_back(std::move(cam));
  }

  for (auto& cam : cams) {
    const char* port = im::PortName(cam->nodes().port);
    std::string err;
    // Control round trip (stored while not streaming).
    Check(cam->SetControl("exposure", 5000, &err) &&
              cam->GetControl("exposure").value == 5000,
          std::string(port) + ": exposure 5000 us round trip");
    Capture c60;
    if (Stream(*cam, c60, 2.0, {.gain = 0, .exposure_us = 5000, .frame_rate = 60.0}))
      CheckCapture(port, *cam, c60, 60.0, 110);
    Capture c30;
    im::Controls at30;
    at30.frame_rate = 30.0;
    if (Stream(*cam, c30, 2.0, at30))
      CheckCapture((std::string(port) + " @30").c_str(), *cam, c30, 30.0, 55);
    cam->SetControls({.gain = 0, .exposure_us = 10000, .frame_rate = 60.0}, &err);
  }

  if (cams.size() == 2) {
    Capture c[2];
    std::thread t([&] { Stream(*cams[1], c[1], 2.0, {}); });
    Stream(*cams[0], c[0], 2.0, {});
    t.join();
    CheckCapture("both, CAM0", *cams[0], c[0], 60.0, 110);
    CheckCapture("both, CAM1", *cams[1], c[1], 60.0, 110);
  }

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
