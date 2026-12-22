// SPDX-License-Identifier: MIT
/// @file imx296_dark.cc
/// @brief Dark-frame characterization: lens capped.
///
/// usage: imx296_dark [--port 0|1] [--frames N] [--report FILE] [--csv FILE]
///                    [--skip-exposure] [--skip-auto] [--driver-check] [--verbose]
///
/// Defaults: both cameras, --frames 64 (frames per measurement point; at
/// least 4); no report or CSV file unless given. --skip-exposure and
/// --skip-auto skip sections 2 and 3.
///
/// Every statistic is over the full frame (1456 x 1088), pixel = word >> 6.
/// For each camera:
///  0. light check (servo off): the frame mean at 24 dB with the longest exposure at
///     60 fps against one line; more than a few counts means light leaks in.
///  1. gain sweep 0-48 dB in 3 dB steps at the minimum exposure (1 line),
///     N frames each:
///      - black: mean and median of the per-pixel average;
///      - temporal noise: per-pixel sd over the N frames, rms over pixels;
///        split into the frame-wide part (sd of the frame mean), the row
///        part (sd of row means about the frame mean) and the rest;
///      - DSNU: spatial sd of the per-pixel average, with the temporal part
///        (var / N) removed; row and column fixed-pattern parts;
///      - clipped samples (0 or 1023), which bias all of the above;
///      - hot pixels: average above the median by more than 2 / 5 / 20
///        counts referred to 0 dB (excess / gain), and by 6 sd of the
///        average's noise.
///     The sweep runs with the black-level servo (BLKLEVELAUTO) on and
///     again with it off.
///     Gains whose noise clips at 0 are measured again with BLKLEVEL raised
///     from 0x3c (60) to 0x100 (256): their noise and DSNU come from that
///     pass. A check at gain 0 shows how BLKLEVEL maps to counts.
///  2. dark signal against exposure at 0 and 24 dB, servo off: 1 line up to 16 ms at
///     60 fps, then 100 ms and 195 ms at 5 fps. Dark current and hot-pixel
///     growth; the black at one line is the black level with no exposure.
///  3. BLKLEVELAUTO A/B: 600-frame (10 s) series of the frame mean with the
///     automatic black-level servo on (0x01, mainline) and off (0xf0, the
///     driver's since 2026-12-20),
///     at several gains: sd, peak-to-peak, drift (second half - first),
///     and the strongest frequency
///     (60 fps sampling: above 30 Hz it aliases). BLKLEVELAUTO is written
///     over /dev/i2c-N while streaming.
///  4. the driver's own black level (controls only, no register writes):
///     BLKLEVEL read back and the median per gain, then gain steps 0 <-> 48
///     dB written from frame callbacks, to see on which frame BLKLEVEL and
///     gain land. --driver-check runs only this section.
/// Sections 0-3 measure the sensor itself: they set the servo (0x01 on,
/// 0xf0 off) and BLKLEVEL directly, writing BLKLEVEL again after every
/// control change because the driver rewrites it with each gain. At the end
/// the driver's settings are restored.
/// Sensor temperature (TMDOUT) is read at the start and end of each camera.

#include <algorithm>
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

#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296_timing.h"
#include "sensor_i2c.h"

namespace im = jetson_imx296::imx296;
using jetson_imx296::tools::I2cRead;
using jetson_imx296::tools::I2cRead16;
using jetson_imx296::tools::I2cWrite;
using jetson_imx296::tools::I2cWrite16;

namespace {

constexpr double kLineUs = IMX296_HMAX_DEFAULT * 1e6 / double(IMX296_OP_CLK_HZ);
constexpr double kOffsetUs = IMX296_EXPOSURE_OFFSET_PS / 1e6;
constexpr int kW = im::kWidth, kH = im::kHeight;
constexpr size_t kN = size_t(kW) * kH;

constexpr uint16_t kRegBlkLevelAuto = 0x3022;
constexpr uint8_t kBlkLevelAutoOn = 0x01;
constexpr uint8_t kBlkLevelAutoOff = 0xf0;  // mainline IMX296_BLKLEVELAUTO_OFF; the driver's since 2026-12-20
constexpr uint16_t kRegBlkLevel = 0x3254;
constexpr uint16_t kRegTmdCtrl = 0x301d;
constexpr uint16_t kRegTmdOut = 0x301e;

int64_t RequestForLines(int lines) { return std::llround(lines * kLineUs + kOffsetUs); }

bool verbose = false;

/// Accumulated statistics of N frames.
struct DarkStats {
  int frames = 0;
  double mean = 0, median = 0;
  double temporal = 0;        ///< rms over pixels of the per-pixel sd
  double temporal_frame = 0;  ///< sd of the frame mean
  double temporal_row = 0;    ///< rms over rows of the sd of (row mean - frame mean)
  double temporal_pixel = 0;  ///< temporal with the frame and row parts removed
  double dsnu = 0;            ///< spatial sd of the average, temporal part removed
  double fpn_row = 0, fpn_col = 0;
  double clipped = 0;         ///< fraction of samples at 0 or 1023
  /// Hot pixels: average above the median by more than 2 / 5 / 20 counts
  /// referred to 0 dB (excess / gain) and by more than 6 sd of the average's
  /// temporal noise.
  size_t hot2 = 0, hot5 = 0, hot20 = 0;
  std::vector<std::pair<int, double>> top;  ///< (pixel index, average - median)
  std::vector<double> series;               ///< frame means
};

/// Streams one camera; on request accumulates per-pixel sums over N frames.
class Session {
 public:
  explicit Session(im::Imx296Camera* cam) : cam_(cam), sum_(kN), sumsq_(kN) {}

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

  void Set(const im::Controls& c) {
    std::string err;
    if (!cam_->SetControls(c, &err)) std::printf("  SetControls: %s\n", err.c_str());
  }

  /// Frame means of @p n frames; @p fn runs in the callback of the
  /// @p at-th of them (1-based), so frame at+k is the k-th after the write.
  std::vector<double> SeriesWithAction(int n, int at, std::function<void()> fn) {
    {
      std::lock_guard<std::mutex> l(mu_);
      action_ = std::move(fn);
      action_at_ = at;
    }
    return Measure(n, true, 2).series;
  }

  /// Waits @p settle frames, then accumulates @p n frames. Full statistics
  /// unless @p series_only (frame means only, cheaper). @p gain_db10 scales
  /// the hot-pixel thresholds (see DarkStats).
  DarkStats Measure(int n, bool series_only = false, int settle = 6, int gain_db10 = 0) {
    {
      std::unique_lock<std::mutex> l(mu_);
      const uint64_t target = count_ + settle;
      cv_.wait(l, [&] { return count_ >= target; });
      std::fill(sum_.begin(), sum_.end(), 0);
      std::fill(sumsq_.begin(), sumsq_.end(), 0);
      row_sum_.assign(kH, 0);
      row_sumsq_.assign(kH, 0);
      series_.clear();
      clipped_ = 0;
      full_ = !series_only;
      want_ = n;
      got_ = 0;
      cv_.wait(l, [&] { return got_ >= want_; });
      want_ = 0;
    }
    DarkStats d;
    d.frames = n;
    d.series = series_;
    double fm = 0, fq = 0;
    for (double x : series_) fm += x;
    fm /= n;
    for (double x : series_) fq += (x - fm) * (x - fm);
    d.temporal_frame = std::sqrt(fq / std::max(1, n - 1));
    d.mean = fm;
    if (series_only) return d;

    d.clipped = double(clipped_) / (double(kN) * n);
    // Per-pixel average and temporal variance (unbiased).
    std::vector<float> avg(kN);
    double vsum = 0, msum = 0;
    for (size_t i = 0; i < kN; ++i) {
      const double m = double(sum_[i]) / n;
      avg[i] = float(m);
      msum += m;
      vsum += (double(sumsq_[i]) - double(sum_[i]) * m) / (n - 1);
    }
    const double tvar = vsum / kN;
    d.mean = msum / kN;
    d.temporal = std::sqrt(tvar);
    // Row temporal noise about the frame mean.
    double rv = 0;
    for (int y = 0; y < kH; ++y) {
      const double m = row_sum_[y] / n;
      rv += (row_sumsq_[y] - row_sum_[y] * m) / (n - 1);
    }
    rv /= kH;
    d.temporal_row = std::sqrt(rv);
    d.temporal_pixel = std::sqrt(std::max(0.0, tvar - rv - fq / std::max(1, n - 1)));
    // Spatial statistics of the average.
    double sv = 0;
    for (size_t i = 0; i < kN; ++i) sv += (avg[i] - d.mean) * (avg[i] - d.mean);
    sv /= kN - 1;
    d.dsnu = std::sqrt(std::max(0.0, sv - tvar / n));
    std::vector<double> rows(kH, 0), cols(kW, 0);
    for (int y = 0; y < kH; ++y)
      for (int x = 0; x < kW; ++x) {
        rows[y] += avg[size_t(y) * kW + x];
        cols[x] += avg[size_t(y) * kW + x];
      }
    const auto sd_of = [](std::vector<double> v, double scale) {
      double m = 0, q = 0;
      for (double& x : v) m += (x *= scale);
      m /= v.size();
      for (double x : v) q += (x - m) * (x - m);
      return std::sqrt(q / (v.size() - 1));
    };
    // Each row/column mean still carries averaged temporal noise; small.
    d.fpn_row = sd_of(rows, 1.0 / kW);
    d.fpn_col = sd_of(cols, 1.0 / kH);
    std::vector<float> sorted = avg;
    std::nth_element(sorted.begin(), sorted.begin() + kN / 2, sorted.end());
    d.median = sorted[kN / 2];
    // Hot: excess over the median referred to 0 dB (divided by the gain),
    // and at least 6 sd of the average's temporal noise.
    const double g = std::pow(10.0, gain_db10 / 200.0);
    const double floor = 6 * d.temporal / std::sqrt(double(n));
    std::vector<std::pair<int, double>> hot;
    for (size_t i = 0; i < kN; ++i) {
      const double e = avg[i] - d.median;
      if (e <= floor) continue;
      const double e0 = e / g;
      d.hot2 += e0 > 2;
      d.hot5 += e0 > 5;
      d.hot20 += e0 > 20;
      if (e0 > 5) hot.push_back({int(i), e});
    }
    std::sort(hot.begin(), hot.end(), [](auto& a, auto& b) { return a.second > b.second; });
    if (hot.size() > 10) hot.resize(10);
    d.top = hot;
    return d;
  }

 private:
  void OnFrame(const im::Frame& f) {
    std::unique_lock<std::mutex> l(mu_);
    ++count_;
    if (got_ < want_) {
      double total = 0;
      for (int y = 0; y < kH; ++y) {
        const uint16_t* r = reinterpret_cast<const uint16_t*>(
            reinterpret_cast<const uint8_t*>(f.data) + size_t(y) * f.stride_bytes);
        uint64_t rs = 0;
        if (full_) {
          uint32_t* s = &sum_[size_t(y) * kW];
          uint64_t* q = &sumsq_[size_t(y) * kW];
          for (int x = 0; x < kW; ++x) {
            const uint32_t v = r[x] >> 6;
            s[x] += v;
            q[x] += v * v;
            rs += v;
            clipped_ += v == 0 || v >= 1023;
          }
        } else {
          for (int x = 0; x < kW; ++x) rs += r[x] >> 6;
        }
        row_mean_[y] = double(rs) / kW;
        total += double(rs);
      }
      const double fm = total / double(kN);
      series_.push_back(fm);
      if (full_)
        for (int y = 0; y < kH; ++y) {
          const double e = row_mean_[y] - fm;
          row_sum_[y] += e;
          row_sumsq_[y] += e * e;
        }
      ++got_;
    }
    std::function<void()> act;
    if (action_ && got_ == action_at_) act = std::move(action_), action_ = nullptr;
    cv_.notify_all();
    l.unlock();
    if (act) act();  // e.g. a control write, from this frame's callback
  }

  im::Imx296Camera* cam_;
  std::mutex mu_;
  std::condition_variable cv_;
  uint64_t count_ = 0;
  int want_ = 0, got_ = 0;
  bool full_ = true;
  std::vector<uint32_t> sum_;
  std::vector<uint64_t> sumsq_;
  std::vector<double> row_sum_, row_sumsq_;
  double row_mean_[kH] = {};
  std::vector<double> series_;
  uint64_t clipped_ = 0;
  std::function<void()> action_;
  int action_at_ = 0;
};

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

/// Sensor temperature in C, or NaN.
double Temperature(int bus) {
  if (!I2cWrite(bus, kRegTmdCtrl, 1)) return NAN;
  const int t = I2cRead16(bus, kRegTmdOut);
  I2cWrite(bus, kRegTmdCtrl, 0);
  return t < 0 ? NAN : imx296_temp_mc(uint32_t(t)) / 1000.0;
}

/// Strongest frequency in a series sampled at @p fs: (Hz, amplitude).
std::pair<double, double> Peak(const std::vector<double>& x, double fs) {
  const size_t n = x.size();
  double m = 0;
  for (double v : x) m += v;
  m /= n;
  double best = 0, best_f = 0;
  for (size_t k = 1; k <= n / 2; ++k) {
    double re = 0, im_ = 0;
    for (size_t i = 0; i < n; ++i) {
      const double a = 2 * M_PI * double(k) * double(i) / double(n);
      re += (x[i] - m) * std::cos(a);
      im_ -= (x[i] - m) * std::sin(a);
    }
    const double amp = 2 * std::hypot(re, im_) / n;
    if (amp > best) {
      best = amp;
      best_f = double(k) * fs / double(n);
    }
  }
  return {best_f, best};
}

void PrintStats(const char* label, const DarkStats& d) {
  std::printf("  %-14s mean %7.2f median %7.2f | noise %6.2f (frame %5.2f row %5.2f pixel %6.2f)"
              " | dsnu %5.2f row %5.2f col %5.2f | clip %.4f hot %zu/%zu/%zu\n",
              label, d.mean, d.median, d.temporal, d.temporal_frame, d.temporal_row,
              d.temporal_pixel, d.dsnu, d.fpn_row, d.fpn_col, d.clipped, d.hot2, d.hot5,
              d.hot20);
}

void ReportStats(Report& rep, const std::string& key, const DarkStats& d) {
  rep.Printf("%s = { mean = %.3f, median = %.3f, noise = %.4f, noise_frame = %.4f, "
             "noise_row = %.4f, noise_pixel = %.4f, dsnu = %.4f, fpn_row = %.4f, fpn_col = %.4f, "
             "clipped = %.6f, hot2 = %zu, hot5 = %zu, hot20 = %zu }\n",
             key.c_str(), d.mean, d.median, d.temporal, d.temporal_frame, d.temporal_row,
             d.temporal_pixel, d.dsnu, d.fpn_row, d.fpn_col, d.clipped, d.hot2, d.hot5,
             d.hot20);
}

void CsvStats(FILE* csv, int port, const char* test, int gain, int blklevel, double exposure_us,
              const DarkStats& d) {
  if (!csv) return;
  std::fprintf(csv, "%d,%s,%d,%d,%.1f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.6f,%zu,%zu,%zu\n",
               port, test, gain, blklevel, exposure_us, d.mean, d.median, d.temporal,
               d.temporal_frame, d.temporal_row, d.temporal_pixel, d.dsnu, d.fpn_row, d.fpn_col,
               d.clipped, d.hot2, d.hot5, d.hot20);
}

int RunCamera(int port, int frames, bool exposure_sweep, bool auto_ab, bool driver_only, Report& rep,
              FILE* csv) {
  std::string err;
  auto cam = im::Imx296Camera::OpenPort(port, &err);
  if (!cam) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  const int bus = cam->nodes().i2c_bus;
  const char* name = im::PortName(port);
  std::printf("\n=== %s (%s, i2c-%d), %d frames per point\n", name, cam->nodes().video.c_str(),
              bus, frames);
  Session s(cam.get());
  if (!s.Start(60.0, &err)) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  im::Controls c0;
  c0.gain = 0;
  c0.exposure_us = RequestForLines(1);
  c0.frame_rate = 60.0;
  s.Set(c0);
  s.Measure(2);
  const int auto_driver = I2cRead(bus, kRegBlkLevelAuto);
  const int blk_driver = I2cRead16(bus, kRegBlkLevel);
  const double t_start = Temperature(bus);
  std::printf("  BLKLEVELAUTO 0x%02x, BLKLEVEL 0x%03x, temperature %.1f C\n", auto_driver,
              blk_driver, t_start);
  rep.Printf("\n# ---------------- %s\n[%s]\nframes_per_point = %d\nblklevelauto_driver = %d\n"
             "blklevel_driver = %d\ntemperature_start_c = %.1f\n",
             name, name, frames, auto_driver, blk_driver, t_start);

  // Sections 0-3 measure the sensor itself: servo on (0x01) or off (0xf0)
  // as each section says, and BLKLEVEL fixed at raw_blk, written after every
  // control change (the driver rewrites BLKLEVEL with each gain).
  // Sections 0 and 2 run with the servo off, so that the black level holds
  // still (section 3 shows why).
  const auto servo = [&](bool on) {
    I2cWrite(bus, kRegBlkLevelAuto, on ? kBlkLevelAutoOn : kBlkLevelAutoOff);
  };
  int raw_blk = 0x3c;
  const auto set = [&](const im::Controls& c) {
    s.Set(c);
    I2cWrite16(bus, kRegBlkLevel, uint16_t(raw_blk));
  };
  if (!driver_only) {

  // 0. Light check.
  const int max_lines_60 = int(imx296_exposure_lines(16000, 1125, IMX296_HMAX_DEFAULT));
  {
    servo(false);
    im::Controls c;
    c.gain = 240;
    c.exposure_us = RequestForLines(1);
    set(c);
    const auto a = s.Measure(16, true);
    c.exposure_us = RequestForLines(max_lines_60);
    set(c);
    const auto b = s.Measure(16, true);
    const double d = b.mean - a.mean;
    std::printf("  light check, 24 dB: 1 line %.2f, %d lines %.2f: %+.2f counts%s\n", a.mean,
                max_lines_60, b.mean, d, d > 3 ? "  <-- LIGHT LEAK? check the cap" : "");
    rep.Printf("light_check_24db = { one_line = %.3f, lines = %d, long = %.3f, diff = %.3f }  "
               "# BLKLEVELAUTO off\n",
               a.mean, max_lines_60, b.mean, d);
    servo(true);
  }
  // 1. Gain sweep, with the black-level servo on (mainline's setting) and
  // off; gains whose noise clips at 0 again with BLKLEVEL 0x100.
  if (csv)
    std::fprintf(csv, "port,test,gain_db10,blklevel,exposure_us,mean,median,noise,noise_frame,"
                      "noise_row,noise_pixel,dsnu,fpn_row,fpn_col,clipped,hot2,hot5,hot20\n");
  // Series rows (BLKLEVELAUTO A/B): blklevel = frame index, mean = frame mean.
  if (blk_driver >= 0) {
    rep.Printf("\n[%s.blklevel]\n# gain 0, 1 line: register -> measured mean\n", name);
    std::printf("  BLKLEVEL mapping, gain 0:");
    for (int b : {0x3c, 0x80, 0x100}) {
      raw_blk = b;
      set(c0);
      const auto d = s.Measure(16, true);
      std::printf(" 0x%03x -> %.2f", b, d.mean);
      rep.Printf("r%d = %.3f\n", b, d.mean);
    }
    std::printf("\n");
    raw_blk = 0x3c;
  }
  for (int on : {1, 0}) {
    servo(on);
    const std::string suffix = on ? "" : "_auto_off";
    std::printf("  gain sweep, 1 line (%lld us), BLKLEVEL 0x3c, BLKLEVELAUTO %s; "
                "hot = >2/>5/>20 counts at 0 dB\n",
                (long long)RequestForLines(1), on ? "on" : "off");
    rep.Printf("\n[%s.gain_sweep%s]\n# 1 line, BLKLEVEL 0x3c, BLKLEVELAUTO %s; key = gain in 0.1 dB\n",
               name, suffix.c_str(), on ? "on" : "off");
    std::vector<int> clipped_gains;
    for (int g = 0; g <= 480; g += 30) {
      im::Controls c;
      c.gain = g;
      c.exposure_us = RequestForLines(1);
      set(c);
      const auto d = s.Measure(frames, false, 6, g);
      char label[32];
      std::snprintf(label, sizeof label, "%4.1f dB", g / 10.0);
      PrintStats(label, d);
      ReportStats(rep, "g" + std::to_string(g), d);
      CsvStats(csv, port, ("gain" + suffix).c_str(), g, 0x3c, double(RequestForLines(1)), d);
      if (d.clipped > 1e-4) clipped_gains.push_back(g);
    }
    if (blk_driver >= 0 && !clipped_gains.empty()) {
      std::printf("  clipped gains again with BLKLEVEL 0x100:\n");
      rep.Printf("\n[%s.gain_sweep%s_blk256]\n# BLKLEVEL 0x100 so that noise does not clip at 0\n",
                 name, suffix.c_str());
      raw_blk = 0x100;
      for (int g : clipped_gains) {
        im::Controls c;
        c.gain = g;
        c.exposure_us = RequestForLines(1);
        set(c);
        const auto d = s.Measure(frames, false, 6, g);
        char label[32];
        std::snprintf(label, sizeof label, "%4.1f dB", g / 10.0);
        PrintStats(label, d);
        ReportStats(rep, "g" + std::to_string(g), d);
        CsvStats(csv, port, ("gain" + suffix + "_blk256").c_str(), g, 0x100,
                 double(RequestForLines(1)), d);
      }
      raw_blk = 0x3c;
    }
  }
  servo(true);

  // 2. Dark signal against exposure.
  if (exposure_sweep) {
    servo(false);
    rep.Printf("\n[%s.exposure]\n# dark frames, BLKLEVELAUTO off; key = g<gain>_<exposure us>\n",
               name);
    for (int g : {0, 240}) {
      std::printf("  dark signal at %.0f dB (BLKLEVELAUTO off):\n", g / 10.0);
      struct Pt {
        double fps;
        int64_t us;
      };
      std::vector<Pt> pts;
      for (int l : {1, 64, 256, max_lines_60}) pts.push_back({60.0, RequestForLines(l)});
      pts.push_back({5.0, 100000});
      pts.push_back({5.0, 195000});
      for (const auto& p : pts) {
        im::Controls c;
        c.gain = g;
        c.exposure_us = p.us;
        c.frame_rate = p.fps;
        set(c);
        const int n = p.fps < 10 ? std::min(frames, 16) : frames;
        const auto d = s.Measure(n, false, p.fps < 10 ? 3 : 6, g);
        char label[32];
        std::snprintf(label, sizeof label, "%6.1f ms", p.us / 1000.0);
        PrintStats(label, d);
        ReportStats(rep, "g" + std::to_string(g) + "_" + std::to_string(p.us), d);
        CsvStats(csv, port, "exposure", g, 0x3c, double(p.us), d);
        if (verbose)
          for (const auto& [i, e] : d.top)
            std::printf("      hot (%d, %d) +%.1f\n", i % kW, i / kW, e);
      }
    }
    set(c0);
    servo(true);
  }
  // 3. BLKLEVELAUTO A/B.
  if (auto_ab) {
    constexpr int kSeries = 600;
    rep.Printf("\n[%s.blklevelauto]\n# %d frame means at 60 fps, 1 line; peak = strongest DFT "
               "component (Hz, amplitude); above 30 Hz aliases\n",
               name, kSeries);
    std::printf("  BLKLEVELAUTO A/B, %d frames at 60 fps, 1 line (sd, p-p, peak Hz @ amplitude):\n",
                kSeries);
    for (int g : {0, 120, 240, 300, 360, 480}) {
      for (int on : {1, 0}) {
        servo(on);
        im::Controls c;
        c.gain = g;
        c.exposure_us = RequestForLines(1);
        set(c);
        // Longer settle: let the servo settle after a gain change.
        const auto d = s.Measure(kSeries, true, 30);
        const auto [mn, mx] = std::minmax_element(d.series.begin(), d.series.end());
        const auto [pf, pa] = Peak(d.series, 60.0);
        double h1 = 0, h2 = 0;  // first and second half means: drift
        for (int i = 0; i < kSeries; ++i) (i < kSeries / 2 ? h1 : h2) += d.series[i];
        const double drift = (h2 - h1) / (kSeries / 2);
        std::printf("    %4.1f dB auto %-3s mean %7.2f sd %6.3f p-p %6.2f drift %+6.2f peak %5.2f Hz "
                    "@ %.3f\n",
                    g / 10.0, on ? "on" : "off", d.mean, d.temporal_frame, *mx - *mn, drift, pf, pa);
        rep.Printf("g%d_%s = { mean = %.3f, sd = %.4f, pp = %.3f, drift = %.3f, peak_hz = %.2f, "
                   "peak_amp = %.4f }\n",
                   g, on ? "on" : "off", d.mean, d.temporal_frame, *mx - *mn, drift, pf, pa);
        if (csv)
          for (size_t i = 0; i < d.series.size(); ++i)
            std::fprintf(csv, "%d,series_auto_%s,%d,%zu,0,%.4f,,,,,,,,,,,,\n", port,
                         on ? "on" : "off", g, i, d.series[i]);
      }
    }
    servo(true);
  }
  }  // !driver_only

  // 4. The driver's own black level: controls only, no register writes.
  // Servo and BLKLEVEL as the driver sets them (re-set from a gain change).
  {
    I2cWrite(bus, kRegBlkLevelAuto, uint8_t(auto_driver));
    std::printf("  driver black level (controls only), BLKLEVELAUTO 0x%02x:\n", auto_driver);
    rep.Printf("\n[%s.driver]\n# controls only; median of the %d-frame average; blklevel = "
               "register read back\nblklevelauto = %d\n", name, frames, auto_driver);
    im::Controls c;
    c.exposure_us = RequestForLines(1);
    for (int g = 0; g <= 480; g += 30) {
      c.gain = g == 0 ? 10 : g;  // a real change, so the driver writes
      s.Set(c);
      c.gain = g;
      s.Set(c);
      const auto d = s.Measure(frames, false, 6, g);
      const int blk = I2cRead16(bus, kRegBlkLevel);
      std::printf("    %4.1f dB  BLKLEVEL %3d  median %7.2f mean %7.2f clip %.4f\n", g / 10.0,
                  blk, d.median, d.mean, d.clipped);
      rep.Printf("g%d = { blklevel = %d, median = %.3f, mean = %.3f, clipped = %.5f }\n", g, blk,
                 d.median, d.mean, d.clipped);
    }
    // Step 0 <-> 48 dB from a frame callback: if BLKLEVEL and gain landed on
    // different frames, one frame would be off by up to 77 counts.
    std::printf("  gain step 0 <-> 48 dB from frame callbacks; frame means after the write "
                "(n = writing callback's frame):\n");
    rep.Printf("steps = [  # [to gain, n-1, n, n+1, n+2, n+3, n+4, n+5]\n");
    double worst = 0;
    for (int r = 0; r < 8; ++r) {
      const int to = r % 2 ? 0 : 480;
      im::Controls st;
      st.gain = to;
      const auto v = s.SeriesWithAction(10, 4, [&, st] {
        std::string e;
        cam->SetControls(st, &e);
      });
      // v[3] is frame n; level before = v[0..3], after = v[8..9].
      const double before = (v[0] + v[1] + v[2] + v[3]) / 4, after = (v[8] + v[9]) / 2;
      const double lo = std::min(before, after) - 3, hi = std::max(before, after) + 3;
      std::printf("    -> %2d dB:", to / 10);
      rep.Printf("  [%d", to);
      for (int k = 2; k < 10; ++k) {
        std::printf(" %7.2f", v[k]);
        rep.Printf(", %.3f", v[k]);
        if (k > 3) worst = std::max(worst, std::max(lo - v[k], v[k] - hi));
      }
      std::printf("\n");
      rep.Printf("],\n");
    }
    std::printf("    worst frame outside the before/after levels (+-3): %.2f counts\n",
                std::max(0.0, worst));
    rep.Printf("]\nstep_worst_outside = %.3f\n", std::max(0.0, worst));
  }

  I2cWrite(bus, kRegBlkLevelAuto, uint8_t(auto_driver));
  I2cWrite16(bus, kRegBlkLevel, uint16_t(imx296_blklevel_for_gain(0)));
  const double t_end = Temperature(bus);
  rep.Printf("\n[%s.end]\ntemperature_end_c = %.1f\n", name, t_end);
  s.Stop();
  const auto& st = cam->stats();
  std::printf("  temperature %.1f C; stream: %llu frames, dropped %llu, missed %llu, VI errors "
              "%llu\n",
              t_end, (unsigned long long)st.frames, (unsigned long long)st.dropped,
              (unsigned long long)st.missed, (unsigned long long)st.error_frames);
  rep.Printf("frames = %llu\ndropped = %llu\nmissed = %llu\nvi_errors = %llu\n",
             (unsigned long long)st.frames, (unsigned long long)st.dropped,
             (unsigned long long)st.missed, (unsigned long long)st.error_frames);
  im::Controls d;
  d.gain = 0;
  d.exposure_us = 10000;
  d.frame_rate = 60.0;
  cam->SetControls(d, &err);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  int port = -1, frames = 64;
  bool exposure_sweep = true, auto_ab = true, driver_only = false;
  std::string report_path, csv_path;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool has = i + 1 < argc;
    if (a == "--port" && has) port = std::atoi(argv[++i]);
    else if (a == "--frames" && has) frames = std::max(4, std::atoi(argv[++i]));
    else if (a == "--report" && has) report_path = argv[++i];
    else if (a == "--csv" && has) csv_path = argv[++i];
    else if (a == "--skip-exposure") exposure_sweep = false;
    else if (a == "--skip-auto") auto_ab = false;
    else if (a == "--driver-check") driver_only = true;
    else if (a == "--verbose") verbose = true;
    else {
      std::fprintf(stderr,
                   "usage: %s [--port 0|1] [--frames N] [--report FILE] [--csv FILE] "
                   "[--skip-exposure] [--skip-auto] [--driver-check] [--verbose]\n",
                   argv[0]);
      return 2;
    }
  }
  Report rep;
  if (!report_path.empty()) {
    rep.f = std::fopen(report_path.c_str(), "w");
    rep.Printf("# imx296_dark report (lens capped)\n");
  }
  FILE* csv = csv_path.empty() ? nullptr : std::fopen(csv_path.c_str(), "w");
  int rc = 0;
  for (int p = 0; p < 2; ++p)
    if (port < 0 || port == p) rc |= RunCamera(p, frames, exposure_sweep, auto_ab, driver_only, rep, csv);
  if (rep.f) {
    std::fclose(rep.f);
    std::printf("\nreport: %s\n", report_path.c_str());
  }
  if (csv) std::fclose(csv);
  return rc;
}
