// Copied from the realsense repo (commit 5c032ee), namespace realsense -> jetson_imx296.
// MIT licence. See README "Provenance".
#include "jetson_imx296/core/buffer_allocator.h"

#include <cstdlib>

namespace jetson_imx296 {
namespace {
constexpr size_t kPage = 4096;
}  // namespace

void* HostAllocator::Allocate(size_t bytes) {
  const size_t rounded = (bytes + kPage - 1) / kPage * kPage;
  return std::aligned_alloc(kPage, rounded);
}

void HostAllocator::Deallocate(void* ptr, size_t /*bytes*/) { std::free(ptr); }

BufferAllocator& DefaultAllocator() {
  static HostAllocator allocator;
  return allocator;
}

}  // namespace jetson_imx296
