// Copied from the realsense repo (commit 5c032ee), namespace realsense::cuda -> jetson_imx296::gpu.
// MIT licence. See README "Provenance". Extended here with the IMX296 RAW10
// variant (Raw10StatsKernel, ComputeRaw10*).
#include "jetson_imx296/gpu/frame_stats.h"

#include <cuda_runtime.h>

#include <algorithm>

namespace jetson_imx296::gpu {
namespace {

struct DeviceResult {
  unsigned long long sum;
  unsigned int min;
  unsigned int max;
};

__device__ void Accumulate(uint32_t v, unsigned long long& sum, uint32_t& mn,
                           uint32_t& mx) {
  sum += v;
  mn = min(mn, v);
  mx = max(mx, v);
}

/// Grid-stride over the image. When @p words is set, reads 4 pixels per load
/// (requires width, stride and the base address to be multiples of 4).
__global__ void StatsKernel(const uint8_t* __restrict__ image, int width,
                            int height, int stride, bool words,
                            DeviceResult* out) {
  unsigned long long sum = 0;
  uint32_t mn = 0xffffffffu, mx = 0;
  const int per_row = words ? width / 4 : width;
  const long long total = static_cast<long long>(per_row) * height;
  for (long long i = blockIdx.x * static_cast<long long>(blockDim.x) +
                     threadIdx.x;
       i < total; i += static_cast<long long>(gridDim.x) * blockDim.x) {
    const int row = static_cast<int>(i / per_row);
    const int col = static_cast<int>(i % per_row);
    const uint8_t* p = image + static_cast<size_t>(row) * stride;
    if (words) {
      const uint32_t w = reinterpret_cast<const uint32_t*>(p)[col];
      for (int b = 0; b < 4; ++b) Accumulate((w >> (8 * b)) & 0xff, sum, mn, mx);
    } else {
      Accumulate(p[col], sum, mn, mx);
    }
  }
  // Warp reduction, then one atomic per warp.
  for (int offset = 16; offset > 0; offset >>= 1) {
    sum += __shfl_down_sync(0xffffffffu, sum, offset);
    mn = min(mn, __shfl_down_sync(0xffffffffu, mn, offset));
    mx = max(mx, __shfl_down_sync(0xffffffffu, mx, offset));
  }
  if ((threadIdx.x & 31) == 0) {
    atomicAdd(&out->sum, sum);
    atomicMin(&out->min, mn);
    atomicMax(&out->max, mx);
  }
}

/// IMX296 frames: 16-bit words, sensor value = word >> 6. Reads two pixels
/// per 32-bit load (width even, stride and base 4-byte aligned).
__global__ void Raw10StatsKernel(const uint8_t* __restrict__ image, int width,
                                 int height, int stride, DeviceResult* out) {
  unsigned long long sum = 0;
  uint32_t mn = 0xffffffffu, mx = 0;
  const int per_row = width / 2;
  const long long total = static_cast<long long>(per_row) * height;
  for (long long i = blockIdx.x * static_cast<long long>(blockDim.x) +
                     threadIdx.x;
       i < total; i += static_cast<long long>(gridDim.x) * blockDim.x) {
    const int row = static_cast<int>(i / per_row);
    const int col = static_cast<int>(i % per_row);
    const uint32_t w = reinterpret_cast<const uint32_t*>(
        image + static_cast<size_t>(row) * stride)[col];
    Accumulate((w & 0xffffu) >> 6, sum, mn, mx);
    Accumulate(w >> 22, sum, mn, mx);
  }
  for (int offset = 16; offset > 0; offset >>= 1) {
    sum += __shfl_down_sync(0xffffffffu, sum, offset);
    mn = min(mn, __shfl_down_sync(0xffffffffu, mn, offset));
    mx = max(mx, __shfl_down_sync(0xffffffffu, mx, offset));
  }
  if ((threadIdx.x & 31) == 0) {
    atomicAdd(&out->sum, sum);
    atomicMin(&out->min, mn);
    atomicMax(&out->max, mx);
  }
}

std::string Err(const char* what, cudaError_t rc) {
  return std::string(what) + ": " + cudaGetErrorString(rc);
}

}  // namespace

FrameStats ComputeFrameStatsCpu(const uint8_t* image, int width, int height,
                                int stride) {
  FrameStats s;
  s.min = 255;
  for (int y = 0; y < height; ++y) {
    const uint8_t* row = image + static_cast<size_t>(y) * stride;
    for (int x = 0; x < width; ++x) {
      s.sum += row[x];
      s.min = std::min<uint32_t>(s.min, row[x]);
      s.max = std::max<uint32_t>(s.max, row[x]);
    }
  }
  return s;
}

FrameStats ComputeRaw10StatsCpu(const uint16_t* image, int width, int height,
                                int stride_bytes) {
  FrameStats s;
  s.min = 0xffffffffu;
  for (int y = 0; y < height; ++y) {
    const uint16_t* row = reinterpret_cast<const uint16_t*>(
        reinterpret_cast<const uint8_t*>(image) +
        static_cast<size_t>(y) * stride_bytes);
    for (int x = 0; x < width; ++x) {
      const uint32_t v = row[x] >> 6;
      s.sum += v;
      s.min = std::min(s.min, v);
      s.max = std::max(s.max, v);
    }
  }
  return s;
}

struct GpuFrameStats::Impl {
  int device = 0;
  int max_blocks = 0;
  cudaStream_t stream = nullptr;
  cudaEvent_t start = nullptr, stop = nullptr;
  DeviceResult* d_result = nullptr;
  DeviceResult* h_result = nullptr;  // Pinned, for the async copy back.
};

std::unique_ptr<GpuFrameStats> GpuFrameStats::Create(int device,
                                                     std::string* error) {
  std::unique_ptr<GpuFrameStats> self(new GpuFrameStats());
  self->impl_ = std::make_unique<Impl>();
  Impl& m = *self->impl_;
  m.device = device;
  cudaError_t rc;
  cudaDeviceProp prop{};
  if ((rc = cudaSetDevice(device)) != cudaSuccess ||
      (rc = cudaGetDeviceProperties(&prop, device)) != cudaSuccess ||
      (rc = cudaStreamCreateWithFlags(&m.stream, cudaStreamNonBlocking)) !=
          cudaSuccess ||
      (rc = cudaEventCreate(&m.start)) != cudaSuccess ||
      (rc = cudaEventCreate(&m.stop)) != cudaSuccess ||
      (rc = cudaMalloc(&m.d_result, sizeof(DeviceResult))) != cudaSuccess ||
      (rc = cudaMallocHost(&m.h_result, sizeof(DeviceResult))) != cudaSuccess) {
    *error = Err("GpuFrameStats init", rc);
    return nullptr;
  }
  m.max_blocks = prop.multiProcessorCount * 8;
  return self;
}

GpuFrameStats::~GpuFrameStats() {
  if (!impl_) return;
  Impl& m = *impl_;
  if (m.stream) cudaStreamSynchronize(m.stream);
  if (m.h_result) cudaFreeHost(m.h_result);
  if (m.d_result) cudaFree(m.d_result);
  if (m.start) cudaEventDestroy(m.start);
  if (m.stop) cudaEventDestroy(m.stop);
  if (m.stream) cudaStreamDestroy(m.stream);
}

bool GpuFrameStats::Compute(const void* device_image, int width, int height,
                            int stride, FrameStats* out, float* kernel_ms,
                            std::string* error) {
  Impl& m = *impl_;
  cudaSetDevice(m.device);  // Callback threads start with device 0 current.
  const bool words = width % 4 == 0 && stride % 4 == 0 &&
                     reinterpret_cast<uintptr_t>(device_image) % 4 == 0;
  const long long items =
      static_cast<long long>(words ? width / 4 : width) * height;
  const int threads = 256;
  const int blocks = static_cast<int>(
      std::min<long long>((items + threads - 1) / threads, m.max_blocks));

  const DeviceResult init{0, 0xffffffffu, 0};
  cudaError_t rc;
  if ((rc = cudaMemcpyAsync(m.d_result, &init, sizeof init,
                            cudaMemcpyHostToDevice, m.stream)) != cudaSuccess) {
    *error = Err("reset result", rc);
    return false;
  }
  cudaEventRecord(m.start, m.stream);
  StatsKernel<<<blocks, threads, 0, m.stream>>>(
      static_cast<const uint8_t*>(device_image), width, height, stride, words,
      m.d_result);
  cudaEventRecord(m.stop, m.stream);
  if ((rc = cudaGetLastError()) != cudaSuccess) {
    *error = Err("launch", rc);
    return false;
  }
  cudaMemcpyAsync(m.h_result, m.d_result, sizeof(DeviceResult),
                  cudaMemcpyDeviceToHost, m.stream);
  if ((rc = cudaStreamSynchronize(m.stream)) != cudaSuccess) {
    *error = Err("sync", rc);
    return false;
  }
  cudaEventElapsedTime(kernel_ms, m.start, m.stop);
  out->sum = m.h_result->sum;
  out->min = m.h_result->min;
  out->max = m.h_result->max;
  return true;
}

bool GpuFrameStats::ComputeRaw10(const void* device_image, int width,
                                 int height, int stride_bytes, FrameStats* out,
                                 float* kernel_ms, std::string* error) {
  Impl& m = *impl_;
  cudaSetDevice(m.device);
  if (width % 2 != 0 || stride_bytes % 4 != 0 ||
      reinterpret_cast<uintptr_t>(device_image) % 4 != 0) {
    *error = "ComputeRaw10 needs an even width and 4-byte aligned rows";
    return false;
  }
  const long long items = static_cast<long long>(width / 2) * height;
  const int threads = 256;
  const int blocks = static_cast<int>(
      std::min<long long>((items + threads - 1) / threads, m.max_blocks));
  const DeviceResult init{0, 0xffffffffu, 0};
  cudaError_t rc;
  if ((rc = cudaMemcpyAsync(m.d_result, &init, sizeof init,
                            cudaMemcpyHostToDevice, m.stream)) != cudaSuccess) {
    *error = Err("reset result", rc);
    return false;
  }
  cudaEventRecord(m.start, m.stream);
  Raw10StatsKernel<<<blocks, threads, 0, m.stream>>>(
      static_cast<const uint8_t*>(device_image), width, height, stride_bytes,
      m.d_result);
  cudaEventRecord(m.stop, m.stream);
  if ((rc = cudaGetLastError()) != cudaSuccess) {
    *error = Err("launch", rc);
    return false;
  }
  cudaMemcpyAsync(m.h_result, m.d_result, sizeof(DeviceResult),
                  cudaMemcpyDeviceToHost, m.stream);
  if ((rc = cudaStreamSynchronize(m.stream)) != cudaSuccess) {
    *error = Err("sync", rc);
    return false;
  }
  cudaEventElapsedTime(kernel_ms, m.start, m.stop);
  out->sum = m.h_result->sum;
  out->min = m.h_result->min;
  out->max = m.h_result->max;
  return true;
}

}  // namespace jetson_imx296::gpu
