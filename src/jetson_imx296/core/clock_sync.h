// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
/// @file clock_sync.h
/// @brief Maps a device's free-running clock onto the host's steady clock.
///
/// A device stamps its data with its own clock (for the T265: nanoseconds
/// since firmware boot). To compare those stamps with host time — to measure
/// delivery latency, or to fuse with other sensors — sample both clocks in a
/// request/response exchange and fit a line through the samples:
///
///     host_ns = origin_host_ns + (device_ns - origin_device_ns) * rate
///
/// Each exchange brackets the device reading between @c host_send and
/// @c host_receive. The rate is fitted by least squares through the
/// midpoints of the fastest exchanges (a constant midpoint bias does not
/// affect the slope). The offset is then pinned by the brackets themselves:
/// with a correct line, every exchange's device reading maps inside its own
/// bracket, which bounds the offset to a window (usually far narrower than any
/// single round trip). The offset is the centre of that window.
///
/// Why not the midpoint: it assumes the request and response legs take equal
/// time. On the T265 they do not: the device reads its clock ~0.1 ms after the
/// request, then the response waits ~0.65 ms (median) for the host, so
/// midpoints map device time ~0.1 ms too late. The midpoint fit is kept as
/// the fallback when the brackets are inconsistent with a straight line.
///
/// Device-agnostic and CUDA-free (see README "Design invariants").

#ifndef JETSON_IMX296_CORE_CLOCK_SYNC_H_
#define JETSON_IMX296_CORE_CLOCK_SYNC_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace jetson_imx296 {

/// Host clock used for all host-side timestamps (CLOCK_MONOTONIC on Linux).
using HostClock = std::chrono::steady_clock;

/// Nanoseconds since the HostClock epoch.
inline int64_t HostNs(HostClock::time_point t) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             t.time_since_epoch())
      .count();
}

/// One request/response exchange that read the device clock.
struct ClockSample {
  HostClock::time_point host_send;     ///< Just before the request was sent.
  HostClock::time_point host_receive;  ///< Just after the response arrived.
  /// Device clock reading in the response (same clock as the device's
  /// sample stamps, e.g. T265 device_ns).
  uint64_t device_ns = 0;

  double RoundTripUs() const {
    return std::chrono::duration<double, std::micro>(host_receive - host_send)
        .count();
  }
  /// Best single guess of the host time at which the device read its clock.
  int64_t HostMidpointNs() const {
    return HostNs(host_send) + (HostNs(host_receive) - HostNs(host_send)) / 2;
  }
};

/// A fitted device-to-host clock mapping plus quality figures. Cheap to copy;
/// safe to hand to other threads by value.
struct ClockFit {
  bool valid = false;
  bool rate_fitted = false;  ///< false: offset only (rate fixed at 1).
  uint64_t origin_device_ns = 0;
  int64_t origin_host_ns = 0;
  double rate = 1.0;  ///< Host ns per device ns.

  size_t samples_total = 0;  ///< Samples in the window.
  size_t samples_used = 0;   ///< Fastest samples the line was fitted to.
  double span_s = 0;         ///< Device-time span of the used samples.
  double rtt_min_us = 0, rtt_median_us = 0, rtt_p99_us = 0, rtt_max_us = 0;
  double rtt_cutoff_us = 0;  ///< Samples slower than this were not used.
  double residual_rms_us = 0;      ///< Of used samples' midpoints vs. the line.
  double residual_max_abs_us = 0;
  /// True if every exchange in the window is consistent with the line and
  /// the offset is the centre of the feasible window; false = midpoint fit.
  bool bounded = false;
  /// Width of the feasible offset window (bounded), or by how much the
  /// brackets contradict each other (not bounded; e.g. a clock that is not
  /// linear over the window).
  double offset_window_us = 0;
  /// Midpoint-fit offset minus the bounded offset: how late midpoints map
  /// device time, i.e. half the response leg minus half the request leg.
  double midpoint_bias_us = 0;
  /// True if the rate also came from the brackets (bounded, rate fitted):
  /// the line that leaves the widest offset window inside every bracket.
  /// Immune to exchanges whose request or response was held up, however
  /// many there are. False: rate from least squares on fastest midpoints.
  bool rate_from_brackets = false;
  /// Skew of the least-squares midpoint fit, for comparison (ppm).
  double midpoint_skew_ppm = 0;

  /// Device-time stamp converted to host nanoseconds (HostNs scale).
  int64_t ToHostNs(uint64_t device_ns) const {
    const double dx = static_cast<double>(
        static_cast<int64_t>(device_ns - origin_device_ns));
    return origin_host_ns + static_cast<int64_t>(dx * rate);
  }
  HostClock::time_point ToHost(uint64_t device_ns) const {
    return HostClock::time_point(std::chrono::nanoseconds(ToHostNs(device_ns)));
  }
  /// Device clock rate error relative to the host clock, parts per million
  /// (positive: the device clock runs slow relative to the host).
  double SkewPpm() const { return (rate - 1.0) * 1e6; }
  /// Worst-case error of ToHostNs() near the samples, in microseconds: half
  /// the feasible window if bounded, else half the round-trip cutoff.
  double UncertaintyUs() const {
    return bounded ? offset_window_us / 2 : rtt_cutoff_us / 2;
  }
};

/// Accumulates ClockSamples in a sliding window and fits a ClockFit.
/// Not thread-safe; publish Fit() results to other threads by value.
class ClockEstimator {
 public:
  /// @param window        most recent samples kept (0 = unlimited).
  /// @param keep_fraction fraction of the window, fastest round trips first,
  ///                      used for the fit (clamped to [0.05, 1]).
  /// @param min_rate_span_s fit the rate only once the used samples span at
  ///                      least this much device time; before that, fit the
  ///                      offset alone (rate = 1).
  explicit ClockEstimator(size_t window = 1200, double keep_fraction = 0.25,
                          double min_rate_span_s = 2.0);

  void Add(const ClockSample& sample);
  void Clear() { samples_.clear(); }
  size_t size() const { return samples_.size(); }

  /// Fits the current window. Invalid (valid == false) with no samples.
  ClockFit Fit() const;

 private:
  size_t window_;
  double keep_fraction_;
  double min_rate_span_s_;
  std::deque<ClockSample> samples_;
};

}  // namespace jetson_imx296

#endif  // JETSON_IMX296_CORE_CLOCK_SYNC_H_
