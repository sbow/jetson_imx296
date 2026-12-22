// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
#include "jetson_imx296/core/allan.h"

#include <algorithm>
#include <cmath>

namespace jetson_imx296 {

std::vector<AllanPoint> AllanDeviation(const std::vector<double>& rate,
                                       double tau0_s, int points_per_decade,
                                       double max_fraction) {
  std::vector<AllanPoint> curve;
  const size_t n = rate.size();
  if (n < 4 || tau0_s <= 0 || points_per_decade < 1) return curve;
  // theta[k] = tau0 * sum_{i<k} rate[i], in long double: an hour at 1 kHz
  // sums 3.6e6 terms and the second difference cancels most of them.
  std::vector<long double> theta(n + 1, 0.0L);
  for (size_t i = 0; i < n; ++i)
    theta[i + 1] = theta[i] + static_cast<long double>(rate[i]) * tau0_s;
  const size_t m_max = std::max<size_t>(
      1, std::min((n - 1) / 2, static_cast<size_t>(max_fraction * n)));
  size_t last_m = 0;
  for (int j = 0;; ++j) {
    const size_t m = static_cast<size_t>(
        std::llround(std::pow(10.0, double(j) / points_per_decade)));
    if (m > m_max) break;
    if (m == last_m) continue;
    last_m = m;
    const size_t terms = n + 1 - 2 * m;  // theta has n + 1 entries.
    long double sum = 0;
    for (size_t k = 0; k < terms; ++k) {
      const long double d = theta[k + 2 * m] - 2 * theta[k + m] + theta[k];
      sum += d * d;
    }
    const double tau = m * tau0_s;
    const double avar = static_cast<double>(sum / (2.0L * tau * tau * terms));
    curve.push_back({tau, std::sqrt(avar), terms});
  }
  return curve;
}

NoiseTerms FitNoiseTerms(const std::vector<AllanPoint>& curve) {
  NoiseTerms t;
  if (curve.size() < 3) return t;
  size_t imin = 0;
  for (size_t i = 1; i < curve.size(); ++i)
    if (curve[i].adev < curve[imin].adev) imin = i;
  t.bias_instability = curve[imin].adev / 0.664;
  t.bias_tau_s = curve[imin].tau_s;
  // Local slope between neighbours, assigned to their geometric mean tau.
  auto slope = [&](size_t i) {
    return std::log(curve[i + 1].adev / curve[i].adev) /
           std::log(curve[i + 1].tau_s / curve[i].tau_s);
  };
  // White noise: slope nearest -1/2 left of the minimum (or the first
  // segment if the curve starts at the minimum).
  size_t best = 0;
  double best_err = 1e9;
  for (size_t i = 0; i + 1 < curve.size() && i < std::max<size_t>(imin, 1);
       ++i) {
    const double err = std::fabs(slope(i) + 0.5);
    if (err < best_err) {
      best_err = err;
      best = i;
    }
  }
  t.white_slope = slope(best);
  const double tau_w = std::sqrt(curve[best].tau_s * curve[best + 1].tau_s);
  const double adev_w = std::sqrt(curve[best].adev * curve[best + 1].adev);
  t.white = adev_w * std::sqrt(tau_w);
  t.white_tau_s = tau_w;
  // Rate random walk: slope nearest +1/2 right of the minimum.
  best_err = 1e9;
  for (size_t i = imin; i + 1 < curve.size(); ++i) {
    const double err = std::fabs(slope(i) - 0.5);
    if (err < best_err) {
      best_err = err;
      best = i;
    }
  }
  if (best_err <= 0.15) {
    const double tau_k = std::sqrt(curve[best].tau_s * curve[best + 1].tau_s);
    const double adev_k = std::sqrt(curve[best].adev * curve[best + 1].adev);
    t.has_random_walk = true;
    t.random_walk = adev_k * std::sqrt(3.0 / tau_k);
    t.random_walk_slope = slope(best);
    t.random_walk_tau_s = tau_k;
  }
  t.valid = true;
  return t;
}

}  // namespace jetson_imx296
