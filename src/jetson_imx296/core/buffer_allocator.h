// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
/// @file buffer_allocator.h
/// @brief Pluggable allocator for USB transfer / frame buffers.
///
/// Transports write incoming data straight into buffers obtained here, so the
/// allocator decides where frames land: plain host memory by default, or (in
/// a separate, optional CUDA module) pinned/mapped memory the GPU can read
/// without another copy. Core code never depends on CUDA.

#ifndef JETSON_IMX296_CORE_BUFFER_ALLOCATOR_H_
#define JETSON_IMX296_CORE_BUFFER_ALLOCATOR_H_

#include <cstddef>

namespace jetson_imx296 {

/// Allocates and frees large, long-lived I/O buffers.
class BufferAllocator {
 public:
  virtual ~BufferAllocator() = default;
  /// Returns a buffer of at least @p bytes, or nullptr on failure.
  virtual void* Allocate(size_t bytes) = 0;
  /// Frees a buffer returned by Allocate() with the same @p bytes.
  virtual void Deallocate(void* ptr, size_t bytes) = 0;
  /// Short name for logs, e.g. "host" or "cuda-pinned".
  virtual const char* Name() const = 0;
};

/// Page-aligned ordinary host memory.
class HostAllocator final : public BufferAllocator {
 public:
  void* Allocate(size_t bytes) override;
  void Deallocate(void* ptr, size_t bytes) override;
  const char* Name() const override { return "host"; }
};

/// Process-wide default HostAllocator instance.
BufferAllocator& DefaultAllocator();

}  // namespace jetson_imx296

#endif  // JETSON_IMX296_CORE_BUFFER_ALLOCATOR_H_
