// SPDX-License-Identifier: MIT
#include "jetson_imx296/imx296/pair.h"

#include <algorithm>
#include <cmath>

#include "jetson_imx296/imx296_timing.h"

namespace jetson_imx296::imx296 {

void FramePairer::Push(int cam, const Stamp& stamp,
                       std::vector<MatchedPair>* out) {
  pending_[cam & 1].push_back(stamp);
  while (!pending_[0].empty() && !pending_[1].empty()) {
    const Stamp& a = pending_[0].front();
    const Stamp& b = pending_[1].front();
    const int64_t d = b.t_ns - a.t_ns;
    if (d <= tolerance_ns_ && d >= -tolerance_ns_) {
      if (out) out->push_back({a, b, d});
      ++pairs_;
      pending_[0].pop_front();
      pending_[1].pop_front();
    } else if (d > 0) {
      // Camera 1's oldest frame is too late for camera 0's oldest frame,
      // and camera 1's later frames are later still: a has no match.
      ++unmatched_[0];
      pending_[0].pop_front();
    } else {
      ++unmatched_[1];
      pending_[1].pop_front();
    }
  }
}

double WrapOffset(double offset, double period) {
  double w = std::fmod(offset + period / 2, period);
  if (w < 0) w += period;
  return w - period / 2;
}

std::vector<double> UnwrapOffsets(const std::vector<double>& offsets,
                                  double period) {
  std::vector<double> out;
  out.reserve(offsets.size());
  double shift = 0;
  for (size_t i = 0; i < offsets.size(); ++i) {
    if (i > 0) {
      const double step = offsets[i] - offsets[i - 1];
      if (step > period / 2) shift -= period;
      if (step < -period / 2) shift += period;
    }
    out.push_back(offsets[i] + shift);
  }
  return out;
}

LineFit FitLine(const std::vector<double>& x, const std::vector<double>& y) {
  LineFit f;
  const size_t n = std::min(x.size(), y.size());
  if (n < 2) return f;
  // Centre x for numerical stability (x is often time in ns since boot).
  double mx = 0, my = 0;
  for (size_t i = 0; i < n; ++i) {
    mx += x[i];
    my += y[i];
  }
  mx /= n;
  my /= n;
  double sxx = 0, sxy = 0;
  for (size_t i = 0; i < n; ++i) {
    sxx += (x[i] - mx) * (x[i] - mx);
    sxy += (x[i] - mx) * (y[i] - my);
  }
  if (sxx == 0) return f;
  f.slope = sxy / sxx;
  f.intercept = my - f.slope * mx;
  double ss = 0;
  for (size_t i = 0; i < n; ++i) {
    const double r = y[i] - (f.intercept + f.slope * x[i]);
    ss += r * r;
  }
  f.residual_sd = std::sqrt(ss / n);
  f.n = n;
  return f;
}

PhaseLockController::Action PhaseLockController::Update(
    const MatchedPair& pair) {
  Action a;
  if (wait_ > 0) {
    --wait_;
    return a;
  }
  sum_ += double(pair.offset_ns);
  if (++count_ < std::max(1, config_.average_pairs)) return a;
  const double error = sum_ / count_ - config_.target_ns;
  count_ = 0;
  sum_ = 0;
  const double lines = error / config_.line_ns;
  if (std::fabs(lines) <= config_.deadband_lines) return a;
  // Offset too large: camera 1 is late, delay camera 0 (offset shrinks).
  a.cam = lines > 0 ? 0 : 1;
  a.lines = static_cast<int>(
      std::min<double>(std::llround(std::fabs(lines)), config_.max_lines));
  if (a.lines == 0) a.lines = 1;
  lines_added_[a.cam] += a.lines;
  ++actions_;
  wait_ = config_.holdoff_pairs;
  return a;
}

double NominalFramePeriodNs(double fps) {
  const auto ufps = static_cast<imx296_u64>(std::llround(fps * 1e6));
  const imx296_u32 vmax =
      imx296_vmax_for_ufps(ufps, IMX296_HMAX_DEFAULT, IMX296_HEIGHT);
  return double(vmax) * IMX296_HMAX_DEFAULT * 1e9 / double(IMX296_OP_CLK_HZ);
}

}  // namespace jetson_imx296::imx296
