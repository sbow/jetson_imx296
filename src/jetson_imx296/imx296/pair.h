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

#ifndef JETSON_IMX296_IMX296_PAIR_H_
#define JETSON_IMX296_IMX296_PAIR_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace jetson_imx296::imx296 {

/// One frame's identity for pairing.
struct Stamp {
  uint32_t sequence = 0;  ///< Frame::sequence; carried through, not used.
  int64_t t_ns = 0;       ///< Timestamp, ns, same clock for both cameras.
};

/// A frame from camera 0 and the matching frame from camera 1.
struct MatchedPair {
  Stamp a;                ///< Camera 0.
  Stamp b;                ///< Camera 1.
  int64_t offset_ns = 0;  ///< b.t_ns - a.t_ns, ns; |offset| <= tolerance.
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

  /// Adds a frame of camera @p cam (0 or 1; only the low bit is used) and
  /// appends any pairs it completes to @p out (may be nullptr: counts
  /// only). Frames wait in a per-camera queue until the other camera's
  /// frames decide them; the queue is unbounded, so if one camera stops
  /// delivering, the other's frames accumulate (one per Push).
  void Push(int cam, const Stamp& stamp, std::vector<MatchedPair>* out);

  /// Pairs found since construction.
  uint64_t pairs() const { return pairs_; }
  /// Frames of camera @p cam (low bit used) dropped without a match.
  /// Frames still queued are not counted.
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
  double slope = 0;        ///< Units of y per unit of x.
  double intercept = 0;    ///< y at x = 0.
  /// RMS of y - fit: sqrt(sum of squared residuals / n), no
  /// degrees-of-freedom correction.
  double residual_sd = 0;
  size_t n = 0;            ///< Points used; 0 if the fit failed.
  bool ok() const { return n >= 2; }
};
/// Fits the first min(x.size(), y.size()) points (x is centred internally,
/// so large values such as ns timestamps are fine). Returns a fit with
/// n = 0 (ok() false, all fields 0) for fewer than 2 points or when every
/// x is equal.
LineFit FitLine(const std::vector<double>& x, const std::vector<double>& y);

/// Decides when to lengthen one frame of one camera so that the paired
/// offset (camera 1 - camera 0) stays at a target: phase steering without
/// trigger wiring. Frames can only be lengthened (the driver's frame rate
/// tops out at 60 fps, VMAX 1125), so it delays whichever camera is ahead:
/// offset too large -> lengthen camera 0; too small -> lengthen camera 1.
/// A change of L lines shifts that camera's later frames by L line times.
///
/// The effect shows in the timestamps some frames after the write
/// (measured: the 3rd frame after the callback that wrote it), so after
/// each action the controller waits @c holdoff_pairs pairs before deciding
/// again. It decides on the mean of @c average_pairs offsets: a correction
/// is a whole line, so with single noisy samples and a deadband of half a
/// line it would land next to the opposite edge and bounce back.
///
/// Pure arithmetic; the caller writes the VMAX change and restores it in
/// the next frame callback (tools/imx296_steer.cc --lock). Not thread-safe.
class PhaseLockController {
 public:
  /// Tuning; imx296_steer --lock uses the defaults (60 fps, HMAX 1100).
  struct Config {
    double line_ns = 14814.8148;  ///< HMAX 1100 / 74.25 MHz.
    double target_ns = 0;         ///< Wanted offset, camera 1 - camera 0.
    double deadband_lines = 0.6;  ///< Act when |mean error| exceeds this.
    int average_pairs = 15;       ///< Offsets averaged per decision.
    int max_lines = 1000;         ///< Largest single correction.
    int holdoff_pairs = 6;        ///< Pairs to wait after an action.
  };
  /// What Update() asks the caller to do.
  struct Action {
    int cam = -1;   ///< Camera to lengthen; -1 = none.
    int lines = 0;  ///< Lines to add to one of its frames, 1..max_lines.
  };

  explicit PhaseLockController(const Config& config) : config_(config) {}

  /// Feeds one pair; returns what to do now. Pairs arriving during the
  /// holdoff are ignored (not averaged).
  Action Update(const MatchedPair& pair);

  /// Actions (corrections) returned so far.
  uint64_t actions() const { return actions_; }
  /// Total lines Update() has asked to add to camera @p cam (low bit used).
  int64_t lines_added(int cam) const { return lines_added_[cam & 1]; }

 private:
  Config config_;
  int wait_ = 0;
  int count_ = 0;
  double sum_ = 0;
  uint64_t actions_ = 0;
  int64_t lines_added_[2] = {0, 0};
};

/// Frame period the sensor delivers for a frame-rate setting, in ns: the
/// driver rounds to whole lines (VMAX), so it can differ from 1e9 / fps.
double NominalFramePeriodNs(double fps);

}  // namespace jetson_imx296::imx296

#endif  // JETSON_IMX296_IMX296_PAIR_H_
