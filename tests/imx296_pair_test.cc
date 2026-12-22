// SPDX-License-Identifier: MIT
// Unit tests for imx296/pair.h: WrapOffset, UnwrapOffsets, FitLine and
// NominalFramePeriodNs; FramePairer on synthetic timestamp streams (two
// cameras whose crystals differ, with jitter, dropped frames, a phase wrap,
// and interleaved arrival); and PhaseLockController in a closed-loop
// simulation of two drifting cameras with the measured actuation delay.

#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "jetson_imx296/imx296/pair.h"

namespace im = jetson_imx296::imx296;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++failures;
}

bool Near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

struct Stream {
  std::vector<im::Stamp> stamps;
};

/// A camera with period @p period_ns starting at @p t0_ns, with gaussian
/// timestamp jitter, skipping the frames in @p drop (by index).
Stream MakeStream(double t0_ns, double period_ns, int frames, double jitter_ns,
                  const std::vector<int>& drop, uint32_t seed) {
  Stream s;
  std::mt19937 rng(seed);
  std::normal_distribution<double> noise(0, jitter_ns);
  size_t d = 0;
  for (int i = 0; i < frames; ++i) {
    if (d < drop.size() && drop[d] == i) {
      ++d;
      continue;
    }
    s.stamps.push_back({uint32_t(i),
                        int64_t(std::llround(t0_ns + i * period_ns + noise(rng)))});
  }
  return s;
}

}  // namespace

int main() {
  // Arithmetic helpers.
  Check(Near(im::WrapOffset(9.0, 16.0), -7.0, 1e-12) &&
            Near(im::WrapOffset(-9.0, 16.0), 7.0, 1e-12) &&
            Near(im::WrapOffset(3.0, 16.0), 3.0, 1e-12),
        "WrapOffset into [-T/2, T/2)");
  const auto un = im::UnwrapOffsets({6, 7, -8, -7, -6}, 16);
  Check(Near(un[2], 8, 1e-12) && Near(un[4], 10, 1e-12),
        "UnwrapOffsets removes a +T/2 -> -T/2 jump");
  const auto fit = im::FitLine({0, 1, 2, 3}, {1, 3, 5, 7});
  Check(fit.ok() && Near(fit.slope, 2, 1e-12) && Near(fit.intercept, 1, 1e-12) &&
            fit.residual_sd < 1e-12,
        "FitLine exact line");
  Check(Near(im::NominalFramePeriodNs(60.0), 16666666.67, 1.0),
        "60 fps = VMAX 1125 x HMAX 1100 / 74.25 MHz = 16.6667 ms");
  Check(Near(im::NominalFramePeriodNs(30.0), 2250.0 * 1100 * 1e9 / 74.25e6, 1.0),
        "30 fps = VMAX 2250");
  // 59.9 fps is not a whole number of lines: VMAX rounds to 1127.
  Check(Near(im::NominalFramePeriodNs(59.9), 1127.0 * 1100 * 1e9 / 74.25e6, 1.0),
        "59.9 fps rounds to whole lines (VMAX 1127)");

  // Two cameras, 60 fps nominal, crystals 12 ppm apart, camera 1 starting
  // 3 ms after camera 0, 0.5 us jitter, 20 minutes: the offset drifts by
  // 12 us/s = 14.4 ms (from +3 ms to -11.4 ms), wrapping past -T/2 once.
  const double T = 16666666.67;
  const int n = 60 * 1200;
  const Stream s0 = MakeStream(1e12, T * (1 + 5e-6), n, 500, {100, 101, 5000}, 1);
  const Stream s1 = MakeStream(1e12 + 3e6, T * (1 - 7e-6), n, 500, {2000, 40000}, 2);

  // Interleave by arrival time (camera 1 delivered 2 ms after its stamp).
  im::FramePairer pairer(int64_t(T / 2));
  std::vector<im::MatchedPair> pairs;
  size_t i0 = 0, i1 = 0;
  while (i0 < s0.stamps.size() || i1 < s1.stamps.size()) {
    const bool take0 =
        i1 >= s1.stamps.size() ||
        (i0 < s0.stamps.size() &&
         s0.stamps[i0].t_ns <= s1.stamps[i1].t_ns + int64_t(2e6));
    if (take0)
      pairer.Push(0, s0.stamps[i0++], &pairs);
    else
      pairer.Push(1, s1.stamps[i1++], &pairs);
  }
  // Each drop leaves its partner unmatched, except where the wrap changes
  // which frame is the partner; allow a couple either way.
  Check(pairs.size() >= size_t(n) - 8 && pairs.size() <= size_t(n),
        "pairs every frame except the dropped ones (" +
            std::to_string(pairs.size()) + " of " + std::to_string(n) + ")");
  Check(pairer.unmatched(0) + pairer.unmatched(1) <= 8,
        "unmatched only around drops (" +
            std::to_string(pairer.unmatched(0) + pairer.unmatched(1)) + ")");
  bool within = true, same_seq = true;
  for (const auto& p : pairs) {
    within &= std::llabs(p.offset_ns) <= int64_t(T / 2);
    if (p.a.t_ns < 1e12 + 500 * T) same_seq &= p.a.sequence == p.b.sequence;
  }
  Check(within, "all offsets within half a period");
  Check(same_seq, "before the wrap, frame i pairs with frame i");

  std::vector<double> t, off;
  for (const auto& p : pairs) {
    t.push_back(double(p.a.t_ns - pairs.front().a.t_ns) / 1e9);
    off.push_back(double(p.offset_ns));
  }
  const auto unwrapped = im::UnwrapOffsets(off, T);
  const auto drift = im::FitLine(t, unwrapped);
  // Drift in ns per second = ppm * 1000: (1-7e-6)/(1+5e-6) - 1 = -12 ppm of
  // the period per frame, i.e. camera 1 gains 12 us every second.
  Check(drift.ok() && Near(drift.slope, -12.0 * 1000, 5.0),
        "drift -12 ppm recovered across the wrap (" +
            std::to_string(drift.slope / 1000) + " ppm)");
  Check(Near(drift.intercept, 3e6, 2e3), "initial offset 3 ms recovered");
  Check(drift.residual_sd < 1000, "residual = jitter (" +
                                      std::to_string(drift.residual_sd) + " ns)");
  const auto raw = im::FitLine(t, off);
  Check(raw.residual_sd > 1e6, "without unwrapping the fit is wrong (sanity)");

  // Phase lock, simulated: the measured crystals (-30.4 and -28.2 ppm),
  // camera 1 starting 5 ms early, timestamps rounded to 1 us with 0.5 us
  // jitter, and the measured actuation: a VMAX change written in a camera's
  // frame-n callback lengthens the period ending at its frame n + 3.
  {
    const double line = 1100 * 1e9 / 74.25e6;
    im::PhaseLockController::Config cfg;
    cfg.line_ns = line;
    im::PhaseLockController ctl(cfg);
    im::FramePairer lp(int64_t(T / 2));
    std::mt19937 rng(7);
    std::normal_distribution<double> jit(0, 500);
    const double per[2] = {T * (1 - 30.4e-6), T * (1 - 28.2e-6)};
    double clean[2] = {1e12, 1e12 - 5e6};     // next frame time without jitter
    uint32_t seq[2] = {0, 0};
    int pending[2] = {0, 0};                  // lines to write at next callback
    std::map<uint32_t, int> extra[2];         // frame index -> extra lines
    std::vector<im::MatchedPair> lpairs;
    double worst_after_lock = 0;
    size_t locked_pairs = 0, unmatched_after_lock = 0;
    const double lock_by_ns = 1e12 + 2e9;     // allow 2 s to pull in
    const int frames = 60 * 600;
    while (seq[0] < uint32_t(frames) && seq[1] < uint32_t(frames)) {
      const int c = clean[0] <= clean[1] ? 0 : 1;
      const uint32_t idx = seq[c]++;
      const int64_t t_ns = int64_t(std::llround((clean[c] + jit(rng)) / 1000)) * 1000;
      if (pending[c] > 0) {                   // this frame's callback writes it
        extra[c][idx + 3] += pending[c];
        pending[c] = 0;
      }
      const auto it = extra[c].find(idx + 1);  // period ending at frame idx + 1
      clean[c] += per[c] + (it == extra[c].end() ? 0 : it->second * line);
      const size_t before = lpairs.size();
      const uint64_t unmatched_before = lp.unmatched(0) + lp.unmatched(1);
      lp.Push(c, {idx, t_ns}, &lpairs);
      if (t_ns > lock_by_ns)
        unmatched_after_lock += lp.unmatched(0) + lp.unmatched(1) - unmatched_before;
      for (size_t i = before; i < lpairs.size(); ++i) {
        const auto a = ctl.Update(lpairs[i]);
        if (a.cam >= 0) pending[a.cam] += a.lines;
        if (lpairs[i].a.t_ns > lock_by_ns) {
          worst_after_lock = std::max(worst_after_lock,
                                      std::fabs(double(lpairs[i].offset_ns)));
          ++locked_pairs;
        }
      }
    }
    Check(locked_pairs > size_t(frames) - 200,
          "phase lock: pairs after pull-in (" + std::to_string(locked_pairs) + ")");
    Check(worst_after_lock < 1.0 * line + 3000,
          "phase lock: |offset| stays within one line + jitter (" +
              std::to_string(worst_after_lock / 1e3) + " us)");
    Check(unmatched_after_lock == 0, "phase lock: no unmatched frames once locked");
    // 2.2 ppm over 600 s = 1.32 ms = ~89 lines, about one per action.
    Check(ctl.actions() > 40 && ctl.actions() < 200,
          "phase lock: " + std::to_string(ctl.actions()) +
              " corrections in 10 min (lines added CAM0 " +
              std::to_string(ctl.lines_added(0)) + ", CAM1 " +
              std::to_string(ctl.lines_added(1)) + ")");
  }

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
