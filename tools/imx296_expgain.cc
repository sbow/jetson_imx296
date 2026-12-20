// SPDX-License-Identifier: MIT
/// @file imx296_expgain.cc
/// @brief Exposure and gain characterization on a fixed, lit scene.
///
/// usage: imx296_expgain [--port 0|1] [--fps F] [--frames N] [--report FILE]
///                       [--csv FILE] [--skip-latency] [--latency-only]
///                       [--verbose]
///
/// Needs a still scene and steady lighting; no lens cap. For each camera:
///  1. flicker: frame-to-frame variation of the mean at 1 ms exposure.
///     Measurements run at --fps (default 57) so that mains flicker
///     (100/120 Hz) sweeps through all phases and averages out; at exactly
///     60 fps its phase would freeze and bias short exposures.
///  2. exposure linearity at gains 0, 12 and 24 dB: mean signal against the
///     driver's effective exposure (lines x 14.815 us + 14.26 us).
///  3. black level and exposure offset: per gain, signal = a + b x lines;
///     a = black + (b / line) x t0, so a against b / line over the gains
///     gives the black level (intercept) and t0 (slope).
///  4. gain: the slope between two exposures (black cancels) compared
///     between settings measured with the SAME pair of line counts (the
///     response at a few lines differs slightly from long exposures).
///     Coarse settings are chained in 3 dB steps from 0; fine settings are
///     compared with the nearest coarse one.
///  5. latency: which frame an exposure or gain change written from a frame
///     callback lands on, the write time after the frame's start (timestamp)
///     that decides it, and whether a frame is split (top and bottom halves
///     at different levels), with GAINDLY 0x08 (immediate, the driver's) and
///     0x09 (latched at frame start). Then gain +6 dB and exposure halved in
///     one write: any frame off the constant level got one change without
///     the other. GAINDLY is written over /dev/i2c-N while streaming; the
///     driver restores its value at the next stream start.
/// Means are over a 4x4-subsampled mask of pixels that stay below 900 at
/// the brightest setting used.

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "imx296/camera.h"
#include "imx296/pair.h"
#include "imx296_timing.h"

namespace im = gscam::imx296;

namespace {

constexpr double kLineUs = IMX296_HMAX_DEFAULT * 1e6 / double(IMX296_OP_CLK_HZ);
constexpr double kOffsetUs = IMX296_EXPOSURE_OFFSET_PS / 1e6;
constexpr int kSub = 4;  // Mask subsampling.

/// Exposure the driver programs for a request: whole lines plus the offset.
int Lines(int64_t exposure_us, int vmax) {
  return int(imx296_exposure_lines(uint64_t(exposure_us), uint32_t(vmax),
                                   IMX296_HMAX_DEFAULT));
}
/// The request (us) that gives exactly @p lines.
int64_t RequestForLines(int lines) {
  return std::llround(lines * kLineUs + kOffsetUs);
}

struct FrameStat {
  uint32_t seq;
  double mean, top, bottom;
  double clipped;  ///< Fraction of mask pixels at 0 or 1023.
};

/// Streams one camera continuously and keeps per-frame statistics over the
/// mask; lets the main thread change controls and wait for frames.
class Session {
 public:
  Session(im::Imx296Camera* cam) : cam_(cam) {}

  bool Start(double fps, std::string* err) {
    im::StreamConfig cfg;
    cfg.controls.frame_rate = fps;
    cfg.on_frame = [this](const im::Frame& f) { OnFrame(f); };
    cfg.on_event = [](const std::string& e) { std::printf("  event: %s\n", e.c_str()); };
    const auto r = cam_->StartStreaming(cfg);
    if (!r.ok) *err = r.error;
    return r.ok;
  }
  void Stop() { cam_->StopStreaming(); }

  /// Builds the mask from the next frame: pixels below @p limit.
  void BuildMask(int limit) {
    std::unique_lock<std::mutex> l(mu_);
    mask_limit_ = limit;
    mask_.clear();
    cv_.wait(l, [&] { return !mask_.empty(); });
  }
  size_t MaskSize() const { return mask_n_; }

  /// Sets controls, waits for them to take effect, averages @p n frames.
  /// Returns the mean and fills the frame-to-frame sd.
  double Measure(const im::Controls& c, int n, double* sd = nullptr, double* clipped = nullptr) {
    std::string err;
    cam_->SetControls(c, &err);
    const uint32_t from = WaitSeq(LastSeq() + 6);
    WaitSeq(from + n);
    std::lock_guard<std::mutex> l(mu_);
    std::vector<double> v;
    double clip = 0;
    for (const auto& s : stats_)
      if (s.seq > from && s.seq <= from + uint32_t(n)) {
        v.push_back(s.mean);
        clip = std::max(clip, s.clipped);
      }
    if (clipped) *clipped = clip;
    double m = 0, q = 0;
    for (double x : v) m += x;
    m /= std::max<size_t>(1, v.size());
    for (double x : v) q += (x - m) * (x - m);
    if (sd) *sd = std::sqrt(q / std::max<size_t>(1, v.size()));
    return m;
  }

  /// Arms a callback action: in the callback of the next frame, run @p fn
  /// (e.g. a control write). Returns that frame's sequence; @p write_us gets
  /// the time of the write after the frame's start of frame.
  uint32_t ActInCallback(std::function<void()> fn, double* write_us, double* call_us) {
    std::unique_lock<std::mutex> l(mu_);
    action_ = std::move(fn);
    action_seq_ = 0;
    cv_.wait(l, [&] { return action_seq_ != 0; });
    *write_us = action_write_us_;
    *call_us = action_call_us_;
    return action_seq_;
  }

  uint32_t LastSeq() {
    std::lock_guard<std::mutex> l(mu_);
    return stats_.empty() ? 0 : stats_.back().seq;
  }
  uint32_t WaitSeq(uint32_t seq) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [&] { return !stats_.empty() && stats_.back().seq >= seq; });
    return stats_.back().seq;
  }
  std::vector<FrameStat> Stats(uint32_t from, uint32_t to) {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<FrameStat> out;
    for (const auto& s : stats_)
      if (s.seq >= from && s.seq <= to) out.push_back(s);
    return out;
  }

 private:
  void OnFrame(const im::Frame& f) {
    std::function<void()> act;
    {
      std::lock_guard<std::mutex> l(mu_);
      if (mask_.empty() && mask_limit_ > 0) {
        mask_.assign(size_t(f.height / kSub) * (f.width / kSub), 0);
        mask_n_ = 0;
        for (int y = 0; y < f.height / kSub; ++y) {
          const uint16_t* r = Row(f, y * kSub);
          for (int x = 0; x < f.width / kSub; ++x)
            if ((r[x * kSub] >> 6) < mask_limit_) {
              mask_[size_t(y) * (f.width / kSub) + x] = 1;
              ++mask_n_;
            }
        }
        cv_.notify_all();
      }
      if (action_) {
        act = std::move(action_);
        action_ = nullptr;
      }
    }
    double write_us = 0, call_us = 0;
    if (act) {
      write_us = std::chrono::duration<double, std::micro>(gscam::HostClock::now() - f.timestamp)
                     .count();
      const auto t0 = gscam::HostClock::now();
      act();  // Outside the lock: may do an ioctl.
      call_us = std::chrono::duration<double, std::micro>(gscam::HostClock::now() - t0).count();
    }
    FrameStat s{f.sequence, 0, 0, 0, 0};
    double sum[2] = {0, 0};
    size_t cnt[2] = {0, 0}, clip = 0;
    const int rows = f.height / kSub, cols = f.width / kSub;
    for (int y = 0; y < rows; ++y) {
      const uint16_t* r = Row(f, y * kSub);
      const int half = y < rows / 2 ? 0 : 1;
      for (int x = 0; x < cols; ++x)
        if (mask_.empty() || mask_[size_t(y) * cols + x]) {
          const int v = r[x * kSub] >> 6;
          sum[half] += v;
          ++cnt[half];
          clip += v == 0 || v >= 1023;
        }
    }
    s.top = sum[0] / std::max<size_t>(1, cnt[0]);
    s.bottom = sum[1] / std::max<size_t>(1, cnt[1]);
    s.mean = (sum[0] + sum[1]) / std::max<size_t>(1, cnt[0] + cnt[1]);
    s.clipped = double(clip) / std::max<size_t>(1, cnt[0] + cnt[1]);
    std::lock_guard<std::mutex> l(mu_);
    if (act) {
      action_seq_ = f.sequence;
      action_write_us_ = write_us;
      action_call_us_ = call_us;
    }
    stats_.push_back(s);
    if (stats_.size() > 4000) stats_.erase(stats_.begin(), stats_.begin() + 1000);
    cv_.notify_all();
  }
  static const uint16_t* Row(const im::Frame& f, int y) {
    return reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(f.data) +
                                             size_t(y) * f.stride_bytes);
  }

  im::Imx296Camera* cam_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::vector<FrameStat> stats_;
  std::vector<uint8_t> mask_;
  size_t mask_n_ = 0;
  int mask_limit_ = 0;
  std::function<void()> action_;
  uint32_t action_seq_ = 0;
  double action_write_us_ = 0;
  double action_call_us_ = 0;
};

bool I2cWrite(int bus, uint16_t reg, uint8_t val) {
  const std::string path = "/dev/i2c-" + std::to_string(bus);
  const int fd = open(path.c_str(), O_RDWR);
  if (fd < 0) return false;
  bool ok = ioctl(fd, I2C_SLAVE_FORCE, 0x1a) == 0;
  const uint8_t buf[3] = {uint8_t(reg >> 8), uint8_t(reg & 0xff), val};
  ok = ok && write(fd, buf, 3) == 3;
  close(fd);
  return ok;
}

int I2cRead(int bus, uint16_t reg) {
  const std::string path = "/dev/i2c-" + std::to_string(bus);
  const int fd = open(path.c_str(), O_RDWR);
  if (fd < 0) return -1;
  uint8_t addr[2] = {uint8_t(reg >> 8), uint8_t(reg & 0xff)}, val = 0;
  const bool ok = ioctl(fd, I2C_SLAVE_FORCE, 0x1a) == 0 && write(fd, addr, 2) == 2 &&
                  read(fd, &val, 1) == 1;
  close(fd);
  return ok ? val : -1;
}

struct Report {
  FILE* f = nullptr;
  void Printf(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
  }
};

double Mean(const std::vector<double>& v) {
  double m = 0;
  for (double x : v) m += x;
  return v.empty() ? 0 : m / v.size();
}

/// Step response: alternately writes setting A and B from a frame callback
/// and reports, for frames k = 1..5 after the writing callback's frame n,
/// the level relative to the step. Normal mode: fraction of the step
/// (0 = old, 1 = new). Compensated mode (@p black > 0): the step should
/// leave the level unchanged; reports (x - before) / (before - black).
bool verbose = false;
bool latency_only = false;

void StepResponse(Session& s, const char* label, std::function<void(bool)> set_b,
                  int repeats, Report& rep, const std::string& key, double black = 0) {
  struct Trial {
    bool to_b;
    double write_us, call_us, k1, k2, k3, k2top, k2bottom;
  };
  std::vector<Trial> trials;
  const bool comp = black > 0;
  set_b(false);
  s.WaitSeq(s.LastSeq() + 8);
  std::vector<double> frac[5], ftop[5], fbot[5];
  std::vector<std::pair<double, int>> landing;  // (write us after SOF, k)
  bool b = false;
  for (int r = 0; r < repeats; ++r) {
    b = !b;
    const bool target = b;
    double write_us = 0, call_us = 0;
    const uint32_t n = s.ActInCallback([&, target] { set_b(target); }, &write_us, &call_us);
    s.WaitSeq(n + 8);
    const auto st = s.Stats(n - 2, n + 7);
    if (st.size() < 10) continue;
    const double before = (st[0].mean + st[1].mean + st[2].mean) / 3;
    const double after = (st[8].mean + st[9].mean) / 2;
    const double btop = (st[0].top + st[1].top + st[2].top) / 3,
                 atop = (st[8].top + st[9].top) / 2;
    const double bbot = (st[0].bottom + st[1].bottom + st[2].bottom) / 3,
                 abot = (st[8].bottom + st[9].bottom) / 2;
    int land = 0;
    for (int k = 0; k < 5; ++k) {
      const auto& x = st[3 + k];  // frame n + 1 + k
      if (comp) {
        frac[k].push_back((x.mean - before) / (before - black));
        ftop[k].push_back((x.top - btop) / (btop - black));
        fbot[k].push_back((x.bottom - bbot) / (bbot - black));
      } else {
        frac[k].push_back((x.mean - before) / (after - before));
        ftop[k].push_back((x.top - btop) / (atop - btop));
        fbot[k].push_back((x.bottom - bbot) / (abot - bbot));
        if (!land && frac[k].back() > 0.5) land = k + 1;
      }
    }
    if (!comp) landing.push_back({write_us, land});
    if (verbose) {
      std::printf("     trial %2d %s write %.0f us after SOF, call %.0f us:", r, target ? "A->B" : "B->A",
                  write_us, call_us);
      for (int k = 0; k < 3; ++k)
        std::printf("  n+%d %6.3f (top %6.3f bottom %6.3f)", k + 1, frac[k].back(), ftop[k].back(),
                    fbot[k].back());
      std::printf("\n");
    }
    trials.push_back({target, write_us, call_us, frac[0].back(), frac[1].back(), frac[2].back(),
                      ftop[1].back(), fbot[1].back()});
  }
  if (comp)
    std::printf("  %s: (frame - before) / (before - black) in frame n+k; 0 = no glitch\n",
                label);
  else
    std::printf("  %s: fraction of the step seen in frame n+k (n = writing callback)\n",
                label);
  std::printf("     k   frame (mean, min..max)       top half   bottom half\n");
  rep.Printf("\n[%s]\n", key.c_str());
  for (int k = 0; k < 5; ++k) {
    if (frac[k].empty()) continue;
    const auto [mn, mx] = std::minmax_element(frac[k].begin(), frac[k].end());
    std::printf("    +%d   %6.3f (%6.3f..%6.3f)       %6.3f     %6.3f\n", k + 1, Mean(frac[k]),
                *mn, *mx, Mean(ftop[k]), Mean(fbot[k]));
    rep.Printf("k%d = { frame = %.4f, min = %.4f, max = %.4f, top = %.4f, bottom = %.4f }\n",
               k + 1, Mean(frac[k]), *mn, *mx, Mean(ftop[k]), Mean(fbot[k]));
  }
  rep.Printf("trials = [  # [to_b, write us after SOF, call us, n+1, n+2, n+3, n+2 top, n+2 bottom]\n");
  for (const auto& t : trials)
    rep.Printf("  [%s, %.1f, %.1f, %.4f, %.4f, %.4f, %.4f, %.4f],\n", t.to_b ? "true" : "false",
               t.write_us, t.call_us, t.k1, t.k2, t.k3, t.k2top, t.k2bottom);
  rep.Printf("]\n");
  if (!landing.empty()) {
    std::sort(landing.begin(), landing.end());
    std::printf("     landing frame by write time after SOF (us):");
    for (const auto& [us, k] : landing) std::printf(" %.0f:n+%d", us, k);
    std::printf("\n");
    const int kmin = std::min_element(landing.begin(), landing.end(),
                                      [](auto& a, auto& c) { return a.second < c.second; })
                         ->second;
    double last_early = -1, first_late = -1;
    for (const auto& [us, k] : landing) {
      if (k == kmin) last_early = us;
      if (k > kmin && first_late < 0) first_late = us;
    }
    rep.Printf("landing = [");
    for (size_t i = 0; i < landing.size(); ++i)
      rep.Printf("%s[%.1f, %d]", i ? ", " : "", landing[i].first, landing[i].second);
    rep.Printf("]  # [write us after SOF, k]\nearliest_k = %d\nlast_write_us_landing_earliest = %.1f\n"
               "first_write_us_landing_later = %.1f\n",
               kmin, last_early, first_late);
  }
}

int RunCamera(int port, double fps, int frames, bool latency, Report& rep, FILE* csv) {
  std::string err;
  auto cam = im::Imx296Camera::OpenPort(port, &err);
  if (!cam) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  const int vmax = int(imx296_vmax_for_ufps(uint64_t(std::llround(fps * 1e6)),
                                            IMX296_HMAX_DEFAULT, IMX296_HEIGHT));
  std::printf("\n=== %s (%s), %.2f fps (VMAX %d), %d frames per point\n",
              im::PortName(port), cam->nodes().video.c_str(), fps, vmax, frames);
  rep.Printf("\n# ---------------- %s\n[%s]\nfps = %.3f\nvmax = %d\nframes_per_point = %d\n",
             im::PortName(port), im::PortName(port), fps, vmax, frames);
  Session s(cam.get());
  if (!s.Start(fps, &err)) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  // Reference: gain 0 at a mid exposure; find the exposure where the mask
  // mean is ~300 (the brightest level used below) and mask pixels < 900.
  double k0 = 0;  // counts per us above black at gain 0, rough
  {
    im::Controls c;
    c.gain = 0;
    c.exposure_us = 2000;
    const double m = s.Measure(c, 8);
    k0 = std::max(1e-4, (m - 60) / 2000.0);
  }
  const auto exposure_for = [&](double counts, int gain_db10) {
    const double g = std::pow(10.0, gain_db10 / 200.0);
    return std::clamp<int64_t>(std::llround(counts / (k0 * g)), 30, 15000);
  };
  {
    im::Controls c;
    c.gain = 0;
    c.exposure_us = exposure_for(300, 0);
    s.Measure(c, 2);
    s.BuildMask(900);
  }
  std::printf("  mask: %zu of %d subsampled pixels below 900 at ~300 counts mean\n",
              s.MaskSize(), (im::kWidth / kSub) * (im::kHeight / kSub));

  double black = 60;  // Replaced by the fit in section 3.
  if (!latency_only) {
    // 1. Flicker.
    {
      im::Controls c;
      c.exposure_us = 1000;
      c.gain = std::clamp<int64_t>(
          std::llround(200 * std::log10(std::max(1.0, 150 / (k0 * 1000.0)))), 0, 480);
      double sd60 = 0, sd = 0;
      const double m = s.Measure(c, frames, &sd);
      // Same at 60 fps, where flicker phase freezes.
      im::Controls c60 = c;
      c60.frame_rate = 60.0;
      const double m60 = s.Measure(c60, frames, &sd60);
      im::Controls back;
      back.frame_rate = fps;
      s.Measure(back, 2);
      std::printf("  flicker, 1 ms at gain %.1f dB: %.2f fps mean %.2f sd %.3f; 60 fps mean "
                  "%.2f sd %.3f\n",
                  *c.gain / 10.0, fps, m, sd, m60, sd60);
      rep.Printf("flicker_1ms = { gain_db10 = %lld, fps = %.2f, mean = %.3f, sd = %.4f, "
                 "mean_60fps = %.3f, sd_60fps = %.4f }\n",
                 (long long)*c.gain, fps, m, sd, m60, sd60);
    }

    // 2 + 3. Exposure linearity per gain.
    const int gains[3] = {0, 120, 240};
    double fit_a[3], fit_b[3];
    rep.Printf("\n[%s.exposure]\n# per gain: signal = a + b * lines; t_eff = lines * %.4f + %.2f us\n",
               im::PortName(port), kLineUs, kOffsetUs);
    // CSV: exposure rows value = mean, extra = sd; gain rows lines = hi, value = measured dB, extra = lo.
    if (csv) std::fprintf(csv, "port,test,gain_db10,lines,exposure_us,value,extra\n");
    for (int gi = 0; gi < 3; ++gi) {
      const int g = gains[gi];
      const int max_lines = std::max(4, int(Lines(exposure_for(300, g), vmax)));
      std::vector<int> ls;
      for (int l : {1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512,
                    768, 1024})
        if (l <= max_lines && l < vmax) ls.push_back(l);
      std::vector<double> x, y;
      std::printf("  gain %4.1f dB: lines", g / 10.0);
      for (int l : ls) {
        im::Controls c;
        c.gain = g;
        c.exposure_us = RequestForLines(l);
        double sd = 0;
        const double m = s.Measure(c, frames, &sd);
        x.push_back(l);
        y.push_back(m);
        std::printf(" %d:%.1f", l, m);
        if (csv)
          std::fprintf(csv, "%d,exposure,%d,%d,%.3f,%.4f,%.4f\n", port, g, l,
                       l * kLineUs + kOffsetUs, m, sd);
      }
      const auto fit = im::FitLine(x, y);
      fit_a[gi] = fit.intercept;
      fit_b[gi] = fit.slope;
      double worst = 0;
      for (size_t i = 0; i < x.size(); ++i) {
        const double pred = fit.intercept + fit.slope * x[i];
        const double signal = pred - fit.intercept;
        // Relative error vs signal above the intercept; skip tiny signals.
        if (signal > 5) worst = std::max(worst, std::fabs(y[i] - pred) / signal);
      }
      std::printf("\n     fit: a = %.3f, b = %.4f counts/line, residual sd %.3f, worst "
                  "|error| %.2f%% of signal (signals > 5 counts)\n",
                  fit.intercept, fit.slope, fit.residual_sd, worst * 100);
      rep.Printf("gain_%d = { a = %.4f, b_per_line = %.5f, residual_sd = %.4f, "
                 "worst_rel_error = %.5f, lines_max = %d }\n",
                 g, fit.intercept, fit.slope, fit.residual_sd, worst, ls.back());
    }
    {
      // a = black + (b / line) * t0  ->  regress a on b / line.
      std::vector<double> xs, ys;
      for (int gi = 0; gi < 3; ++gi) {
        xs.push_back(fit_b[gi] / kLineUs);
        ys.push_back(fit_a[gi]);
      }
      const auto f = im::FitLine(xs, ys);
      std::printf("  black level %.2f counts, exposure offset t0 %.2f us (driver assumes "
                  "%.2f), residual %.3f\n",
                  f.intercept, f.slope, kOffsetUs, f.residual_sd);
      rep.Printf("black_level = %.3f\nexposure_offset_us = %.3f\noffset_fit_residual = %.4f\n",
                 f.intercept, f.slope, f.residual_sd);
      black = f.intercept;
    }

    // 4. Gain.
    {
      double last_m_hi = 0, last_clip = 0;
      const auto slope_at = [&](int g, int l_lo, int l_hi) {
        im::Controls c;
        c.gain = g;
        c.exposure_us = RequestForLines(l_hi);
        double clip_hi = 0, clip_lo = 0;
        const double m_hi = s.Measure(c, frames, nullptr, &clip_hi);
        c.exposure_us = RequestForLines(l_lo);
        const double m_lo = s.Measure(c, frames, nullptr, &clip_lo);
        last_m_hi = m_hi;
        last_clip = std::max(clip_hi, clip_lo);
        return (m_hi - m_lo) / double(l_hi - l_lo);
      };
      // Clipped pixels (noise below 0 at high gain, or saturation) bias the
      // means; a point is valid when at most this fraction of the mask clips.
      constexpr double kMaxClipped = 0.002;
      // The line pair for a gain: top at ~300 counts, bottom a quarter of it.
      const auto pair_for = [&](int g) {
        const int hi = std::max(4, Lines(exposure_for(300, g), vmax));
        return std::make_pair(std::max(1, hi / 4), hi);
      };
      rep.Printf("\n[%s.gain]\n# measured dB: slopes between two exposures compared at the same "
                 "line pair; coarse settings chained from 0\n",
                 im::PortName(port));
      std::printf("  gain, coarse chain (setting -> measured dB, error; lines):\n   ");
      std::vector<std::pair<int, double>> coarse = {{0, 0.0}};
      for (int g = 30; g <= 480; g += 30) {
        const int prev = coarse.back().first;
        const auto [lo, hi] = pair_for(g);
        const double sg = slope_at(g, lo, hi);
        const double m_hi = last_m_hi, clip = last_clip;
        const double ratio = sg / slope_at(prev, lo, hi);
        const double db = coarse.back().second + 20 * std::log10(ratio);
        coarse.push_back({g, db});
        const bool valid = clip <= kMaxClipped;
        std::printf(" %d:%.2f(%+.2f;%d-%d%s)", g, db, db - g / 10.0, lo, hi,
                    valid ? "" : ";CLIPPED");
        rep.Printf("g%d = { measured_db = %.4f, error_db = %.4f, lines = [%d, %d], step_db = %.4f, "
                   "mean_hi = %.1f, clipped = %.4f, valid = %s }\n",
                   g, db, db - g / 10.0, lo, hi, 20 * std::log10(ratio), m_hi, clip,
                   valid ? "true" : "false");
        if (csv)
          std::fprintf(csv, "%d,gain,%d,%d,%.3f,%.5f,%d\n", port, g, hi, hi * kLineUs + kOffsetUs, db, lo);
      }
      std::printf("\n  gain, fine steps against an anchor:\n   ");
      for (int anchor : {0, 240}) {
        const auto [lo, hi] = pair_for(anchor + 10);
        const double s0 = slope_at(anchor, lo, hi);
        double anchor_db = 0;
        for (const auto& [g, db] : coarse)
          if (g == anchor) anchor_db = db;
        for (int d : {1, 2, 3, 5, 10}) {
          const int g = anchor + d;
          const double db = anchor_db + 20 * std::log10(slope_at(g, lo, hi) / s0);
          std::printf(" %d:%.3f(step %+.3f)", g, db, db - anchor_db);
          rep.Printf("g%d = { measured_db = %.4f, error_db = %.4f, step_from_%d_db = %.4f }\n", g,
                     db, db - g / 10.0, anchor, db - anchor_db);
        }
      }
      std::printf("\n");
    }
  }

  // 5. Latency of control changes.
  if (latency) {
    const int bus = cam->nodes().i2c_bus;
    const int gaindly_driver = I2cRead(bus, 0x3212);
    std::printf("  GAINDLY as set by the driver: 0x%02x\n", gaindly_driver);
    rep.Printf("\n[%s.latency]\ngaindly_driver = %d\ngroup_hold = %s\n", im::PortName(port),
               gaindly_driver, cam->FindControl("group_hold") ? "true" : "false");
    // Exposure step 1:2 at gain 0.
    const int64_t e1 = RequestForLines(std::max(2, Lines(exposure_for(150, 0), vmax)));
    const int64_t e2 = RequestForLines(2 * Lines(e1, vmax));
    StepResponse(s, "exposure step x2 (gain 0)",
                 [&](bool b) {
                   std::string e;
                   im::Controls c;
                   c.gain = 0;
                   c.exposure_us = b ? e2 : e1;
                   cam->SetControls(c, &e);
                 },
                 24, rep, std::string(im::PortName(port)) + ".latency_exposure");
    for (uint8_t gaindly : {uint8_t(0x08), uint8_t(0x09)}) {
      const bool ok = I2cWrite(bus, 0x3212, gaindly);
      const int64_t e = RequestForLines(std::max(2, Lines(exposure_for(100, 60), vmax)));
      char label[96];
      std::snprintf(label, sizeof label, "gain step 6 dB, GAINDLY 0x%02x%s", gaindly,
                    ok ? "" : " (I2C write FAILED)");
      StepResponse(s, label,
                   [&](bool b) {
                     std::string er;
                     im::Controls c;
                     c.exposure_us = e;
                     c.gain = b ? 120 : 60;
                     cam->SetControls(c, &er);
                   },
                   12, rep,
                   std::string(im::PortName(port)) + ".latency_gain_gaindly_" +
                       (gaindly == 8 ? "08" : "09"));
    }
    for (uint8_t gaindly : {uint8_t(0x08), uint8_t(0x09)}) {
      const bool ok = I2cWrite(bus, 0x3212, gaindly);
      const int l = std::max(2, Lines(exposure_for(100, 60), vmax));
      char label[112];
      std::snprintf(label, sizeof label,
                    "gain +6 dB with exposure / 2 (%d <-> %d lines), GAINDLY 0x%02x%s", 2 * l, l,
                    gaindly, ok ? "" : " (I2C write FAILED)");
      StepResponse(s, label,
                   [&](bool b) {
                     std::string er;
                     im::Controls c;
                     c.exposure_us = RequestForLines(b ? l : 2 * l);
                     c.gain = b ? 120 : 60;
                     cam->SetControls(c, &er);
                   },
                   12, rep,
                   std::string(im::PortName(port)) + ".latency_compensated_gaindly_" +
                       (gaindly == 8 ? "08" : "09"),
                   black);
    }
    if (gaindly_driver >= 0) I2cWrite(bus, 0x3212, uint8_t(gaindly_driver));
  }
  s.Stop();
  const auto& st = cam->stats();
  std::printf("  stream: %llu frames, dropped %llu, missed %llu, VI errors %llu\n",
              (unsigned long long)st.frames, (unsigned long long)st.dropped,
              (unsigned long long)st.missed, (unsigned long long)st.error_frames);
  rep.Printf("\n[%s.stream]\nframes = %llu\ndropped = %llu\nmissed = %llu\nvi_errors = %llu\n",
             im::PortName(port), (unsigned long long)st.frames,
             (unsigned long long)st.dropped, (unsigned long long)st.missed,
             (unsigned long long)st.error_frames);
  // Leave the driver defaults for the next user.
  im::Controls d;
  d.gain = 0;
  d.exposure_us = 10000;
  d.frame_rate = 60.0;
  cam->SetControls(d, &err);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  int port = -1, frames = 48;
  double fps = 57.0;
  bool latency = true;
  std::string report_path, csv_path;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--port" && v) port = std::atoi(argv[++i]);
    else if (a == "--fps" && v) fps = std::atof(argv[++i]);
    else if (a == "--frames" && v) frames = std::atoi(argv[++i]);
    else if (a == "--report" && v) report_path = argv[++i];
    else if (a == "--csv" && v) csv_path = argv[++i];
    else if (a == "--skip-latency") latency = false;
    else if (a == "--latency-only") latency_only = true;
    else if (a == "--verbose") verbose = true;
    else {
      std::fprintf(stderr,
                   "usage: %s [--port 0|1] [--fps F] [--frames N] [--report FILE] "
                   "[--csv FILE] [--skip-latency] [--latency-only] [--verbose]\n",
                   argv[0]);
      return 2;
    }
  }
  Report rep;
  if (!report_path.empty()) {
    rep.f = std::fopen(report_path.c_str(), "w");
    rep.Printf("# imx296_expgain report (still scene, steady light, no lens cap)\n");
  }
  FILE* csv = csv_path.empty() ? nullptr : std::fopen(csv_path.c_str(), "w");
  int rc = 0;
  for (int p = 0; p < 2; ++p)
    if (port < 0 || port == p) rc |= RunCamera(p, fps, frames, latency, rep, csv);
  if (rep.f) {
    std::fclose(rep.f);
    std::printf("\nreport: %s\n", report_path.c_str());
  }
  if (csv) std::fclose(csv);
  return rc;
}
