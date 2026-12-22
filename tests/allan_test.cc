// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
// Unit test for AllanDeviation / FitNoiseTerms on synthetic IMU noise.

#include <cmath>
#include <cstdio>
#include <random>

#include "jetson_imx296/core/allan.h"

namespace {

int failures = 0;

void Check(bool ok, const char* what, double got, double want) {
  std::printf("%s %-44s got %.4g want %.4g\n", ok ? "ok  " : "FAIL", what,
              got, want);
  if (!ok) ++failures;
}

bool Near(double got, double want, double rel) {
  return std::fabs(got - want) <= rel * std::fabs(want);
}

}  // namespace

int main() {
  const double fs = 200, tau0 = 1 / fs;
  std::mt19937_64 rng(7);
  std::normal_distribution<double> g(0, 1);
  {
    // White noise only: N = sigma / sqrt(fs).
    const double n_true = 0.004;  // rad/s/sqrt(Hz), a MEMS-gyro magnitude
    std::vector<double> w(size_t(fs * 1800));
    for (double& x : w) x = n_true * std::sqrt(fs) * g(rng);
    const auto curve = jetson_imx296::AllanDeviation(w, tau0);
    const auto t = jetson_imx296::FitNoiseTerms(curve);
    std::printf("white noise, 30 min at 200 Hz (%zu points):\n", curve.size());
    Check(t.valid, "fit valid", t.valid, 1);
    Check(Near(t.white, n_true, 0.03), "white N within 3%", t.white, n_true);
    Check(std::fabs(t.white_slope + 0.5) < 0.05, "slope -1/2", t.white_slope,
          -0.5);
    Check(Near(curve.front().adev, n_true / std::sqrt(tau0), 0.03),
          "ADEV(tau0) = per-sample sigma", curve.front().adev,
          n_true / std::sqrt(tau0));
  }
  {
    // White noise + bias random walk: K = sigma_step * sqrt(fs).
    const double n_true = 0.004, k_true = 2e-4;  // per sqrt(s) per second
    std::vector<double> w(size_t(fs * 3600));
    double bias = 0;
    for (double& x : w) {
      bias += k_true * std::sqrt(tau0) * g(rng);
      x = bias + n_true * std::sqrt(fs) * g(rng);
    }
    const auto t = jetson_imx296::FitNoiseTerms(jetson_imx296::AllanDeviation(w, tau0));
    std::printf("white + rate random walk, 60 min:\n");
    Check(Near(t.white, n_true, 0.05), "white N within 5%", t.white, n_true);
    Check(t.has_random_walk, "+1/2 slope found", t.has_random_walk, 1);
    Check(Near(t.random_walk, k_true, 0.35), "K within 35% (few long clusters)",
          t.random_walk, k_true);
    Check(t.bias_tau_s > 1 && t.bias_tau_s < 1000, "minimum between",
          t.bias_tau_s, 100);
  }
  {
    const auto curve = jetson_imx296::AllanDeviation({1, 2}, 0.01);
    Check(curve.empty(), "too short -> empty", double(curve.size()), 0);
  }
  std::printf(failures ? "FAILED (%d)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
