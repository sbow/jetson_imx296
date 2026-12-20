// SPDX-License-Identifier: MIT
/// @file pair.h
/// @brief Matching the frames of two free-running IMX296 cameras by
/// timestamp, and the arithmetic to measure their relative timing.
///
/// Without trigger wiring each camera runs from its own crystal. With the
/// same frame-rate setting they deliver the same nominal rate, but the
/// crystals differ by some ppm, so the offset between the cameras' frames
/// drifts steadily and wraps around once per (period / drift). FramePairer
/// matches each frame with the other camera's nearest frame; offsets come
/// out wrapped into one period, and UnwrapOffsets() turns them into a
/// continuous series for a drift fit.
///
/// Timestamps are any one clock for both cameras, in ns; Frame::counter_ns
/// (the hardware system counter, not slewed by NTP) is the natural choice.
///
/// CUDA-free (see README "Design invariants").

#ifndef GSCAM_IMX296_PAIR_H_
#define GSCAM_IMX296_PAIR_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace gscam::imx296 {

/// One frame's identity for pairing.
struct Stamp {
  uint32_t sequence = 0;
  int64_t t_ns = 0;
};

/// A frame from camera 0 and the matching frame from camera 1.
struct MatchedPair {
  Stamp a;            ///< Camera 0.
  Stamp b;            ///< Camera 1.
  int64_t offset_ns;  ///< b.t_ns - a.t_ns, |offset| <= tolerance.
};

/// Matches two timestamp streams online. Each stream must arrive in time
/// order; the two may interleave arbitrarily. A frame is paired with the
/// other stream's first frame within the tolerance; a frame that cannot be
/// matched any more (the other stream has moved past it) is counted as
/// unmatched. Not thread-safe.
class FramePairer {
 public:
  /// @p tolerance_ns: largest |offset| accepted; half a frame period pairs
  /// every frame of two equal-rate cameras.
  explicit FramePairer(int64_t tolerance_ns) : tolerance_ns_(tolerance_ns) {}

  /// Adds a frame of camera @p cam (0 or 1) and appends any pairs it
  /// completes to @p out.
  void Push(int cam, const Stamp& stamp, std::vector<MatchedPair>* out);

  uint64_t pairs() const { return pairs_; }
  uint64_t unmatched(int cam) const { return unmatched_[cam & 1]; }

 private:
  int64_t tolerance_ns_;
  std::deque<Stamp> pending_[2];
  uint64_t pairs_ = 0;
  uint64_t unmatched_[2] = {0, 0};
};

/// @p offset wrapped into [-period/2, period/2).
double WrapOffset(double offset, double period);

/// Removes the jumps of +-period that wrapped offsets make when the phase
/// crosses half a period, so the result is continuous.
std::vector<double> UnwrapOffsets(const std::vector<double>& offsets,
                                  double period);

/// Least-squares line y = intercept + slope * x.
struct LineFit {
  double slope = 0;
  double intercept = 0;
  double residual_sd = 0;  ///< Standard deviation of y - fit.
  size_t n = 0;
  bool ok() const { return n >= 2; }
};
LineFit FitLine(const std::vector<double>& x, const std::vector<double>& y);

/// Frame period the sensor delivers for a frame-rate setting, in ns: the
/// driver rounds to whole lines (VMAX), so it can differ from 1e9 / fps.
double NominalFramePeriodNs(double fps);

}  // namespace gscam::imx296

#endif  // GSCAM_IMX296_PAIR_H_
