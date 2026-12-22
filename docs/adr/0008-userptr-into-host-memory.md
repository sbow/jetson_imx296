# 0008. USERPTR into cached or pinned host memory, not MMAP or DMABUF

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

V4L2 offers three ways for VI to write frames:

- **MMAP** (VI's own buffers): mapped uncached. One CPU pass over a frame
  takes 3.5 ms, on the first and second pass alike, against 0.4 ms in cached
  host memory.
- **USERPTR**: VI accepts it. Into `cudaHostAlloc` mapped memory a CUDA
  kernel reads the frame in place. Direct GPU access to pageable memory does
  not work on this device (`pageableMemoryAccess = 0`).
- **DMABUF**: [R25] gets zero copy by allocating `NvBufSurface`s, setting
  `preferred_stride` to their pitch and queueing them as
  `V4L2_MEMORY_DMABUF`. That is the route for `memory:NVMM` / GStreamer
  interop.

## Decision

`Imx296Camera` uses `V4L2_MEMORY_USERPTR` by default, into memory from a
pluggable `BufferAllocator` (`StreamConfig::allocator`): cached host memory
by default, or `jetson_imx296::gpu::CudaPinnedAllocator` from the optional `jetson_imx296_gpu`
module, whose `DevicePointer(frame.data)` gives the GPU the same frame with no
copy. MMAP stays available (`StreamConfig::mmap_buffers`). DMABUF is not
implemented; for CUDA alone USERPTR into `cudaHostAlloc` memory is simpler.

## Consequences

- Fast CPU access by default, zero-copy GPU access on request, with the core
  library still CUDA-free ([0009](0009-cuda-free-core-libraries.md)).
- No direct `NvBufSurface` / GStreamer NVMM interop; that would need the
  DMABUF path.
- Buffers must outlive streaming. Rows must be 64-byte aligned: the library
  sets `preferred_stride` before `S_FMT` and checks `bytesperline` after it,
  because VI silently zeroes the end of unaligned rows.

## Evidence

- Commit `198fa5c`.
- [Learnings: libimx296 on hardware](../learnings.md#libimx296-on-hardware)
  (MMAP uncached, CUDA paths, `--cuda` 0.25 ms),
  [Review of the R23/R25 findings](../learnings.md#review-of-the-r23r25-findings-on-our-hardware)
  (DMABUF).
- [`src/jetson_imx296/imx296/camera.h`](../../src/jetson_imx296/imx296/camera.h).
- [R25]: [Resources](../../README.md#resources).
