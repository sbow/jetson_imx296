// Copied from the realsense repo (commit 5c032ee), namespace realsense::cuda -> jetson_imx296::gpu.
// MIT licence. See README "Provenance".
// Self-test for jetson_imx296_gpu without camera hardware: allocates buffers the way
// rs_t265 does (pixel data 212 bytes into a pinned allocation, so 256-byte
// aligned), fills synthetic 848x800 Y8 frames, and checks that the GPU kernel
// reading the mapped memory in place matches the CPU result. Also exercises
// odd geometry (byte-load path) and pointer lookup edge cases.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

#include "jetson_imx296/gpu/frame_stats.h"
#include "jetson_imx296/gpu/pinned_allocator.h"

namespace gpu = jetson_imx296::gpu;

namespace {

int failures = 0;

void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++failures;
}

bool RunCase(gpu::CudaPinnedAllocator& alloc, gpu::GpuFrameStats& stats,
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
  gpu::FrameStats g{}, c = gpu::ComputeFrameStatsCpu(image, width, height, stride);
  std::string err;
  const bool ok = dptr != nullptr &&
                  stats.Compute(dptr, width, height, stride, &g, kernel_ms, &err);
  if (!ok) std::printf("    error: %s\n", err.c_str());
  alloc.Deallocate(base, bytes);
  return ok && g.sum == c.sum && g.min == c.min && g.max == c.max;
}

}  // namespace

int main() {
  std::string err;
  auto alloc = gpu::CudaPinnedAllocator::Create(0, &err);
  if (!alloc) {
    // No GPU/driver: not a failure of the code under test. ctest treats
    // exit code 77 as "skipped" (see SKIP_RETURN_CODE in CMakeLists.txt).
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  auto stats = gpu::GpuFrameStats::Create(0, &err);
  if (!stats) {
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
    all &= RunCase(*alloc, *stats, 848, 800, 848, 212, i, &ms);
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
  Check(RunCase(*alloc, *stats, 101, 37, 103, 3, 7, &ms),
        "odd geometry (byte-load path, unaligned start)");

  {
    // IMX296 frame as VI writes it: 1456x1088, stride 2944 bytes, word =
    // (v << 6) | (v >> 4). The kernel must recover v (0..1023) in place.
    const int w = 1456, h = 1088, stride = 2944;
    auto* img = static_cast<uint16_t*>(alloc->Allocate(size_t(stride) * h));
    std::mt19937 rng(42);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < stride / 2; ++x) {
        const uint16_t v = x < w ? rng() % 1024 : 0;
        img[size_t(y) * (stride / 2) + x] =
            x < w ? uint16_t((v << 6) | (v >> 4)) : 0xffff;  // pad: poison
      }
    img[size_t(h / 2) * (stride / 2) + 7] = 0;                       // v = 0
    img[size_t(h / 3) * (stride / 2) + 9] = (1023 << 6) | (1023 >> 4);  // 1023
    gpu::FrameStats g{}, c = gpu::ComputeRaw10StatsCpu(img, w, h, stride);
    std::string e;
    const bool ok = stats->ComputeRaw10(alloc->DevicePointer(img), w, h, stride,
                                      &g, &ms, &e);
    if (!ok) std::printf("    error: %s\n", e.c_str());
    Check(ok && g.sum == c.sum && g.min == 0 && g.max == 1023 && c.min == 0 &&
              c.max == 1023,
          "IMX296 RAW10 1456x1088 stride 2944: GPU shift-in-kernel matches "
          "CPU, padding ignored");
    std::printf("    raw10 kernel %.3f ms (reading mapped host memory)\n", ms);
    alloc->Deallocate(img, size_t(stride) * h);
  }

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
