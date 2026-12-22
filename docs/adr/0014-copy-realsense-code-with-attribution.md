# 0014. Copy realsense code with attribution instead of a submodule

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

The author's earlier realsense repo [R14] (Intel RealSense T265/D455 on the
same Jetson, MIT) already has the pieces this project needs: a pluggable
`BufferAllocator`, `ClockEstimator`, `ThreadSchedule`, Allan deviation, a CUDA
pinned allocator and frame statistics, a synthetic load generator, their
tests, and the CUDA-free invariant check
([0009](0009-cuda-free-core-libraries.md)). They could be shared as a git
submodule or copied. The repo records the choice but not a written
rationale.

## Decision

Copy the files at realsense commit `5c032ee`, without a submodule:
`src/jetson_imx296/core/*`, `src/jetson_imx296/gpu/*`, `tools/load_generator.*`, `tools/imx296_load.cc` (was
`rs_load.cc`), `tests/clock_sync_test.cc`, `tests/allan_test.cc`,
`tests/cuda_selftest.cc` and `tests/check_cuda_free.sh`. Rename the namespace
`realsense` to `jetson_imx296` and the `rs_` prefixes to
`jetson_imx296_` (targets, CMake options) or `imx296_` (tools). Each copied file says
in its header where it came from, at which commit, and that it is MIT; the
README's Provenance section lists them.

## Consequences

- The repo builds from one clone, with no second repository to fetch or
  pin.
- The copies diverge: fixes in either repo must be carried over by hand,
  and the recorded commit is the point to diff against.
- Copied identifiers must not keep their origin where they are visible to
  a program using both repos: namespace, include guards and include paths.
  Comments that mention USB transfers and the T265 are harmless and stay.

## Amendment (2026-12-21)

The first copy renamed the namespace to `gscam` but kept realsense's include
guards (`REALSENSE_CORE_BUFFER_ALLOCATOR_H_`) and its `#include "core/..."`
paths. A source file using both repos then failed: the second copy of a
header was skipped by its guard, and `"core/..."` found whichever repo came
first on the include path (issue #4). Now, following the Google C++ style
guide:
- the namespace is `jetson_imx296`, the project name, and `realsense::cuda`
  became `jetson_imx296::gpu`, since `cuda::` is NVIDIA's own top-level
  namespace;
- headers live under `src/jetson_imx296/` and are included by their full
  project path, e.g. `"jetson_imx296/core/clock_sync.h"`, never relatively;
- guards follow that path, e.g. `JETSON_IMX296_CORE_CLOCK_SYNC_H_`.
- Licensing is simple: both repos are MIT
  ([0016](0016-licensing-split.md)).

## Evidence

- Commit `8a62e0f`.
- [README: Provenance](../../README.md#provenance),
  [Layout](../../README.md#layout).
- File headers, e.g. [`src/jetson_imx296/core/buffer_allocator.h`](../../src/jetson_imx296/core/buffer_allocator.h).
- [R14]: [Resources](../../README.md#resources).
