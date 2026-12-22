// SPDX-License-Identifier: MIT
/// @file camera.h
/// @brief Capture and controls for one IMX296 camera through NVIDIA's VI
/// V4L2 device and the `nv_imx296` driver.
///
/// What the library takes care of (each found on hardware; docs/learnings.md
/// "Bring-up on hardware"):
///  - Finding the device by name, not number (discovery.h).
///  - The row stride: VI zeroes the last 32 bytes of rows whose end is not
///    64-byte aligned, without flagging the frame. Open() sets the VI control
///    `preferred_stride` to width * 2 rounded up to 64 bytes (2944) and
///    fails if the bytesperline VI then reports is not a multiple of 64.
///  - The format: the device says RG10 (Bayer), because NVIDIA's framework
///    has no mono format; the data is mono (pixel.h).
///  - Frames VI flags as errors are counted and re-queued, never delivered.
///
///  - Timestamps: VI stamps frames with the system counter (CNTVCT, time
///    since SoC power-on), not CLOCK_MONOTONIC as V4L2 claims; the library
///    converts them.
///  - Frames VI skips because no buffer was free leave no sequence gap; the
///    library counts them from timestamp gaps (StreamStats::missed).
///
/// Buffers: V4L2 USERPTR into memory from StreamConfig::allocator (default:
/// ordinary cached host memory). With jetson_imx296::gpu::CudaPinnedAllocator the
/// GPU reads frames in place (`allocator->DevicePointer(frame.data)`), with
/// no copy (verified). VI's own buffers (StreamConfig::mmap_buffers) are
/// mapped uncached: a CPU pass over a frame takes 3.5 ms instead of 0.4 ms.
///
/// CUDA-free (see README "Design invariants").

#ifndef JETSON_IMX296_IMX296_CAMERA_H_
#define JETSON_IMX296_IMX296_CAMERA_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "jetson_imx296/core/buffer_allocator.h"
#include "jetson_imx296/core/clock_sync.h"
#include "jetson_imx296/core/realtime.h"
#include "jetson_imx296/imx296/discovery.h"

namespace jetson_imx296::imx296 {

/// Result of a device request: a value, or an error string.
template <typename T>
struct Result {
  bool ok = false;
  T value{};
  std::string error;
};

inline constexpr int kWidth = 1456;   ///< Active pixels per row.
inline constexpr int kHeight = 1088;  ///< Rows per frame.

/// The capture format VI was given.
struct Format {
  int width = 0;
  int height = 0;
  uint32_t stride_bytes = 0;  ///< Bytes from one row to the next.
  uint32_t size_bytes = 0;    ///< Bytes per frame buffer.
};

/// One V4L2 control of the camera's video node.
struct ControlInfo {
  uint32_t id = 0;  ///< V4L2 control id.
  /// The driver's name as v4l2-ctl prints it: lower case, runs of other
  /// characters as "_" (e.g. "Preferred Stride" -> "preferred_stride").
  std::string name;
  std::string label;  ///< The driver's name, e.g. "Preferred Stride".
  int64_t minimum = 0;        ///< Range as the driver reports it.
  int64_t maximum = 0;
  int64_t step = 0;
  int64_t default_value = 0;
  bool is_int64 = false;      ///< V4L2_CTRL_TYPE_INTEGER64.
  bool read_only = false;     ///< V4L2_CTRL_FLAG_READ_ONLY.
};

/// Exposure settings, in the units of the driver's controls. Unset fields
/// are left unchanged.
struct Controls {
  std::optional<int64_t> gain;         ///< 0.1 dB, 0..480 (0-48 dB).
  /// Microseconds, 29..1000000 accepted. The driver rounds to whole lines
  /// (14.815 us) and clamps to the frame time (VMAX lines: about 16.6 ms at
  /// 60 fps); it does not lower the frame rate to fit a longer exposure.
  std::optional<int64_t> exposure_us;
  std::optional<double> frame_rate;    ///< Frames per second, 1..60.
};

/// One image. @c data is only valid during the callback.
struct Frame {
  int port = -1;          ///< CameraNodes::port (0 = CAM0, 1 = CAM1).
  uint32_t sequence = 0;  ///< V4L2 sequence; gaps mean dropped frames.
  /// Start of frame (the frame-start packet reaching VI, about the end of
  /// exposure on this global-shutter sensor), converted to CLOCK_MONOTONIC
  /// (the HostClock). Verified: dequeue comes one readout (~16.1 ms) later.
  HostClock::time_point timestamp;
  /// The same instant as VI reported it: system-counter (CNTVCT) time in ns,
  /// counted from SoC power-on.
  uint64_t counter_ns = 0;
  HostClock::time_point host_time;  ///< When the library dequeued it.
  int width = 0;           ///< Pixels; Format::width.
  int height = 0;          ///< Rows; Format::height.
  uint32_t stride_bytes = 0;  ///< Bytes from one row to the next (Format).
  const uint16_t* data = nullptr;  ///< First pixel; see pixel.h for layout.
  uint32_t size_bytes = 0;  ///< Bytes VI wrote (V4L2 bytesused).
};

/// How Imx296Camera::StartStreaming() streams.
struct StreamConfig {
  int buffers = 4;  ///< V4L2 buffers requested (the driver may adjust; >= 2).
  /// Where VI writes frames (V4L2 USERPTR); must outlive streaming.
  /// nullptr: jetson_imx296::DefaultAllocator() (cached host memory).
  BufferAllocator* allocator = nullptr;
  /// Use VI's own buffers (V4L2 MMAP) instead; ignores @c allocator. They
  /// are mapped uncached, so CPU reads are about 9x slower.
  bool mmap_buffers = false;
  /// For the capture thread; a failure to apply it is reported through
  /// on_event and streaming continues.
  ThreadSchedule thread_schedule;
  Controls controls;  ///< Applied with SetControls() before streaming starts.
  /// Called on the capture thread for every good frame; see Imx296Camera.
  std::function<void(const Frame&)> on_frame;
  /// Called on the capture thread with a description of a problem (stall,
  /// VI error, skipped frames, ioctl failure), prefixed with the sensor name.
  std::function<void(const std::string&)> on_event;
  /// Report a stall when no frame came for this long, ms (checked every
  /// 100 ms; reported once per stall).
  int stall_ms = 1000;
};

/// Counters of the capture thread. Atomic: readable from any thread while
/// streaming. Never reset: they accumulate over every stream of the camera.
struct StreamStats {
  std::atomic<uint64_t> frames{0};        ///< Delivered.
  std::atomic<uint64_t> dropped{0};       ///< Sequence gaps.
  /// Frames VI skipped without a sequence gap (no free buffer, e.g. a slow
  /// on_frame): timestamp gaps longer than 1.5 frame periods. The period is
  /// nominal, 1e9 / frame_rate, from the control's value at StartStreaming()
  /// and from each later SetControl() of it through this object; a change
  /// made another way (e.g. v4l2-ctl) is not seen.
  std::atomic<uint64_t> missed{0};
  std::atomic<uint64_t> error_frames{0};  ///< Flagged by VI, not delivered.
  std::atomic<uint64_t> stalls{0};        ///< stall_ms passed with no frame.
};

/// One camera: controls and streaming.
///
/// Lifecycle: Open()/OpenPort() -> optional control calls ->
/// StartStreaming() -> StopStreaming(); a stream can be started again. The
/// destructor calls StopStreaming().
///
/// Threading: StartStreaming() starts a capture thread, which calls
/// StreamConfig::on_frame and on_event. A frame's buffer goes back to VI
/// only when on_frame returns, so a slow on_frame makes VI skip frames
/// (StreamStats::missed). GetControl(), SetControl() and SetControls() may
/// be called from any thread, including from on_frame (imx296_steer does,
/// to lengthen single frames); concurrent SetControls() calls are not
/// serialized against each other. stats() and streaming() may be read from
/// any thread. StartStreaming() and StopStreaming() are for one controlling
/// thread; StopStreaming() joins the capture thread, so calling it from
/// on_frame or on_event throws std::system_error from the capture thread
/// (std::terminate).
class Imx296Camera {
 public:
  /// Opens the camera and sets the capture format and stride (see the file
  /// comment). Returns nullptr and sets @p error on failure.
  static std::unique_ptr<Imx296Camera> Open(const CameraNodes& nodes,
                                            std::string* error);
  /// Opens the camera on @p port (0 = CAM0, 1 = CAM1), found with
  /// FindCamera(). Returns nullptr and sets @p error on failure.
  static std::unique_ptr<Imx296Camera> OpenPort(int port, std::string* error);
  /// Stops streaming (StopStreaming()) and closes the device.
  ~Imx296Camera();
  Imx296Camera(const Imx296Camera&) = delete;
  Imx296Camera& operator=(const Imx296Camera&) = delete;

  /// The device nodes this camera was opened with.
  const CameraNodes& nodes() const { return nodes_; }
  /// The capture format set by Open(); fixed for the object's lifetime.
  const Format& format() const { return format_; }

  /// Every control of the video node (sensor and VI), in driver order.
  std::vector<ControlInfo> ListControls() const;
  /// Control by v4l2-ctl name ("gain", "exposure", "frame_rate", ...).
  std::optional<ControlInfo> FindControl(const std::string& name) const;
  /// Current value of a control by v4l2-ctl name, in the driver's units.
  /// Fails for an unknown name or a failed VIDIOC_G_EXT_CTRLS.
  Result<int64_t> GetControl(const std::string& name) const;
  /// Sets a control by v4l2-ctl name, in the driver's units (frame_rate:
  /// fps x 1e6). Outside streaming the driver stores the value and writes
  /// it to the sensor at stream start; while streaming it takes effect
  /// immediately. Returns false and sets @p error on failure.
  bool SetControl(const std::string& name, int64_t value, std::string* error);
  /// Sets the fields of @p controls that have a value. With more than one,
  /// they are written inside the sensor's register hold (the driver's
  /// group_hold control), so they all take effect on the same frame.
  /// Order: frame rate, exposure, gain. Stops at the first failure; earlier
  /// fields stay applied (the hold is still released).
  bool SetControls(const Controls& controls, std::string* error);
  /// Current gain, exposure and frame rate as the driver reports them.
  Result<Controls> GetControls() const;

  /// Applies @p config.controls (SetControls()), allocates and queues the
  /// buffers, turns the stream on and starts the capture thread. On failure
  /// returns the error with buffers released; controls already applied
  /// stay applied. Fails if already streaming.
  Result<bool> StartStreaming(StreamConfig config);
  /// Stops the capture thread (blocks until it has joined: up to one
  /// on_frame call plus 100 ms), turns the stream off and frees the
  /// buffers. No-op when not streaming. Not from on_frame/on_event (see the
  /// class comment).
  void StopStreaming();
  /// True from a successful StartStreaming() until StopStreaming(); not
  /// cleared by stalls or errors.
  bool streaming() const { return streaming_; }
  /// Counters of the capture thread; see StreamStats.
  const StreamStats& stats() const { return stats_; }

 private:
  Imx296Camera() = default;
  bool Init(std::string* error);
  void Run();
  void Event(const std::string& message);
  void ReleaseBuffers();

  CameraNodes nodes_;
  int fd_ = -1;
  Format format_;
  std::map<std::string, ControlInfo> controls_;
  StreamConfig config_;
  std::vector<void*> bufs_;
  size_t buf_len_ = 0;
  bool userptr_ = false;
  std::thread thread_;
  std::atomic<int64_t> period_ns_{0};  ///< Expected frame period, for `missed`.
  std::atomic<bool> streaming_{false};
  std::atomic<bool> stop_{false};
  StreamStats stats_;
};

}  // namespace jetson_imx296::imx296

#endif  // JETSON_IMX296_IMX296_CAMERA_H_
