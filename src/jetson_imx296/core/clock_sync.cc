// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
#include "jetson_imx296/core/clock_sync.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace jetson_imx296 {

ClockEstimator::ClockEstimator(size_t window, double keep_fraction,
                               double min_rate_span_s)
    : window_(window),
      keep_fraction_(std::clamp(keep_fraction, 0.05, 1.0)),
      min_rate_span_s_(min_rate_span_s) {}

void ClockEstimator::Add(const ClockSample& sample) {
  samples_.push_back(sample);
  if (window_ != 0 && samples_.size() > window_) samples_.pop_front();
}

ClockFit ClockEstimator::Fit() const {
  ClockFit fit;
  const size_t n = samples_.size();
  fit.samples_total = n;
  if (n == 0) return fit;

  std::vector<double> rtt(n);
  for (size_t i = 0; i < n; ++i) rtt[i] = samples_[i].RoundTripUs();
  std::vector<double> sorted = rtt;
  std::sort(sorted.begin(), sorted.end());
  auto quantile = [&](double q) {
    return sorted[std::min(n - 1, static_cast<size_t>(q * (n - 1) + 0.5))];
  };
  fit.rtt_min_us = sorted.front();
  fit.rtt_median_us = quantile(0.5);
  fit.rtt_p99_us = quantile(0.99);
  fit.rtt_max_us = sorted.back();

  const size_t keep = std::clamp<size_t>(
      static_cast<size_t>(std::ceil(keep_fraction_ * n)), std::min<size_t>(n, 2),
      n);
  fit.rtt_cutoff_us = sorted[keep - 1];

  std::vector<const ClockSample*> used;
  used.reserve(keep);
  for (size_t i = 0; i < n; ++i)
    if (rtt[i] <= fit.rtt_cutoff_us) used.push_back(&samples_[i]);

  // Work relative to the newest used sample so the fit is most accurate where
  // it is used (extrapolating forward), and doubles keep ns precision.
  const ClockSample* ref = *std::max_element(
      used.begin(), used.end(), [](const ClockSample* a, const ClockSample* b) {
        return a->device_ns < b->device_ns;
      });
  const uint64_t ref_dev = ref->device_ns;
  const int64_t ref_host = ref->HostMidpointNs();

  // r = (host - ref_host) - (device - ref_dev) = a + c * x, x = device - ref_dev.
  const size_t m = used.size();
  std::vector<double> x(m), r(m);
  double x_min = 0, x_max = 0;
  for (size_t i = 0; i < m; ++i) {
    x[i] = static_cast<double>(static_cast<int64_t>(used[i]->device_ns - ref_dev));
    r[i] = static_cast<double>(used[i]->HostMidpointNs() - ref_host) - x[i];
    x_min = std::min(x_min, x[i]);
    x_max = std::max(x_max, x[i]);
  }
  fit.samples_used = m;
  fit.span_s = (x_max - x_min) / 1e9;

  double a = 0, c = 0;
  double mx = 0, mr = 0;
  for (size_t i = 0; i < m; ++i) {
    mx += x[i];
    mr += r[i];
  }
  mx /= m;
  mr /= m;
  if (m >= 3 && fit.span_s >= min_rate_span_s_) {
    double sxx = 0, sxr = 0;
    for (size_t i = 0; i < m; ++i) {
      sxx += (x[i] - mx) * (x[i] - mx);
      sxr += (x[i] - mx) * (r[i] - mr);
    }
    if (sxx > 0) {
      c = sxr / sxx;
      fit.rate_fitted = true;
    }
  }
  a = mr - c * mx;

  double sq = 0, worst = 0;
  for (size_t i = 0; i < m; ++i) {
    const double e = (r[i] - (a + c * x[i])) / 1e3;  // us
    sq += e * e;
    worst = std::max(worst, std::fabs(e));
  }
  fit.residual_rms_us = std::sqrt(sq / m);
  fit.residual_max_abs_us = worst;

  fit.midpoint_skew_ppm = c * 1e6;

  // Brackets: a + c*x must lie in [L, U] for every exchange, with
  // L = send - ref_host - x and U = receive - ref_host - x.
  const size_t n_all = samples_.size();
  std::vector<double> bx(n_all), bl(n_all), bu(n_all);
  for (size_t i = 0; i < n_all; ++i) {
    const ClockSample& smp = samples_[i];
    bx[i] = static_cast<double>(static_cast<int64_t>(smp.device_ns - ref_dev));
    bl[i] = static_cast<double>(HostNs(smp.host_send) - ref_host) - bx[i];
    bu[i] = static_cast<double>(HostNs(smp.host_receive) - ref_host) - bx[i];
  }
  // Feasible offsets at slope cc: [max(L - cc x), min(U - cc x)]. The width
  // is concave in cc, so a ternary search finds the slope with the widest
  // window (the most slack against every bracket).
  auto window = [&](double cc, double* lo, double* hi) {
    *lo = -INFINITY;
    *hi = INFINITY;
    for (size_t i = 0; i < n_all; ++i) {
      *lo = std::max(*lo, bl[i] - cc * bx[i]);
      *hi = std::min(*hi, bu[i] - cc * bx[i]);
    }
    return *hi - *lo;
  };
  double lo = 0, hi = 0;
  double width = window(c, &lo, &hi);
  if (fit.rate_fitted) {
    double c_lo = c - 500e-6, c_hi = c + 500e-6;  // +-500 ppm around LS.
    for (int it = 0; it < 200 && c_hi - c_lo > 1e-12; ++it) {
      const double m1 = c_lo + (c_hi - c_lo) / 3, m2 = c_hi - (c_hi - c_lo) / 3;
      double l1, h1, l2, h2;
      if (window(m1, &l1, &h1) < window(m2, &l2, &h2))
        c_lo = m1;
      else
        c_hi = m2;
    }
    const double c_best = (c_lo + c_hi) / 2;
    double l, h;
    if (const double w = window(c_best, &l, &h); w >= 0 && w >= width) {
      c = c_best;
      lo = l;
      hi = h;
      width = w;
      fit.rate_from_brackets = true;
    }
  }
  fit.offset_window_us = std::fabs(width) / 1e3;
  if (width >= 0) {
    const double bounded = (lo + hi) / 2;
    fit.midpoint_bias_us = (a - bounded) / 1e3;
    a = bounded;
    fit.bounded = true;
  } else {
    fit.rate_from_brackets = false;
  }

  fit.origin_device_ns = ref_dev;
  fit.origin_host_ns = ref_host + static_cast<int64_t>(std::llround(a));
  fit.rate = 1.0 + c;
  fit.valid = true;
  return fit;
}

}  // namespace jetson_imx296
