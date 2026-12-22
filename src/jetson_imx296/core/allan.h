// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
/// @file allan.h
/// @brief Overlapping Allan deviation of an inertial sensor's output, and the
/// three noise terms a filter (EKF, VIO) needs, read off the curve.
///
/// Record the sensor at rest, at a fixed rate, for much longer than the
/// longest averaging time of interest (an hour gives a usable curve to
/// ~15 min). For a rate signal w[k] sampled every tau0, with theta the
/// running integral, the overlapping Allan variance at tau = m * tau0 is
///
///     AVAR(tau) = sum_k (theta[k+2m] - 2 theta[k+m] + theta[k])^2
///                 / (2 tau^2 (N - 2m))
///
/// On a log-log plot of ADEV = sqrt(AVAR) against tau:
///  - slope -1/2: white noise on the output. N = ADEV(tau) * sqrt(tau), the
///    value of that line at tau = 1 s. Gyro: angle random walk (rad/s/sqrt(Hz)
///    = rad/sqrt(s)); accel: velocity random walk (m/s^2/sqrt(Hz)). This is
///    the continuous-time noise density filters ask for; the per-sample
///    standard deviation is N * sqrt(sample rate).
///  - flat bottom: bias instability B = min ADEV / 0.664.
///  - slope +1/2: rate random walk (bias random walk) K = ADEV(tau) *
///    sqrt(3 / tau), units/s/sqrt(Hz) (= units / sqrt(s) per second).
/// (IEEE Std 952-1997, Annex C.)
///
/// Device-agnostic and CUDA-free (see README "Design invariants").

#ifndef JETSON_IMX296_CORE_ALLAN_H_
#define JETSON_IMX296_CORE_ALLAN_H_

#include <cstddef>
#include <vector>

namespace jetson_imx296 {

/// One point of an Allan deviation curve.
struct AllanPoint {
  double tau_s = 0;
  double adev = 0;       ///< Same units as the input rate.
  size_t terms = 0;      ///< N - 2m: overlapping differences averaged.
};

/// Overlapping Allan deviation of @p rate (one value per tau0_s), at
/// averaging times spaced @p points_per_decade per decade from tau0 up to
/// @p max_fraction of the record length. Returns an empty curve for fewer
/// than 4 samples.
std::vector<AllanPoint> AllanDeviation(const std::vector<double>& rate,
                                       double tau0_s,
                                       int points_per_decade = 10,
                                       double max_fraction = 0.25);

/// Noise terms read off an Allan deviation curve (see file comment).
struct NoiseTerms {
  bool valid = false;
  double white = 0;           ///< N: units * sqrt(s) (= units / sqrt(Hz)).
  double white_slope = 0;     ///< Local log-log slope where N was read.
  double white_tau_s = 0;
  double bias_instability = 0;  ///< B: units.
  double bias_tau_s = 0;        ///< Where the curve bottoms out.
  bool has_random_walk = false;  ///< A +1/2 slope within 0.15 was found.
  double random_walk = 0;        ///< K: units / sqrt(s).
  double random_walk_slope = 0;
  double random_walk_tau_s = 0;
};

/// Reads N, B and (if the record is long enough to show it) K off @p curve.
/// N is read where the local slope is closest to -1/2 before the minimum; K
/// where it is closest to +1/2 after it.
NoiseTerms FitNoiseTerms(const std::vector<AllanPoint>& curve);

}  // namespace jetson_imx296

#endif  // JETSON_IMX296_CORE_ALLAN_H_
