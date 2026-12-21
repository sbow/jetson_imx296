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
`src/core/*`, `src/cuda/*`, `tools/load_generator.*`, `tools/gs_load.cc` (was
`rs_load.cc`), `tests/clock_sync_test.cc`, `tests/allan_test.cc`,
`tests/cuda_selftest.cc` and `tests/check_cuda_free.sh`. Rename the namespace
`realsense` to `gscam` and the `rs_` prefixes to `gs_`. Each copied file says
in its header where it came from, at which commit, and that it is MIT; the
README's Provenance section lists them.

## Consequences

- The repo builds from one clone, with no second repository to fetch or
  pin.
- The copies diverge: fixes in either repo must be carried over by hand,
  and the recorded commit is the point to diff against.
- Some copied identifiers keep their origin (e.g. the
  `REALSENSE_CORE_BUFFER_ALLOCATOR_H_` include guard, comments that mention
  USB transfers and the T265).
- Licensing is simple: both repos are MIT
  ([0016](0016-licensing-split.md)).

## Evidence

- Commit `8a62e0f`.
- [README: Provenance](../../README.md#provenance),
  [Layout](../../README.md#layout).
- File headers, e.g. [`src/core/buffer_allocator.h`](../../src/core/buffer_allocator.h).
- [R14]: [Resources](../../README.md#resources).
