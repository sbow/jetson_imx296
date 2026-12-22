// SPDX-License-Identifier: MIT
/// @file imx296_pair.cc
/// @brief Relative timing of the two free-running IMX296 cameras.
///
/// usage: imx296_pair [--seconds S] [--fps F] [--restarts N] [--csv FILE]
///                    [--report FILE]
///
/// Defaults: --seconds 60, --fps 60, --restarts 0; no CSV or report file
/// unless given.
///
/// Streams both cameras at the same frame-rate setting and reports, from the
/// VI timestamps in system-counter time (the hardware counter, not slewed by
/// NTP):
///  - each camera's frame period and its error in ppm against the nominal
///    period (whole lines of the 74.25 MHz clock), measured with the
///    Jetson's counter; positive = longer period = crystal slow;
///  - the offset between paired frames: at the start, its drift (ns/s and
///    ppm), the scatter about the fit, and how long the phase takes to slip
///    a whole frame;
///  - with --restarts N, the offset at the start of N short sessions in which
///    both streams start back to back, i.e. what a coordinated software
///    start achieves.
/// --csv writes one row per pair: t_s, seq0, seq1, offset_us (wrapped),
/// offset_unwrapped_us.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296/pair.h"

namespace im = jetson_imx296::imx296;

namespace {

struct Recorder {
  std::mutex mu;
  std::vector<im::Stamp> stamps[2];
  std::vector<std::string> events;
};

/// Streams both cameras for @p seconds, recording counter timestamps.
bool Record(im::Imx296Camera* cams[2], double seconds, Recorder& rec,
            std::string* error) {
  for (int c = 0; c < 2; ++c) {
    im::StreamConfig cfg;
    cfg.on_frame = [&rec, c](const im::Frame& f) {
      std::lock_guard<std::mutex> l(rec.mu);
      rec.stamps[c].push_back({f.sequence, int64_t(f.counter_ns)});
    };
    cfg.on_event = [&rec](const std::string& e) {
      std::lock_guard<std::mutex> l(rec.mu);
      rec.events.push_back(e);
    };
    const auto r = cams[c]->StartStreaming(cfg);
    if (!r.ok) {
      *error = cams[c]->nodes().video + ": " + r.error;
      if (c == 1) cams[0]->StopStreaming();
      return false;
    }
  }
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  cams[0]->StopStreaming();
  cams[1]->StopStreaming();
  return true;
}

/// Period fit: timestamp against sequence number (gaps handled).
im::LineFit PeriodFit(const std::vector<im::Stamp>& s) {
  std::vector<double> x, y;
  for (const auto& st : s) {
    x.push_back(double(st.sequence));
    y.push_back(double(st.t_ns - s.front().t_ns));
  }
  return im::FitLine(x, y);
}

double Median(std::vector<double> v) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

}  // namespace

int main(int argc, char** argv) {
  double seconds = 60, fps = 60;
  int restarts = 0;
  std::string csv_path, report_path;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--seconds" && v) seconds = std::atof(argv[++i]);
    else if (a == "--fps" && v) fps = std::atof(argv[++i]);
    else if (a == "--restarts" && v) restarts = std::atoi(argv[++i]);
    else if (a == "--csv" && v) csv_path = argv[++i];
    else if (a == "--report" && v) report_path = argv[++i];
    else {
      std::fprintf(stderr,
                   "usage: %s [--seconds S] [--fps F] [--restarts N] [--csv FILE] "
                   "[--report FILE]\n",
                   argv[0]);
      return 2;
    }
  }

  std::string err;
  std::unique_ptr<im::Imx296Camera> owned[2];
  for (int c = 0; c < 2; ++c) {
    owned[c] = im::Imx296Camera::OpenPort(c, &err);
    if (!owned[c]) {
      std::fprintf(stderr, "error: %s\n", err.c_str());
      return 1;
    }
    im::Controls ctl;
    ctl.frame_rate = fps;
    if (!owned[c]->SetControls(ctl, &err)) {
      std::fprintf(stderr, "error: %s\n", err.c_str());
      return 1;
    }
  }
  im::Imx296Camera* cams[2] = {owned[0].get(), owned[1].get()};
  const double period = im::NominalFramePeriodNs(fps);
  std::printf("both cameras at %.3f fps setting: nominal period %.3f us\n", fps,
              period / 1e3);

  // Restarts: start offsets of short back-to-back sessions.
  std::vector<double> start_offsets_us;
  for (int r = 0; r < restarts; ++r) {
    Recorder rec;
    if (!Record(cams, 0.5, rec, &err)) {
      std::fprintf(stderr, "error: %s\n", err.c_str());
      return 1;
    }
    im::FramePairer p(int64_t(period / 2));
    std::vector<im::MatchedPair> pairs;
    size_t i0 = 0, i1 = 0;
    while (i0 < rec.stamps[0].size() || i1 < rec.stamps[1].size()) {
      const bool take0 = i1 >= rec.stamps[1].size() ||
                         (i0 < rec.stamps[0].size() &&
                          rec.stamps[0][i0].t_ns <= rec.stamps[1][i1].t_ns);
      if (take0) p.Push(0, rec.stamps[0][i0++], &pairs);
      else p.Push(1, rec.stamps[1][i1++], &pairs);
    }
    std::vector<double> o;
    for (const auto& m : pairs) o.push_back(m.offset_ns / 1e3);
    if (!o.empty()) start_offsets_us.push_back(Median(o));
  }

  // Main run.
  Recorder rec;
  std::printf("recording %.0f s...\n", seconds);
  std::fflush(stdout);
  if (!Record(cams, seconds, rec, &err)) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  for (const auto& e : rec.events) std::printf("event: %s\n", e.c_str());
  const auto& st0 = cams[0]->stats();
  const auto& st1 = cams[1]->stats();
  int rc = (st0.dropped || st0.missed || st0.error_frames || st1.dropped ||
            st1.missed || st1.error_frames)
               ? 1
               : 0;

  // Per-camera period and crystal error.
  im::LineFit pf[2];
  double ppm[2];
  for (int c = 0; c < 2; ++c) {
    pf[c] = PeriodFit(rec.stamps[c]);
    ppm[c] = pf[c].ok() ? (pf[c].slope / period - 1) * 1e6 : 0;
    const auto& s = cams[c]->stats();
    std::printf("\nCAM%d: %zu frames (dropped %llu, missed %llu, VI errors %llu)\n",
                c, rec.stamps[c].size(), (unsigned long long)s.dropped,
                (unsigned long long)s.missed, (unsigned long long)s.error_frames);
    std::printf("  period %.4f us = %+.2f ppm vs nominal (+ = longer: crystal "
                "slow vs the Jetson counter); timestamp scatter %.3f us\n",
                pf[c].slope / 1e3, ppm[c], pf[c].residual_sd / 1e3);
  }

  // Pairs.
  im::FramePairer pairer(int64_t(period / 2));
  std::vector<im::MatchedPair> pairs;
  {
    size_t i0 = 0, i1 = 0;
    const auto& a = rec.stamps[0];
    const auto& b = rec.stamps[1];
    while (i0 < a.size() || i1 < b.size()) {
      const bool take0 = i1 >= b.size() || (i0 < a.size() && a[i0].t_ns <= b[i1].t_ns);
      if (take0) pairer.Push(0, a[i0++], &pairs);
      else pairer.Push(1, b[i1++], &pairs);
    }
  }
  if (pairs.size() < 2) {
    std::fprintf(stderr, "error: too few pairs\n");
    return 1;
  }
  std::vector<double> t_s, off;
  for (const auto& p : pairs) {
    t_s.push_back(double(p.a.t_ns - pairs.front().a.t_ns) / 1e9);
    off.push_back(double(p.offset_ns));
  }
  const auto unwrapped = im::UnwrapOffsets(off, period);
  const auto drift = im::FitLine(t_s, unwrapped);
  const double drift_ppm = drift.slope / 1e3;  // ns per s -> ppm
  const double slip_s = std::fabs(drift.slope) > 0 ? period / std::fabs(drift.slope) : 0;
  std::printf("\npairs: %zu (unmatched CAM0 %llu, CAM1 %llu)\n", pairs.size(),
              (unsigned long long)pairer.unmatched(0),
              (unsigned long long)pairer.unmatched(1));
  std::printf("  offset CAM1 - CAM0: start %+.1f us, end %+.1f us (wrapped)\n",
              off.front() / 1e3, off.back() / 1e3);
  std::printf("  drift %+.1f ns/s = %+.3f ppm (CAM1 period minus CAM0 period; "
              "from the period fits: %+.3f ppm)\n",
              drift.slope, drift_ppm, ppm[1] - ppm[0]);
  std::printf("  scatter about the drift line %.3f us\n", drift.residual_sd / 1e3);
  if (slip_s > 0)
    std::printf("  the phase slips a whole frame every %.0f s (%.1f min); half a "
                "frame (worst pairing) after at most %.0f s\n",
                slip_s, slip_s / 60, slip_s / 2);
  if (!start_offsets_us.empty()) {
    auto s = start_offsets_us;
    std::sort(s.begin(), s.end());
    double mean = 0, sd = 0;
    for (double x : s) mean += x;
    mean /= s.size();
    for (double x : s) sd += (x - mean) * (x - mean);
    sd = std::sqrt(sd / s.size());
    std::printf("\nrestarts: %zu back-to-back starts, offset at start: min %+.0f "
                "median %+.0f max %+.0f us, sd %.0f us\n",
                s.size(), s.front(), s[s.size() / 2], s.back(), sd);
  }

  if (!csv_path.empty()) {
    FILE* f = std::fopen(csv_path.c_str(), "w");
    if (f) {
      std::fprintf(f, "t_s,seq0,seq1,offset_us,offset_unwrapped_us\n");
      for (size_t i = 0; i < pairs.size(); ++i)
        std::fprintf(f, "%.6f,%u,%u,%.3f,%.3f\n", t_s[i], pairs[i].a.sequence,
                     pairs[i].b.sequence, off[i] / 1e3, unwrapped[i] / 1e3);
      std::fclose(f);
      std::printf("csv: %s\n", csv_path.c_str());
    }
  }
  if (!report_path.empty()) {
    FILE* f = std::fopen(report_path.c_str(), "w");
    if (f) {
      std::fprintf(f,
                   "# imx296_pair report\nseconds = %.1f\nfps_setting = %.6f\n"
                   "nominal_period_us = %.4f\n",
                   seconds, fps, period / 1e3);
      for (int c = 0; c < 2; ++c)
        std::fprintf(f,
                     "\n[camera.CAM%d]\nframes = %zu\nperiod_us = %.5f\n"
                     "period_ppm_vs_nominal = %.3f\ntimestamp_scatter_us = %.4f\n",
                     c, rec.stamps[c].size(), pf[c].slope / 1e3, ppm[c],
                     pf[c].residual_sd / 1e3);
      std::fprintf(f,
                   "\n[pair]\npairs = %zu\nstart_offset_us = %.2f\n"
                   "drift_ns_per_s = %.2f\ndrift_ppm = %.4f\nscatter_us = %.4f\n"
                   "slip_period_s = %.1f\n",
                   pairs.size(), off.front() / 1e3, drift.slope, drift_ppm,
                   drift.residual_sd / 1e3, slip_s);
      if (!start_offsets_us.empty()) {
        std::fprintf(f, "restart_start_offsets_us = [");
        for (size_t i = 0; i < start_offsets_us.size(); ++i)
          std::fprintf(f, "%s%.1f", i ? ", " : "", start_offsets_us[i]);
        std::fprintf(f, "]\n");
      }
      std::fclose(f);
      std::printf("report: %s\n", report_path.c_str());
    }
  }
  return rc;
}
