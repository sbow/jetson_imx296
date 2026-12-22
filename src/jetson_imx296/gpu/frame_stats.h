// Copied from the realsense repo (commit 5c032ee), namespace realsense::cuda -> jetson_imx296::gpu.
// MIT licence. See README "Provenance". Extended here with the IMX296 RAW10
// variant (ComputeRaw10*).
/// @file frame_stats.h
/// @brief Minimal GPU consumer for 8-bit images: sum, min and max computed by
/// a CUDA kernel reading the frame in place. Used to verify the zero-GPU-copy
/// path and to time it. Part of the optional jetson_imx296_gpu module; no CUDA types in
/// this header.

#ifndef JETSON_IMX296_GPU_FRAME_STATS_H_
#define JETSON_IMX296_GPU_FRAME_STATS_H_

#include <cstdint>
#include <memory>
#include <string>

namespace jetson_imx296::gpu {

struct FrameStats {
  uint64_t sum = 0;
  uint32_t min = 0;
  uint32_t max = 0;
  double Mean(int width, int height) const {
    return width > 0 && height > 0 ? double(sum) / (double(width) * height) : 0.0;
  }
};

/// Same statistics on the CPU, as the reference for verification.
FrameStats ComputeFrameStatsCpu(const uint8_t* image, int width, int height,
                                int stride);

/// Same statistics over the sensor values (word >> 6, 0..1023) of an IMX296
/// frame (see imx296/pixel.h); @p stride_bytes between rows.
FrameStats ComputeRaw10StatsCpu(const uint16_t* image, int width, int height,
                                int stride_bytes);

/// Owns a CUDA stream, timing events and a small device result buffer.
/// Not thread-safe; use one instance per thread.
class GpuFrameStats {
 public:
  static std::unique_ptr<GpuFrameStats> Create(int device, std::string* error);
  ~GpuFrameStats();

  /// Computes statistics of the Y8 image at GPU address @p device_image (e.g.
  /// from CudaPinnedAllocator::DevicePointer) and blocks until done.
  /// @param kernel_ms receives the GPU execution time of the kernel.
  bool Compute(const void* device_image, int width, int height, int stride,
               FrameStats* out, float* kernel_ms, std::string* error);

  /// Statistics of the IMX296 sensor values of the frame at GPU address
  /// @p device_image. The 10-bit shift happens inside the kernel, so the GPU
  /// reads the frame exactly as VI wrote it: no CPU pass, no copy.
  bool ComputeRaw10(const void* device_image, int width, int height,
                    int stride_bytes, FrameStats* out, float* kernel_ms,
                    std::string* error);

 private:
  GpuFrameStats() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace jetson_imx296::gpu

#endif  // JETSON_IMX296_GPU_FRAME_STATS_H_
