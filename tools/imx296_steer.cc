// SPDX-License-Identifier: MIT
/// @file imx296_steer.cc
/// @brief Phase steering experiments: lengthen single frames by changing
/// VMAX mid-stream through the driver's frame_rate control.
///
/// usage: imx296_steer --probe [--port P] [--pulses N] [--lines L]
///        imx296_steer --lock [--seconds S] [--target-us U] [--csv FILE]
///                     [--report FILE]
///
/// Defaults: --port 1 (CAM1), --pulses 20, --lines 1, --seconds 60,
/// --target-us 0; no CSV or report file unless given.
///
/// --probe streams one camera at 60 fps and, every 60th frame, sets VMAX to
/// 1125 + L lines from the frame callback, restoring 1125 in the next
/// callback. It reports, for frames k = -1..4 after the callback that wrote
/// the change, the mean and spread of the period deviation, so it shows
/// which frame takes the change, by how much, and whether it lasts one frame.
///
/// --lock streams both cameras at 60 fps and keeps the paired offset
/// (CAM1 - CAM0) at --target-us with PhaseLockController
/// (imx296/pair.h): whichever camera is ahead gets one frame lengthened by
/// whole lines. Reports the pull-in, the offset once locked, and the
/// corrections made. Restores 60 fps on both cameras when done.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "jetson_imx296/imx296/camera.h"
#include "jetson_imx296/imx296/pair.h"
#include "jetson_imx296/imx296_timing.h"

namespace im = jetson_imx296::imx296;

namespace {

constexpr int kVmax60 = 1125;
constexpr double kLineNs = IMX296_HMAX_DEFAULT * 1e9 / double(IMX296_OP_CLK_HZ);

int64_t UfpsForVmax(int vmax) {
  return int64_t(imx296_ufps(uint32_t(vmax), IMX296_HMAX_DEFAULT));
}

struct Rec {
  uint32_t seq;
  int64_t t_ns;
  double mean;  ///< Mean 10-bit value of a centre row block (exposure check).
};

int Probe(int port, int pulses, int lines) {
  std::string err;
  auto cam = im::Imx296Camera::OpenPort(port, &err);
  if (!cam) {
    std::fprintf(stderr, "error: %s\n", err.c_str());
    return 1;
  }
  std::mutex mu;
  std::vector<Rec> recs;
  std::vector<uint32_t> pulse_seq;  // Callback frame that wrote the change.
  std::vector<std::string> events;
  int state = 0;  // 0 idle, 1 long VMAX written, restore next callback.
  const int64_t ufps_long = UfpsForVmax(kVmax60 + lines);
  const int64_t ufps_60 = UfpsForVmax(kVmax60);
  im::StreamConfig cfg;
  cfg.controls.frame_rate = 60.0;
  cfg.on_event = [&](const std::string& e) {
    std::lock_guard<std::mutex> l(mu);
    events.push_back(e);
  };
  cfg.on_frame = [&](const im::Frame& f) {
    // Exposure check: mean of 64 centre rows.
    double sum = 0;
    for (int y = f.height / 2 - 32; y < f.height / 2 + 32; ++y) {
      const uint16_t* row = reinterpret_cast<const uint16_t*>(
          reinterpret_cast<const uint8_t*>(f.data) + size_t(y) * f.stride_bytes);
      for (int x = 0; x < f.width; ++x) sum += row[x] >> 6;
    }
    {
      std::lock_guard<std::mutex> l(mu);
      recs.push_back({f.sequence, int64_t(f.counter_ns), sum / (64.0 * f.width)});
    }
    std::string e;
    if (state == 1) {
      cam->SetControl("frame_rate", ufps_60, &e);
      state = 0;
    } else if (f.sequence % 60 == 30 && int(pulse_seq.size()) < pulses) {
      cam->SetControl("frame_rate", ufps_long, &e);
      std::lock_guard<std::mutex> l(mu);
      pulse_seq.push_back(f.sequence);
      state = 1;
    }
    if (!e.empty()) {
      std::lock_guard<std::mutex> l(mu);
      events.push_back(e);
    }
  };
  std::printf("%s: %d pulses of +%d line(s) (VMAX %d, frame_rate %lld) = "
              "+%.3f us each\n",
              im::PortName(port), pulses, lines, kVmax60 + lines,
              (long long)ufps_long, lines * kLineNs / 1e3);
  const auto r = cam->StartStreaming(cfg);
  if (!r.ok) {
    std::fprintf(stderr, "error: %s\n", r.error.c_str());
    return 1;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(1000 * (pulses + 2)));
  cam->StopStreaming();
  for (const auto& e : events) std::printf("event: %s\n", e.c_str());
  const auto& s = cam->stats();
  std::printf("frames %llu, dropped %llu, missed %llu, VI errors %llu\n",
              (unsigned long long)s.frames, (unsigned long long)s.dropped,
              (unsigned long long)s.missed, (unsigned long long)s.error_frames);

  // Period of frame i = t[i] - t[i-1]; deviation from the median period.
  std::map<uint32_t, size_t> index;
  for (size_t i = 0; i < recs.size(); ++i) index[recs[i].seq] = i;
  std::vector<double> periods;
  for (size_t i = 1; i < recs.size(); ++i)
    if (recs[i].seq == recs[i - 1].seq + 1)
      periods.push_back(double(recs[i].t_ns - recs[i - 1].t_ns));
  std::sort(periods.begin(), periods.end());
  const double base = periods.empty() ? 0 : periods[periods.size() / 2];
  std::printf("median period %.3f us\n\n", base / 1e3);
  std::printf("  k  period deviation us (mean, min, max)   centre mean (10-bit)\n");
  for (int k = -1; k <= 4; ++k) {
    std::vector<double> dev, mean;
    for (uint32_t p : pulse_seq) {
      const auto it = index.find(p + k), prev = index.find(p + k - 1);
      if (it == index.end() || prev == index.end()) continue;
      dev.push_back((recs[it->second].t_ns - recs[prev->second].t_ns - base) / 1e3);
      mean.push_back(recs[it->second].mean);
    }
    if (dev.empty()) continue;
    double m = 0, mm = 0;
    for (double d : dev) m += d;
    for (double d : mean) mm += d;
    std::printf("  %+d  %+9.3f  %+9.3f  %+9.3f          %.2f\n", k, m / dev.size(),
                *std::min_element(dev.begin(), dev.end()),
                *std::max_element(dev.begin(), dev.end()), mm / mean.size());
  }
  std::printf("  (k = frame index after the callback frame that wrote VMAX %d;\n"
              "   period of frame k = its timestamp minus frame k-1's)\n",
              kVmax60 + lines);
  return 0;
}

struct PairRow {
  double t_s;
  double offset_us;
};
struct ActionRow {
  double t_s;
  int cam;
  int lines;
};

int Lock(double seconds, double target_us, const std::string& csv_path,
         const std::string& report_path) {
  std::string err;
  std::unique_ptr<im::Imx296Camera> cams[2];
  for (int c = 0; c < 2; ++c) {
    cams[c] = im::Imx296Camera::OpenPort(c, &err);
    if (!cams[c]) {
      std::fprintf(stderr, "error: %s\n", err.c_str());
      return 1;
    }
  }
  const double period = im::NominalFramePeriodNs(60.0);
  std::mutex mu;
  im::FramePairer pairer(int64_t(period / 2));
  im::PhaseLockController::Config pc;
  pc.line_ns = kLineNs;
  pc.target_ns = target_us * 1e3;
  im::PhaseLockController ctl(pc);
  int pending[2] = {0, 0};
  bool restore[2] = {false, false};
  int64_t t0 = 0;
  std::vector<PairRow> rows;
  std::vector<ActionRow> actions;
  std::vector<std::string> events;
  std::vector<im::MatchedPair> scratch;

  for (int c = 0; c < 2; ++c) {
    im::StreamConfig cfg;
    cfg.controls.frame_rate = 60.0;
    cfg.on_event = [&](const std::string& e) {
      std::lock_guard<std::mutex> l(mu);
      events.push_back(e);
    };
    cfg.on_frame = [&, c](const im::Frame& f) {
      int write_lines = -1;  // -1: nothing; 0: restore 60 fps; >0: lengthen.
      {
        std::lock_guard<std::mutex> l(mu);
        scratch.clear();
        pairer.Push(c, {f.sequence, int64_t(f.counter_ns)}, &scratch);
        for (const auto& p : scratch) {
          if (t0 == 0) t0 = p.a.t_ns;
          const double t_s = double(p.a.t_ns - t0) / 1e9;
          rows.push_back({t_s, p.offset_ns / 1e3});
          const auto a = ctl.Update(p);
          if (a.cam >= 0) {
            pending[a.cam] += a.lines;
            actions.push_back({t_s, a.cam, a.lines});
          }
        }
        if (restore[c]) {
          write_lines = 0;
          restore[c] = false;
        } else if (pending[c] > 0) {
          write_lines = pending[c];
          pending[c] = 0;
          restore[c] = true;
        }
      }
      if (write_lines >= 0) {
        std::string e;
        if (!cams[c]->SetControl("frame_rate", UfpsForVmax(kVmax60 + write_lines), &e)) {
          std::lock_guard<std::mutex> l(mu);
          events.push_back(e);
        }
      }
    };
    const auto r = cams[c]->StartStreaming(cfg);
    if (!r.ok) {
      std::fprintf(stderr, "error: %s\n", r.error.c_str());
      return 1;
    }
  }
  std::printf("locking CAM1 - CAM0 to %+.1f us for %.0f s (line = %.3f us)...\n",
              target_us, seconds, kLineNs / 1e3);
  std::fflush(stdout);
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  for (auto& cam : cams) cam->StopStreaming();
  for (auto& cam : cams) cam->SetControl("frame_rate", UfpsForVmax(kVmax60), &err);

  for (const auto& e : events) std::printf("event: %s\n", e.c_str());
  int rc = 0;
  for (int c = 0; c < 2; ++c) {
    const auto& s = cams[c]->stats();
    std::printf("CAM%d: %llu frames, dropped %llu, missed %llu, VI errors %llu\n", c,
                (unsigned long long)s.frames, (unsigned long long)s.dropped,
                (unsigned long long)s.missed, (unsigned long long)s.error_frames);
    if (s.dropped || s.error_frames) rc = 1;
  }
  if (rows.empty()) return 1;
  // Locked from the first pair after which |error| stays within one line.
  const double band = kLineNs / 1e3;
  size_t lock_at = rows.size();
  for (size_t i = rows.size(); i-- > 0;) {
    if (std::fabs(rows[i].offset_us - target_us) > band) break;
    lock_at = i;
  }
  std::printf("\npairs %zu; start offset %+.1f us; corrections %llu (lines added "
              "CAM0 %lld, CAM1 %lld)\n",
              rows.size(), rows.front().offset_us, (unsigned long long)ctl.actions(),
              (long long)ctl.lines_added(0), (long long)ctl.lines_added(1));
  if (lock_at >= rows.size()) {
    std::printf("NOT LOCKED: the offset never stayed within one line\n");
    rc = 1;
  } else {
    std::vector<double> e;
    for (size_t i = lock_at; i < rows.size(); ++i)
      e.push_back(rows[i].offset_us - target_us);
    double m = 0, sd = 0, mx = 0;
    for (double x : e) m += x;
    m /= e.size();
    for (double x : e) {
      sd += (x - m) * (x - m);
      mx = std::max(mx, std::fabs(x));
    }
    sd = std::sqrt(sd / e.size());
    size_t locked_actions = 0;
    int64_t locked_lines[2] = {0, 0};
    for (const auto& a : actions)
      if (a.t_s >= rows[lock_at].t_s) {
        ++locked_actions;
        locked_lines[a.cam] += a.lines;
      }
    const double locked_s = rows.back().t_s - rows[lock_at].t_s;
    const double drift_ppm =
        locked_s > 0 ? (locked_lines[0] - locked_lines[1]) * kLineNs / (locked_s * 1e3)
                     : 0.0;
    std::printf("locked after %.2f s; then for %.0f s: error mean %+.2f us, sd "
                "%.2f us, max |error| %.1f us\n",
                rows[lock_at].t_s, locked_s, m, sd, mx);
    std::printf("  %zu corrections while locked (one per %.1f s); lines CAM0 %lld, "
                "CAM1 %lld -> drift %.3f ppm\n",
                locked_actions, locked_actions ? locked_s / locked_actions : 0.0,
                (long long)locked_lines[0], (long long)locked_lines[1], drift_ppm);
    if (!report_path.empty()) {
      FILE* f = std::fopen(report_path.c_str(), "w");
      if (f) {
        std::fprintf(f,
                     "# imx296_steer --lock report\nseconds = %.1f\ntarget_us = %.2f\n"
                     "start_offset_us = %.1f\nlock_time_s = %.3f\n"
                     "error_mean_us = %.3f\nerror_sd_us = %.3f\nerror_max_us = %.2f\n"
                     "corrections_locked = %zu\nlines_locked = [%lld, %lld]\n"
                     "drift_ppm = %.4f\n",
                     seconds, target_us, rows.front().offset_us, rows[lock_at].t_s,
                     m, sd, mx, locked_actions, (long long)locked_lines[0],
                     (long long)locked_lines[1], drift_ppm);
        std::fclose(f);
        std::printf("report: %s\n", report_path.c_str());
      }
    }
  }
  if (!csv_path.empty()) {
    FILE* f = std::fopen(csv_path.c_str(), "w");
    if (f) {
      std::fprintf(f, "t_s,offset_us,action_cam,action_lines\n");
      size_t ai = 0;
      for (const auto& r : rows) {
        int cam = -1, lines = 0;
        if (ai < actions.size() && actions[ai].t_s == r.t_s) {
          cam = actions[ai].cam;
          lines = actions[ai].lines;
          ++ai;
        }
        std::fprintf(f, "%.6f,%.3f,%d,%d\n", r.t_s, r.offset_us, cam, lines);
      }
      std::fclose(f);
      std::printf("csv: %s\n", csv_path.c_str());
    }
  }
  return rc;
}

}  // namespace

int main(int argc, char** argv) {
  bool probe = false, lock = false;
  int port = 1, pulses = 20, lines = 1;
  double seconds = 60, target_us = 0;
  std::string csv_path, report_path;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--probe") probe = true;
    else if (a == "--lock") lock = true;
    else if (a == "--seconds" && v) seconds = std::atof(argv[++i]);
    else if (a == "--target-us" && v) target_us = std::atof(argv[++i]);
    else if (a == "--csv" && v) csv_path = argv[++i];
    else if (a == "--report" && v) report_path = argv[++i];
    else if (a == "--port" && v) port = std::atoi(argv[++i]);
    else if (a == "--pulses" && v) pulses = std::atoi(argv[++i]);
    else if (a == "--lines" && v) lines = std::atoi(argv[++i]);
    else {
      std::fprintf(stderr,
                   "usage: %s --probe [--port P] [--pulses N] [--lines L]\n"
                   "       %s --lock [--seconds S] [--target-us U] [--csv FILE] "
                   "[--report FILE]\n",
                   argv[0], argv[0]);
      return 2;
    }
  }
  if (probe) return Probe(port, pulses, lines);
  if (lock) return Lock(seconds, target_us, csv_path, report_path);
  std::fprintf(stderr, "nothing to do (try --probe or --lock)\n");
  return 2;
}
