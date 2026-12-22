// Copied from the realsense repo (commit 5c032ee), namespace realsense::cuda -> jetson_imx296::gpu.
// MIT licence. See README "Provenance".
#include "jetson_imx296/gpu/pinned_allocator.h"

#include <cuda_runtime.h>

namespace jetson_imx296::gpu {

std::unique_ptr<CudaPinnedAllocator> CudaPinnedAllocator::Create(
    int device, std::string* error) {
  int count = 0;
  if (cudaError_t rc = cudaGetDeviceCount(&count); rc != cudaSuccess) {
    *error = std::string("cudaGetDeviceCount: ") + cudaGetErrorString(rc);
    return nullptr;
  }
  if (device < 0 || device >= count) {
    *error = "CUDA device " + std::to_string(device) + " not present (" +
             std::to_string(count) + " found)";
    return nullptr;
  }
  cudaDeviceProp prop{};
  if (cudaError_t rc = cudaGetDeviceProperties(&prop, device);
      rc != cudaSuccess) {
    *error = std::string("cudaGetDeviceProperties: ") + cudaGetErrorString(rc);
    return nullptr;
  }
  if (!prop.canMapHostMemory) {
    *error = std::string(prop.name) + " cannot map host memory";
    return nullptr;
  }
  return std::unique_ptr<CudaPinnedAllocator>(
      new CudaPinnedAllocator(device, prop.name, prop.integrated != 0));
}

CudaPinnedAllocator::~CudaPinnedAllocator() {
  std::lock_guard lock(mu_);
  for (const auto& [base, bytes] : allocations_)
    cudaFreeHost(reinterpret_cast<void*>(base));
}

void* CudaPinnedAllocator::Allocate(size_t bytes) {
  // The calling thread may not have our device current.
  cudaSetDevice(device_);
  void* ptr = nullptr;
  cudaError_t rc = cudaHostAlloc(&ptr, bytes,
                                 cudaHostAllocMapped | cudaHostAllocPortable);
  std::lock_guard lock(mu_);
  if (rc != cudaSuccess) {
    last_error_ = std::string("cudaHostAlloc: ") + cudaGetErrorString(rc);
    return nullptr;
  }
  allocations_[reinterpret_cast<uintptr_t>(ptr)] = bytes;
  return ptr;
}

void CudaPinnedAllocator::Deallocate(void* ptr, size_t /*bytes*/) {
  if (ptr == nullptr) return;
  {
    std::lock_guard lock(mu_);
    if (allocations_.erase(reinterpret_cast<uintptr_t>(ptr)) == 0) return;
  }
  cudaFreeHost(ptr);
}

void* CudaPinnedAllocator::DevicePointer(const void* host) const {
  const auto addr = reinterpret_cast<uintptr_t>(host);
  uintptr_t base = 0;
  {
    std::lock_guard lock(mu_);
    auto it = allocations_.upper_bound(addr);
    if (it == allocations_.begin()) return nullptr;
    --it;
    if (addr >= it->first + it->second) return nullptr;
    base = it->first;
  }
  void* device_base = nullptr;
  if (cudaHostGetDevicePointer(&device_base, reinterpret_cast<void*>(base),
                               0) != cudaSuccess)
    return nullptr;
  return static_cast<uint8_t*>(device_base) + (addr - base);
}

std::string CudaPinnedAllocator::last_error() const {
  std::lock_guard lock(mu_);
  return last_error_;
}

}  // namespace jetson_imx296::gpu
