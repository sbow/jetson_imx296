// Copied from the realsense repo (commit 5c032ee), namespace realsense -> gscam.
// MIT licence. See README "Provenance".
/// @file frame_stats.h
/// @brief Minimal GPU consumer for 8-bit images: sum, min and max computed by
/// a CUDA kernel reading the frame in place. Used to verify the zero-GPU-copy
/// path and to time it. Part of the optional gs_cuda module; no CUDA types in
/// this header.

#ifndef REALSENSE_CUDA_FRAME_STATS_H_
#define REALSENSE_CUDA_FRAME_STATS_H_

#include <cstdint>
#include <memory>
#include <string>

namespace gscam::cuda {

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

 private:
  GpuFrameStats() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace gscam::cuda

#endif  // REALSENSE_CUDA_FRAME_STATS_H_
