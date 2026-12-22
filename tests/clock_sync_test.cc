// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
// Unit test for ClockEstimator on synthetic clocks (no hardware needed).

#include <cmath>
#include <cstdio>
#include <random>

#include "jetson_imx296/core/clock_sync.h"

using jetson_imx296::ClockEstimator;
using jetson_imx296::ClockFit;
using jetson_imx296::ClockSample;
using jetson_imx296::HostClock;

namespace {

int failures = 0;

void Check(bool ok, const char* what, double got, double limit) {
  std::printf("%s %-46s %12.4f (limit %g)\n", ok ? "ok  " : "FAIL", what, got,
              limit);
  if (!ok) ++failures;
}

HostClock::time_point At(int64_t ns) {
  return HostClock::time_point(std::chrono::nanoseconds(ns));
}

/// Simulates exchanges with a device whose clock runs at host rate
/// 1 / (1 + skew_ppm) and started @p device_at_zero_ns before host 0.
/// Returns the worst mapping error over the run, in us.
double Simulate(ClockEstimator& est, double skew_ppm, double seconds,
                double outlier_fraction, ClockFit* fit_out,
                bool t265_like = false, bool deferrals = false) {
  std::mt19937_64 rng(42);
  std::normal_distribution<double> jitter(0.0, 15e3);           // 15 us
  std::exponential_distribution<double> stall(1.0 / 2e6);      // ~2 ms
  std::uniform_real_distribution<double> u(0.0, 1.0);
  const double rate = 1.0 + skew_ppm * 1e-6;  // host ns per device ns
  const int64_t host0 = 5'000'000'000'000;    // arbitrary host epoch offset
  const uint64_t device0 = 123'456'789'000;   // device time at host0
  auto truth = [&](uint64_t dev) {
    return host0 + static_cast<int64_t>(double(dev - device0) * rate);
  };
  for (double t = 0; t < seconds; t += 0.05) {
    const int64_t host_read = host0 + static_cast<int64_t>(t * 1e9);
    const uint64_t dev =
        device0 + static_cast<uint64_t>(double(host_read - host0) / rate);
    // Request leg and response leg: ~200 us each, jittered; some exchanges
    // are stalled on one leg only (asymmetric), as host scheduling does.
    double out_leg = 200e3 + std::fabs(jitter(rng));
    double in_leg = 200e3 + std::fabs(jitter(rng));
    if (t265_like) {  // As measured: read ~0.1 ms in, reply waits 0-1.2 ms.
      out_leg = 45e3 + 200e3 * u(rng);
      in_leg = 45e3 + 1150e3 * u(rng);
    }
    if (u(rng) < outlier_fraction) (u(rng) < 0.5 ? out_leg : in_leg) += stall(rng);
    // As seen 2026-12-05: for minutes at a time the firmware holds 75-90% of
    // requests for 1.5-5 ms before reading its clock.
    if (deferrals && t > seconds * 0.1 && u(rng) < 0.9)
      out_leg += 1.5e6 + 3.5e6 * u(rng);
    est.Add(ClockSample{At(host_read - static_cast<int64_t>(out_leg)),
                        At(host_read + static_cast<int64_t>(in_leg)), dev});
  }
  const ClockFit fit = est.Fit();
  *fit_out = fit;
  double worst = 0;
  for (double t = 0; t <= seconds; t += 0.01) {
    const uint64_t dev = device0 + static_cast<uint64_t>(t * 1e9);
    worst = std::max(worst,
                     std::fabs(double(fit.ToHostNs(dev) - truth(dev))) / 1e3);
  }
  return worst;
}

}  // namespace

int main() {
  {
    ClockEstimator est;
    ClockFit fit;
    const double worst = Simulate(est, 40.0, 30.0, 0.2, &fit);
    std::printf("30 s, +40 ppm, 20%% stalled exchanges:\n");
    Check(fit.valid && fit.rate_fitted, "fit valid with rate", fit.rate_fitted, 1);
    Check(std::fabs(fit.SkewPpm() - 40.0) < 2.0, "skew error (ppm)",
          fit.SkewPpm() - 40.0, 2.0);
    Check(worst < 25.0, "worst mapping error over run (us)", worst, 25.0);
    Check(fit.rtt_cutoff_us < 500.0, "rtt cutoff excludes stalls (us)",
          fit.rtt_cutoff_us, 500.0);
  }
  {
    ClockEstimator est;
    ClockFit fit;
    const double worst = Simulate(est, -25.0, 1.0, 0.2, &fit);
    std::printf("1 s, -25 ppm (too short to fit rate):\n");
    Check(fit.valid && !fit.rate_fitted, "offset-only fit", fit.rate_fitted, 0);
    Check(worst < 50.0, "worst mapping error over run (us)", worst, 50.0);
  }
  {
    ClockEstimator est;
    ClockFit fit;
    const double worst = Simulate(est, -24.0, 30.0, 0.0, &fit, true);
    std::printf("30 s, -24 ppm, asymmetric legs (T265-like):\n");
    Check(fit.bounded, "bounded offset", fit.bounded, 1);
    Check(fit.midpoint_bias_us > 20.0, "midpoint bias detected (us)",
          fit.midpoint_bias_us, 20.0);
    Check(worst < 0.5 * fit.midpoint_bias_us,
          "bounded error < half the midpoint bias (us)", worst,
          0.5 * fit.midpoint_bias_us);
    Check(worst <= fit.UncertaintyUs() + 5.0, "error within stated bound (us)",
          worst - fit.UncertaintyUs(), 5.0);
  }
  {
    ClockEstimator est;
    ClockFit fit;
    const double worst =
        Simulate(est, -23.0, 60.0, 0.0, &fit, /*t265_like=*/true,
                 /*deferrals=*/true);
    std::printf("60 s, -23 ppm, 90%% of requests deferred after the first 10%%:\n");
    Check(std::fabs(fit.midpoint_skew_ppm + 23.0) > 3.0,
          "midpoint fit is fooled (ppm error)", fit.midpoint_skew_ppm + 23.0,
          3.0);
    Check(fit.rate_from_brackets, "rate from brackets", fit.rate_from_brackets,
          1);
    Check(std::fabs(fit.SkewPpm() + 23.0) < 1.0, "bracket skew error (ppm)",
          fit.SkewPpm() + 23.0, 1.0);
    Check(worst < 30.0, "worst mapping error over run (us)", worst, 30.0);
  }
  {
    ClockEstimator est(/*window=*/100);
    ClockFit fit;
    Simulate(est, 0.0, 30.0, 0.0, &fit);
    std::printf("window limit:\n");
    Check(fit.samples_total == 100, "samples kept", double(fit.samples_total),
          100);
  }
  {
    ClockEstimator est;
    Check(!est.Fit().valid, "empty estimator invalid", 0, 0);
  }
  std::printf(failures ? "FAILED (%d)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
