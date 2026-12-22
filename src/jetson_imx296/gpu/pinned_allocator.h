// Copied from the realsense repo (commit 5c032ee), namespace realsense::cuda -> jetson_imx296::gpu.
// MIT licence. See README "Provenance".
/// @file pinned_allocator.h
/// @brief BufferAllocator backed by CUDA mapped pinned host memory.
///
/// Part of the optional jetson_imx296_gpu module. Depends on jetson_imx296_core only; device
/// libraries never include this (see README "Design invariants"). This header
/// deliberately exposes no CUDA types, so tools can use it without CUDA
/// headers.
///
/// How frames reach the GPU with this allocator:
///  - The USB stack copies each completed transfer into these buffers (one
///    kernel-side copy; see README "CUDA module").
///  - Jetson (integrated GPU): CPU and GPU share DRAM; kernels read the buffer
///    in place via DevicePointer(). No GPU copy.
///  - Discrete GPU: kernels read the buffer in place over PCIe via
///    DevicePointer(), or the caller copies it to device memory.

#ifndef JETSON_IMX296_GPU_PINNED_ALLOCATOR_H_
#define JETSON_IMX296_GPU_PINNED_ALLOCATOR_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "jetson_imx296/core/buffer_allocator.h"

namespace jetson_imx296::gpu {

/// Allocates page-locked, GPU-mapped, portable host memory (cudaHostAlloc with
/// cudaHostAllocMapped | cudaHostAllocPortable). Thread-safe.
class CudaPinnedAllocator final : public BufferAllocator {
 public:
  /// Creates an allocator for CUDA device @p device. Fails (nullptr + @p error)
  /// if there is no usable device or it cannot map host memory.
  static std::unique_ptr<CudaPinnedAllocator> Create(int device,
                                                     std::string* error);
  ~CudaPinnedAllocator() override;

  void* Allocate(size_t bytes) override;
  void Deallocate(void* ptr, size_t bytes) override;
  const char* Name() const override { return "cuda-pinned"; }

  /// GPU address aliasing @p host, which may point anywhere inside a buffer
  /// returned by Allocate(). Returns nullptr if @p host is not ours.
  void* DevicePointer(const void* host) const;

  int device() const { return device_; }
  const std::string& device_name() const { return device_name_; }
  /// True for integrated GPUs (e.g. Jetson), where host and device memory are
  /// the same physical DRAM.
  bool integrated() const { return integrated_; }
  /// Last CUDA error from Allocate(), for diagnostics.
  std::string last_error() const;

 private:
  CudaPinnedAllocator(int device, std::string name, bool integrated)
      : device_(device), device_name_(std::move(name)), integrated_(integrated) {}

  const int device_;
  const std::string device_name_;
  const bool integrated_;
  mutable std::mutex mu_;
  std::map<uintptr_t, size_t> allocations_;  ///< base address -> bytes
  std::string last_error_;
};

}  // namespace jetson_imx296::gpu

#endif  // JETSON_IMX296_GPU_PINNED_ALLOCATOR_H_
