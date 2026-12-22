// SPDX-License-Identifier: MIT
// Hardware smoke test (ctest label "hw"). Skips (exit 77) when no IMX296 is
// present, e.g. when booted from the "primary" entry. For each camera, then
// both at once: frames at the requested rate with no drops or VI errors,
// correct pixel layout, complete rows, a control round trip, and that gain
// and exposure written together take effect on the same frame (needs a lit
// scene; skipped when it is too dark).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296/pixel.h"

namespace im = jetson_imx296::imx296;
using jetson_imx296::HostClock;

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

/// Exposure request (us) for exactly @p lines: 14.815 us lines + 14.26 us.
int64_t RequestForLines(int lines) {
  return std::llround(lines * 1100 * 1e6 / 74.25e6 + 14.26);
}

/// Gain +6 dB with exposure halved, written together from a frame callback
/// (SetControls uses the driver's group hold): every following frame keeps
/// the same level. A frame with one change and not the other is off by
/// +93% or -50%. Returns false when the scene is too dark to tell.
bool CheckAtomicControls(im::Imx296Camera& cam, const char* port) {
  constexpr double kBlack = 60;
  struct Shared {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::pair<uint32_t, double>> means;  // (sequence, mean)
    std::function<void()> action;
    uint32_t action_seq = 0;
  } sh;
  im::StreamConfig cfg;
  cfg.controls = {.gain = 60, .exposure_us = 2000, .frame_rate = 60.0};
  cfg.on_frame = [&](const im::Frame& f) {
    std::function<void()> act;
    {
      std::lock_guard<std::mutex> l(sh.mu);
      act = std::move(sh.action);
      sh.action = nullptr;
    }
    if (act) act();
    double sum = 0;
    size_t n = 0;
    for (int y = 0; y < f.height; y += 8) {
      const uint16_t* row = reinterpret_cast<const uint16_t*>(
          reinterpret_cast<const uint8_t*>(f.data) + size_t(y) * f.stride_bytes);
      for (int x = 0; x < f.width; x += 8, ++n) sum += row[x] >> 6;
    }
    std::lock_guard<std::mutex> l(sh.mu);
    if (act) sh.action_seq = f.sequence;
    sh.means.push_back({f.sequence, sum / n});
    sh.cv.notify_all();
  };
  const auto wait_frames = [&](size_t count) {
    std::unique_lock<std::mutex> l(sh.mu);
    const size_t target = sh.means.size() + count;
    return sh.cv.wait_for(l, std::chrono::seconds(2), [&] { return sh.means.size() >= target; });
  };
  const auto mean_last = [&](size_t count) {
    std::lock_guard<std::mutex> l(sh.mu);
    double m = 0;
    for (size_t i = sh.means.size() - count; i < sh.means.size(); ++i) m += sh.means[i].second;
    return m / count;
  };
  if (!cam.StartStreaming(cfg).ok) return false;
  wait_frames(10);
  // Pick 2L lines at +6 dB for ~150 counts above black (at most 400 lines).
  const double per_us = std::max(1e-6, (mean_last(4) - kBlack) / 2000.0);
  const int two_l =
      2 * std::clamp(int(std::lround(150 / per_us / 14.815 / 2)), 2, 200);
  bool ok_scene = true;
  std::vector<double> worst;
  {
    std::string err;
    cam.SetControls({.gain = 60, .exposure_us = RequestForLines(two_l), .frame_rate = {}}, &err);
    wait_frames(8);
    if (mean_last(4) - kBlack < 20) ok_scene = false;  // too dark: skip
  }
  for (int r = 0; ok_scene && r < 8; ++r) {
    const bool to_b = r % 2 == 0;
    {
      std::lock_guard<std::mutex> l(sh.mu);
      sh.action_seq = 0;
      sh.action = [&cam, to_b, two_l] {
        std::string err;
        cam.SetControls({.gain = to_b ? 120 : 60,
                         .exposure_us = RequestForLines(to_b ? two_l / 2 : two_l),
                         .frame_rate = {}},
                        &err);
      };
    }
    wait_frames(8);
    std::lock_guard<std::mutex> l(sh.mu);
    const uint32_t n = sh.action_seq;
    double before = 0, w = 0;
    int nb = 0;
    for (const auto& [seq, m] : sh.means)
      if (seq + 3 > n && seq <= n) before += m, ++nb;
    before /= std::max(1, nb);
    for (const auto& [seq, m] : sh.means)
      if (seq > n && seq <= n + 5) w = std::max(w, std::fabs((m - before) / (before - kBlack)));
    worst.push_back(w);
  }
  cam.StopStreaming();
  if (!ok_scene) {
    std::printf("    %s: scene too dark for the gain/exposure frame check, skipped\n", port);
    return false;
  }
  const double w = *std::max_element(worst.begin(), worst.end());
  std::printf("    %s: gain +6 dB with exposure / 2 (%d <-> %d lines): worst frame %.1f%% off\n",
              port, two_l, two_l / 2, 100 * w);
  Check(w < 0.1, std::string(port) + ": gain and exposure written together land on one frame");
  return true;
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
    CheckAtomicControls(*cam, port);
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
