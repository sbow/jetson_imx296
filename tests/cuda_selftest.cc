// Copied from the realsense repo (commit 5c032ee), namespace realsense -> gscam.
// MIT licence. See README "Provenance".
// Self-test for gs_cuda without camera hardware: allocates buffers the way
// rs_t265 does (pixel data 212 bytes into a pinned allocation, so 256-byte
// aligned), fills synthetic 848x800 Y8 frames, and checks that the GPU kernel
// reading the mapped memory in place matches the CPU result. Also exercises
// odd geometry (byte-load path) and pointer lookup edge cases.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

#include "cuda/frame_stats.h"
#include "cuda/pinned_allocator.h"

namespace rc = gscam::cuda;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++failures;
}

bool RunCase(rc::CudaPinnedAllocator& alloc, rc::GpuFrameStats& gpu,
             int width, int height, int stride, size_t pad, uint32_t seed,
             float* kernel_ms) {
  const size_t bytes = pad + size_t(stride) * height;
  auto* base = static_cast<uint8_t*>(alloc.Allocate(bytes));
  if (base == nullptr) return false;
  uint8_t* image = base + pad;
  std::mt19937 rng(seed);
  for (size_t i = 0; i < size_t(stride) * height; ++i) image[i] = rng() & 0xff;
  // Plant known extremes away from the edges.
  image[size_t(stride) * (height / 2) + width / 3] = 0;
  image[size_t(stride) * (height / 3) + width / 2] = 255;
  const void* dptr = alloc.DevicePointer(image);
  rc::FrameStats g{}, c = rc::ComputeFrameStatsCpu(image, width, height, stride);
  std::string err;
  const bool ok = dptr != nullptr &&
                  gpu.Compute(dptr, width, height, stride, &g, kernel_ms, &err);
  if (!ok) std::printf("    error: %s\n", err.c_str());
  alloc.Deallocate(base, bytes);
  return ok && g.sum == c.sum && g.min == c.min && g.max == c.max;
}

}  // namespace

int main() {
  std::string err;
  auto alloc = rc::CudaPinnedAllocator::Create(0, &err);
  if (!alloc) {
    // No GPU/driver: not a failure of the code under test. ctest treats
    // exit code 77 as "skipped" (see SKIP_RETURN_CODE in CMakeLists.txt).
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  auto gpu = rc::GpuFrameStats::Create(0, &err);
  if (!gpu) {
    std::printf("FAIL: %s\n", err.c_str());
    return 1;
  }
  std::printf("device: %s (%s)\n", alloc->device_name().c_str(),
              alloc->integrated() ? "integrated" : "discrete");

  // The first launch includes one-time CUDA warm-up; report it separately.
  float ms = 0, first = 0, worst = 0, total = 0;
  const int kFrames = 100;
  bool all = true;
  for (int i = 0; i < kFrames; ++i) {
    all &= RunCase(*alloc, *gpu, 848, 800, 848, 212, i, &ms);
    if (i == 0) {
      first = ms;
      continue;
    }
    total += ms;
    worst = ms > worst ? ms : worst;
  }
  Check(all, "T265 geometry 848x800, pixels 212 B into pinned buffer, " +
                 std::to_string(kFrames) + " random frames match CPU");
  std::printf("    kernel %.3f ms mean, %.3f ms max over frames 2-%d; first "
              "(warm-up) %.3f ms (reading mapped host memory)\n",
              total / (kFrames - 1), worst, kFrames, first);
  Check(RunCase(*alloc, *gpu, 101, 37, 103, 3, 7, &ms),
        "odd geometry (byte-load path, unaligned start)");

  // Pointer lookup edge cases.
  auto* base = static_cast<uint8_t*>(alloc->Allocate(4096));
  Check(alloc->DevicePointer(base) != nullptr, "DevicePointer(base)");
  Check(alloc->DevicePointer(base + 4095) != nullptr, "DevicePointer(last byte)");
  Check(alloc->DevicePointer(base + 4096) == nullptr,
        "DevicePointer(one past end) is null");
  int stack_var = 0;
  Check(alloc->DevicePointer(&stack_var) == nullptr,
        "DevicePointer(foreign pointer) is null");
  alloc->Deallocate(base, 4096);
  Check(alloc->DevicePointer(base) == nullptr,
        "DevicePointer after Deallocate is null");

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
}
