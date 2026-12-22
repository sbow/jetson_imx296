# 0007. Hand out raw frames; conversion in the first consumer

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

VI writes each RAW10 pixel as a 16-bit little-endian word with the value in
the top bits and the low 6 bits repeating its top 6 bits:
`word = (v << 6) | (v >> 4)`, so `v = word >> 6` (checked on every pixel of a
frame from each camera). Because of the replication the word is also a
correctly scaled 16-bit image (0 -> 0, 1023 -> 65535). Rows are
`stride_bytes` apart (2944, padded to 64 bytes). Consumers differ: CPU
vision code, a CUDA kernel, or code that only needs brightness.

## Decision

`libimx296` delivers the buffer as VI wrote it: `Frame::data`
(`const uint16_t*`), `stride_bytes`, valid only during the callback. Any
conversion is optional and done by the first consumer:

- on the CPU, `UnpackRaw10` / `ToGray8` in `pixel.h` (one pass, about
  0.4 ms per frame; `pixel.cc` is built with `-O3` because at `-O2` GCC 13 did
  not vectorise it and took about 3 ms);
- on the GPU, a shift inside the first kernel (`GpuFrameStats::ComputeRaw10`
  is the example, about 0.25 ms);
- or no conversion: use the word as a 16-bit image.

## Consequences

- No copy or conversion is paid by consumers that do not need it, and the
  GPU path stays zero-copy ([0008](0008-userptr-into-host-memory.md)).
- Every consumer must know the layout and the stride; `pixel.h` documents it.
- Data must be consumed or copied inside the callback; a slow callback makes
  VI skip frames without a sequence gap (counted as `missed`).

## Evidence

- Commit `198fa5c`.
- [Learnings: Bring-up on hardware](../learnings.md#bring-up-on-hardware-driver--overlay)
  (pixel layout, stride), [libimx296 on hardware](../learnings.md#libimx296-on-hardware)
  (timings, `-O3`).
- [`src/jetson_imx296/imx296/pixel.h`](../../src/jetson_imx296/imx296/pixel.h),
  [README: Driver API](../../README.md#driver-api).
